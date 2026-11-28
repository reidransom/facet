#include "premap.h"

#include "arena.h"
#include "config.h"
#include "fs_ops.h"
#include "glob.h"
#include "manifest.h"
#include "optparse.h"
#include "scanner.h"
#include "stb_ds.h"
#include "url.h"
#include "worker.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    OPT_MANIFEST = 256,
    OPT_MATCH_REVVED,
    OPT_CONFIG,
    OPT_PROJECT,
    OPT_TARGET,
    OPT_CDN,
    OPT_PATH_LAYOUT,
    OPT_OUT,
    OPT_IN_PLACE,
    OPT_LINK_MODE,
    OPT_MANIFEST_OUT,
    OPT_DRY_RUN,
    OPT_SRC_DIR,
    OPT_REV_DIR,
    OPT_REWRITE_EXT,
    OPT_EXCLUDE_DIR,
    OPT_ALLOW_HTTP,
    OPT_STRICT
};

static void print_usage(FILE *stream) {
    fprintf(stream,
            "Usage:\n"
            "  premap [OPTIONS] <INPUT_DIR>\n"
            "\n"
            "Input / Manifest:\n"
            "  --manifest PATH         Path to input JSON manifest, or \"-\" for stdin (required)\n"
            "  --match-revved          Also match canonical revved paths in site files\n"
            "\n"
            "Configuration & Targets:\n"
            "  --config PATH           Path to config (.toml/.yaml/.yml/.json), or \"-\" to disable discovery\n"
            "  --project PATH          Path to shared project.toml (auto-discovered if no premap.* exists)\n"
            "  --target NAME           Named target profile from config or project.toml\n"
            "  --cdn URL               Single-CDN absolute base URL (zero-config mode)\n"
            "  --path-layout MODE      Override path layout: preserve | flatten | strip_prefix\n"
            "\n"
            "Output:\n"
            "  --out DIR               Output directory for rewritten site (default mode)\n"
            "  --in-place              Rewrite files in place inside INPUT_DIR\n"
            "  --link-mode MODE        Untouched file strategy for --out: copy (default) | hardlink | symlink\n"
            "  --manifest-out PATH     Also write output JSON manifest to file\n"
            "  --dry-run               Validate and print output manifest without writing files\n"
            "\n"
            "Rewriting & Validation:\n"
            "  --src-dir DIR           Source assets directory to skip (default: assets)\n"
            "  --rev-dir DIR           Revved assets directory containing textual assets to rewrite (default: assets-rev)\n"
            "  --rewrite-ext EXT       Repeatable file extension to rewrite (replaces default list)\n"
            "  --exclude-dir DIR       Repeatable additional directory to skip\n"
            "  --allow-http            Permit http:// destination base URLs (for local testing)\n"
            "  --strict                Fail if any manifest entry is unreferenced or any route is unused\n"
            "\n"
            "General:\n"
            "  -h, --help              Show this help message and exit\n"
            "  -V, --version           Show version information and exit\n");
}

static int cmp_entry_ptr_by_source_key(const void *a, const void *b) {
    const pm_manifest_entry_t *const *pa = (const pm_manifest_entry_t *const *)a;
    const pm_manifest_entry_t *const *pb = (const pm_manifest_entry_t *const *)b;
    return pm_slice_cmp((*pa)->source_key, (*pb)->source_key);
}

static pm_status_t route_manifest_entries(const pm_config_t *cfg,
                                          pm_manifest_t *manifest,
                                          bool *route_used,
                                          pm_arena_t *arena,
                                          pm_err_t *err) {
    if (manifest->count == 0) {
        return PM_OK;
    }

    pm_flatten_tracker_t flatten;
    pm_flatten_tracker_init(&flatten);

    pm_buf_t url_buf;
    pm_buf_init(&url_buf);

    pm_status_t st = PM_OK;

    for (size_t i = 0; i < manifest->count; i++) {
        pm_manifest_entry_t *entry = &manifest->entries[i];
        pm_slice_t norm_key = pm_glob_normalize_key(entry->source_key);

        size_t dest_idx = PM_DEST_INDEX_NONE;
        for (size_t r = 0; r < cfg->route_count; r++) {
            const pm_route_t *route = &cfg->routes[r];
            bool matched = false;
            for (size_t p = 0; p < route->pattern_count; p++) {
                if (pm_glob_match(route->patterns[p], norm_key)) {
                    matched = true;
                    break;
                }
            }
            if (matched) {
                if (route_used != NULL) {
                    route_used[r] = true;
                }
                dest_idx = route->dest_index;
                break;
            }
        }

        if (dest_idx == PM_DEST_INDEX_NONE) {
            dest_idx = cfg->default_dest_index;
        }
        if (dest_idx == PM_DEST_INDEX_NONE || dest_idx >= cfg->dest_count) {
            pm_err_set(err, PM_ERR_ROUTE,
                       "no destination configured for manifest entry '%.*s'",
                       (int)entry->source_key.len,
                       (const char *)entry->source_key.ptr);
            st = PM_ERR_ROUTE;
            goto cleanup;
        }

        const pm_dest_t *dest = &cfg->destinations[dest_idx];
        if (dest->path_layout == PM_LAYOUT_FLATTEN) {
            if (!pm_flatten_collision_check(&flatten, dest_idx, entry->revved_path, err)) {
                st = (err->code != PM_OK) ? (pm_status_t)err->code : PM_ERR_COLLISION;
                goto cleanup;
            }
        }

        if (!pm_build_dest_url(dest->base_url,
                               dest->path_layout,
                               dest->strip_prefix,
                               dest->encode_paths,
                               entry->revved_path,
                               &url_buf,
                               err)) {
            st = (err->code != PM_OK) ? (pm_status_t)err->code : PM_ERR_URL;
            goto cleanup;
        }

        char *url_copy = pm_arena_strndup(arena, pm_buf_as_slice(&url_buf));
        if (url_copy == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory storing resolved target URL");
            st = PM_ERR_NOMEM;
            goto cleanup;
        }
        entry->target_url = pm_slice_from_bytes(url_copy, url_buf.len);
    }

cleanup:
    pm_buf_free(&url_buf);
    pm_flatten_tracker_free(&flatten);
    return st;
}

static pm_status_t check_strict_usage(const pm_config_t *cfg,
                                      const bool *route_used,
                                      const pm_manifest_t *manifest,
                                      const _Atomic uint_least8_t *entry_used,
                                      pm_err_t *err) {
    size_t unused_routes = 0;
    for (size_t r = 0; r < cfg->route_count; r++) {
        if (route_used == NULL || !route_used[r]) {
            unused_routes++;
            fprintf(stderr,
                    "premap: strict: unused route[%zu] (destination '%.*s')\n",
                    r,
                    (int)cfg->routes[r].destination.len,
                    (const char *)cfg->routes[r].destination.ptr);
        }
    }

    size_t unused_entries = 0;
    const pm_manifest_entry_t **unused_list = NULL;
    if (manifest->count > 0) {
        unused_list = calloc(manifest->count, sizeof(const pm_manifest_entry_t *));
        if (unused_list == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory checking strict mode diagnostics");
            return PM_ERR_NOMEM;
        }
        for (size_t i = 0; i < manifest->count; i++) {
            uint_least8_t used = 0;
            if (entry_used != NULL) {
                used = atomic_load_explicit(&entry_used[i], memory_order_relaxed);
            }
            if (used == 0) {
                unused_list[unused_entries++] = &manifest->entries[i];
            }
        }
        if (unused_entries > 1) {
            qsort(unused_list, unused_entries, sizeof(const pm_manifest_entry_t *),
                  cmp_entry_ptr_by_source_key);
        }
        for (size_t i = 0; i < unused_entries; i++) {
            fprintf(stderr,
                    "premap: strict: unreferenced manifest entry '%.*s'\n",
                    (int)unused_list[i]->source_key.len,
                    (const char *)unused_list[i]->source_key.ptr);
        }
        free(unused_list);
    }

    if (unused_routes > 0 || unused_entries > 0) {
        pm_err_set(err, PM_ERR_STRICT,
                   "strict mode check failed (%zu unused route(s), %zu unreferenced manifest entry/entries)",
                   unused_routes, unused_entries);
        return PM_ERR_STRICT;
    }

    return PM_OK;
}

int main(int argc, char **argv) {
    static const struct optparse_long longopts[] = {
        {"manifest", OPT_MANIFEST, OPTPARSE_REQUIRED},
        {"match-revved", OPT_MATCH_REVVED, OPTPARSE_NONE},
        {"config", OPT_CONFIG, OPTPARSE_REQUIRED},
        {"project", OPT_PROJECT, OPTPARSE_REQUIRED},
        {"target", OPT_TARGET, OPTPARSE_REQUIRED},
        {"cdn", OPT_CDN, OPTPARSE_REQUIRED},
        {"path-layout", OPT_PATH_LAYOUT, OPTPARSE_REQUIRED},
        {"out", OPT_OUT, OPTPARSE_REQUIRED},
        {"in-place", OPT_IN_PLACE, OPTPARSE_NONE},
        {"link-mode", OPT_LINK_MODE, OPTPARSE_REQUIRED},
        {"manifest-out", OPT_MANIFEST_OUT, OPTPARSE_REQUIRED},
        {"dry-run", OPT_DRY_RUN, OPTPARSE_NONE},
        {"src-dir", OPT_SRC_DIR, OPTPARSE_REQUIRED},
        {"rev-dir", OPT_REV_DIR, OPTPARSE_REQUIRED},
        {"rewrite-ext", OPT_REWRITE_EXT, OPTPARSE_REQUIRED},
        {"exclude-dir", OPT_EXCLUDE_DIR, OPTPARSE_REQUIRED},
        {"allow-http", OPT_ALLOW_HTTP, OPTPARSE_NONE},
        {"strict", OPT_STRICT, OPTPARSE_NONE},
        {"help", 'h', OPTPARSE_NONE},
        {"version", 'V', OPTPARSE_NONE},
        {0, 0, OPTPARSE_NONE}
    };

    (void)argc;

    int exit_code = PM_EXIT_ERR;

    pm_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));

    const char *manifest_path = NULL;
    const char *out_dir = NULL;
    const char *manifest_out_path = NULL;
    bool in_place = false;
    bool dry_run = false;
    bool strict = false;
    bool has_link_mode = false;
    pm_link_mode_t link_mode = PM_LINK_COPY;

    const char **rewrite_exts = NULL;
    const char **exclude_dirs = NULL;

    pm_arena_t arena;
    pm_arena_init(&arena, 0);

    pm_tree_t tree;
    pm_tree_init(&tree);

    pm_stage_t stage;
    pm_stage_init(&stage);

    pm_buf_t out_json;
    pm_buf_init(&out_json);

    _Atomic uint_least8_t *entry_used = NULL;

    struct optparse options;
    optparse_init(&options, argv);

    int opt;
    while ((opt = optparse_long(&options, longopts, NULL)) != -1) {
        switch (opt) {
        case OPT_MANIFEST:
            manifest_path = options.optarg;
            break;
        case OPT_MATCH_REVVED:
            cli.match_revved = true;
            break;
        case OPT_CONFIG:
            cli.config_path = options.optarg;
            break;
        case OPT_PROJECT:
            cli.project_path = options.optarg;
            break;
        case OPT_TARGET:
            cli.target_name = options.optarg;
            break;
        case OPT_CDN:
            cli.cdn_url = options.optarg;
            break;
        case OPT_PATH_LAYOUT:
            if (!pm_path_layout_parse(pm_slice_from_cstr(options.optarg), &cli.path_layout)) {
                fprintf(stderr,
                        "premap: invalid --path-layout '%s' (expected preserve, flatten, or strip_prefix)\n",
                        options.optarg);
                exit_code = PM_EXIT_USAGE;
                goto cleanup;
            }
            cli.has_path_layout = true;
            break;
        case OPT_OUT:
            out_dir = options.optarg;
            break;
        case OPT_IN_PLACE:
            in_place = true;
            break;
        case OPT_LINK_MODE:
            if (!pm_link_mode_parse(options.optarg, &link_mode)) {
                fprintf(stderr,
                        "premap: invalid --link-mode '%s' (expected copy, hardlink, or symlink)\n",
                        options.optarg);
                exit_code = PM_EXIT_USAGE;
                goto cleanup;
            }
            has_link_mode = true;
            break;
        case OPT_MANIFEST_OUT:
            manifest_out_path = options.optarg;
            break;
        case OPT_DRY_RUN:
            dry_run = true;
            break;
        case OPT_SRC_DIR:
            cli.src_dir = options.optarg;
            break;
        case OPT_REV_DIR:
            cli.rev_dir = options.optarg;
            break;
        case OPT_REWRITE_EXT:
            arrput(rewrite_exts, options.optarg);
            break;
        case OPT_EXCLUDE_DIR:
            arrput(exclude_dirs, options.optarg);
            break;
        case OPT_ALLOW_HTTP:
            cli.allow_http = true;
            break;
        case OPT_STRICT:
            strict = true;
            break;
        case 'h':
            print_usage(stdout);
            exit_code = PM_EXIT_OK;
            goto cleanup;
        case 'V':
            printf("premap %s\n", PREMAP_VERSION_STRING);
            exit_code = PM_EXIT_OK;
            goto cleanup;
        case '?':
            fprintf(stderr, "premap: %s\n", options.errmsg);
            exit_code = PM_EXIT_USAGE;
            goto cleanup;
        default:
            fprintf(stderr, "premap: unexpected option\n");
            exit_code = PM_EXIT_USAGE;
            goto cleanup;
        }
    }

    char *input_dir = optparse_arg(&options);
    if (input_dir == NULL || input_dir[0] == '\0') {
        fprintf(stderr, "premap: missing required <INPUT_DIR> argument\n");
        print_usage(stderr);
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (optparse_arg(&options) != NULL) {
        fprintf(stderr, "premap: expected exactly one <INPUT_DIR> argument\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }

    if (manifest_path == NULL || manifest_path[0] == '\0') {
        fprintf(stderr, "premap: missing required option --manifest\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (cli.config_path != NULL && cli.project_path != NULL) {
        fprintf(stderr, "premap: --config and --project cannot be combined\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir != NULL && in_place) {
        fprintf(stderr, "premap: --out and --in-place cannot be combined\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir == NULL && !in_place && !dry_run) {
        fprintf(stderr, "premap: must specify one of --out, --in-place, or --dry-run\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir != NULL && out_dir[0] == '\0') {
        fprintf(stderr, "premap: --out directory must not be empty\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (manifest_out_path != NULL && manifest_out_path[0] == '\0') {
        fprintf(stderr, "premap: --manifest-out path must not be empty\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }
    if (has_link_mode && in_place) {
        fprintf(stderr, "premap: --link-mode cannot be combined with --in-place\n");
        exit_code = PM_EXIT_USAGE;
        goto cleanup;
    }

    cli.rewrite_exts = rewrite_exts;
    cli.rewrite_ext_count = arrlenu(rewrite_exts);
    cli.exclude_dirs = exclude_dirs;
    cli.exclude_dir_count = arrlenu(exclude_dirs);

    pm_err_t err;
    pm_err_clear(&err);

    /* Stage 1: Load and resolve configuration & target profile. */
    pm_config_t cfg;
    pm_status_t st = pm_config_load(&cli, &arena, &cfg, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 2: Load and strictly validate input manifest. */
    pm_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    st = pm_manifest_load_file(manifest_path, &arena, &manifest, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 3: Route evaluation & destination URL construction. */
    bool *route_used = NULL;
    if (cfg.route_count > 0) {
        route_used = pm_arena_calloc(&arena, cfg.route_count, sizeof(bool));
        if (route_used == NULL) {
            fprintf(stderr, "premap: out of memory allocating route usage tracker\n");
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
    }

    st = route_manifest_entries(&cfg, &manifest, route_used, &arena, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 4: Input safety checks & TOCTOU-resistant tree discovery. */
    if (out_dir != NULL) {
        st = pm_fs_check_out_overlap(input_dir, out_dir, &err);
        if (st != PM_OK) {
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
    }

    st = pm_fs_discover(input_dir, &cfg, &arena, &tree, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 5: Compile immutable site and per-directory revved automata. */
    pm_scanner_t *site_scanner = NULL;
    st = pm_scanner_compile_site(&manifest, cli.match_revved, &arena, &site_scanner, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    const pm_scanner_t **file_scanners = NULL;
    st = pm_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_scanner,
                                       &arena, &file_scanners, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 6: Execute workers (dry-run, atomic --out, or --in-place) & --strict. */
    if (manifest.count > 0 && strict) {
        entry_used = calloc(manifest.count, sizeof(_Atomic uint_least8_t));
        if (entry_used == NULL) {
            fprintf(stderr, "premap: out of memory allocating strict tracking table\n");
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
        for (size_t i = 0; i < manifest.count; i++) {
            atomic_init(&entry_used[i], 0);
        }
    }

    pm_worker_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    if (dry_run) {
        if (strict) {
            pm_worker_opts_t wopts;
            memset(&wopts, 0, sizeof(wopts));
            wopts.tree = &tree;
            wopts.site_scanner = site_scanner;
            wopts.file_scanners = file_scanners;
            wopts.mode = PM_MODE_DRY_RUN;
            wopts.link_mode = link_mode;
            wopts.stage_root_fd = -1;
            wopts.entry_used = entry_used;
            wopts.entry_used_count = manifest.count;

            st = pm_worker_run(&wopts, &stats, &err);
            if (st != PM_OK) {
                fprintf(stderr, "premap: %s\n", err.msg);
                exit_code = PM_EXIT_ERR;
                goto cleanup;
            }

            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != PM_OK) {
                fprintf(stderr, "premap: %s\n", err.msg);
                exit_code = PM_EXIT_ERR;
                goto cleanup;
            }
        }
    } else if (out_dir != NULL) {
        st = pm_fs_stage_begin(out_dir, &tree, &stage, &err);
        if (st != PM_OK) {
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }

        pm_worker_opts_t wopts;
        memset(&wopts, 0, sizeof(wopts));
        wopts.tree = &tree;
        wopts.site_scanner = site_scanner;
        wopts.file_scanners = file_scanners;
        wopts.mode = PM_MODE_OUT;
        wopts.link_mode = link_mode;
        wopts.stage_root_fd = stage.stage_root_fd;
        wopts.entry_used = entry_used;
        wopts.entry_used_count = strict ? manifest.count : 0;

        st = pm_worker_run(&wopts, &stats, &err);
        if (st != PM_OK) {
            pm_fs_stage_abort(&stage);
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }

        if (strict) {
            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != PM_OK) {
                pm_fs_stage_abort(&stage);
                fprintf(stderr, "premap: %s\n", err.msg);
                exit_code = PM_EXIT_ERR;
                goto cleanup;
            }
        }

        st = pm_fs_stage_commit(&stage, &err);
        if (st != PM_OK) {
            pm_fs_stage_abort(&stage);
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
    } else if (in_place) {
        /*
         * When --strict is combined with --in-place, run a read-only pass
         * first so fail-before-write holds with zero partial mutation if any
         * route or manifest entry is unused.
         */
        if (strict) {
            pm_worker_opts_t dry_opts;
            memset(&dry_opts, 0, sizeof(dry_opts));
            dry_opts.tree = &tree;
            dry_opts.site_scanner = site_scanner;
            dry_opts.file_scanners = file_scanners;
            dry_opts.mode = PM_MODE_DRY_RUN;
            dry_opts.link_mode = link_mode;
            dry_opts.stage_root_fd = -1;
            dry_opts.entry_used = entry_used;
            dry_opts.entry_used_count = manifest.count;

            st = pm_worker_run(&dry_opts, &stats, &err);
            if (st != PM_OK) {
                fprintf(stderr, "premap: %s\n", err.msg);
                exit_code = PM_EXIT_ERR;
                goto cleanup;
            }

            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != PM_OK) {
                fprintf(stderr, "premap: %s\n", err.msg);
                exit_code = PM_EXIT_ERR;
                goto cleanup;
            }
        }

        pm_worker_opts_t wopts;
        memset(&wopts, 0, sizeof(wopts));
        wopts.tree = &tree;
        wopts.site_scanner = site_scanner;
        wopts.file_scanners = file_scanners;
        wopts.mode = PM_MODE_IN_PLACE;
        wopts.link_mode = link_mode;
        wopts.stage_root_fd = -1;
        wopts.entry_used = NULL;
        wopts.entry_used_count = 0;

        st = pm_worker_run(&wopts, &stats, &err);
        if (st != PM_OK) {
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
    }

    /* Stage 7: Emit deterministic sorted JSON manifest to --manifest-out & stdout. */
    st = pm_manifest_emit(manifest.entries, manifest.count, &out_json, &err);
    if (st != PM_OK) {
        fprintf(stderr, "premap: %s\n", err.msg);
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    if (manifest_out_path != NULL && !dry_run) {
        st = pm_fs_write_atomic_file(manifest_out_path, pm_buf_as_slice(&out_json), 0644, &err);
        if (st != PM_OK) {
            fprintf(stderr, "premap: %s\n", err.msg);
            exit_code = PM_EXIT_ERR;
            goto cleanup;
        }
    }

    if (out_json.len > 0 && fwrite(out_json.data, 1, out_json.len, stdout) != out_json.len) {
        fprintf(stderr, "premap: failed writing manifest to stdout: %s\n", strerror(errno));
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fprintf(stderr, "premap: failed flushing stdout: %s\n", strerror(errno));
        exit_code = PM_EXIT_ERR;
        goto cleanup;
    }

    exit_code = PM_EXIT_OK;

cleanup:
    pm_fs_stage_abort(&stage);
    pm_tree_close(&tree);
    pm_buf_free(&out_json);
    free(entry_used);
    arrfree(rewrite_exts);
    arrfree(exclude_dirs);
    pm_arena_destroy(&arena);
    return exit_code;
}
