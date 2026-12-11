#include "facet.h"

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
#include "facet_atomic.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include "windows_path.h"
#include <fcntl.h>
#include <io.h>
#endif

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
            "  facet [OPTIONS] <INPUT_DIR>\n"
            "\n"
            "Input / Manifest:\n"
            "  --manifest PATH         Path to input JSON manifest, or \"-\" for stdin (required)\n"
            "  --match-revved          Also match canonical revved paths in site files\n"
            "\n"
            "Configuration & Targets:\n"
            "  --config PATH           Path to config (.toml/.yaml/.yml/.json), or \"-\" to disable discovery\n"
            "  --project PATH          Path to shared project.toml (auto-discovered if no facet.* exists)\n"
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
            "  -q, --quiet             Suppress writing the output JSON manifest to stdout\n"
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
    const facet_manifest_entry_t *const *pa = (const facet_manifest_entry_t *const *)a;
    const facet_manifest_entry_t *const *pb = (const facet_manifest_entry_t *const *)b;
    return facet_slice_cmp((*pa)->source_key, (*pb)->source_key);
}

static facet_status_t route_manifest_entries(const facet_config_t *cfg,
                                          facet_manifest_t *manifest,
                                          bool *route_used,
                                          facet_arena_t *arena,
                                          facet_err_t *err) {
    if (manifest->count == 0) {
        return FACET_OK;
    }

    facet_flatten_tracker_t flatten;
    facet_flatten_tracker_init(&flatten);

    facet_buf_t url_buf;
    facet_buf_init(&url_buf);

    facet_status_t st = FACET_OK;

    for (size_t i = 0; i < manifest->count; i++) {
        facet_manifest_entry_t *entry = &manifest->entries[i];
        facet_slice_t norm_key = facet_glob_normalize_key(entry->source_key);

        size_t dest_idx = FACET_DEST_INDEX_NONE;
        for (size_t r = 0; r < cfg->route_count; r++) {
            const facet_route_t *route = &cfg->routes[r];
            bool matched = false;
            for (size_t p = 0; p < route->pattern_count; p++) {
                if (facet_glob_match(route->patterns[p], norm_key)) {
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

        if (dest_idx == FACET_DEST_INDEX_NONE) {
            dest_idx = cfg->default_dest_index;
        }
        if (dest_idx == FACET_DEST_INDEX_NONE || dest_idx >= cfg->dest_count) {
            facet_err_set(err, FACET_ERR_ROUTE,
                       "no destination configured for manifest entry '%.*s'",
                       (int)entry->source_key.len,
                       (const char *)entry->source_key.ptr);
            st = FACET_ERR_ROUTE;
            goto cleanup;
        }

        const facet_dest_t *dest = &cfg->destinations[dest_idx];
        if (dest->path_layout == FACET_LAYOUT_FLATTEN) {
            if (!facet_flatten_collision_check(&flatten, dest_idx, entry->revved_path, err)) {
                st = (err->code != FACET_OK) ? (facet_status_t)err->code : FACET_ERR_COLLISION;
                goto cleanup;
            }
        }

        if (!facet_build_dest_url(dest->base_url,
                               dest->path_layout,
                               dest->strip_prefix,
                               dest->encode_paths,
                               entry->revved_path,
                               &url_buf,
                               err)) {
            st = (err->code != FACET_OK) ? (facet_status_t)err->code : FACET_ERR_URL;
            goto cleanup;
        }

        char *url_copy = facet_arena_strndup(arena, facet_buf_as_slice(&url_buf));
        if (url_copy == NULL) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory storing resolved target URL");
            st = FACET_ERR_NOMEM;
            goto cleanup;
        }
        entry->target_url = facet_slice_from_bytes(url_copy, url_buf.len);
    }

cleanup:
    facet_buf_free(&url_buf);
    facet_flatten_tracker_free(&flatten);
    return st;
}

static facet_status_t check_strict_usage(const facet_config_t *cfg,
                                      const bool *route_used,
                                      const facet_manifest_t *manifest,
                                      const FACET_ATOMIC(uint_least8_t) *entry_used,
                                      facet_err_t *err) {
    size_t unused_routes = 0;
    for (size_t r = 0; r < cfg->route_count; r++) {
        if (route_used == NULL || !route_used[r]) {
            unused_routes++;
            fprintf(stderr,
                    "facet: strict: unused route[%zu] (destination '%.*s')\n",
                    r,
                    (int)cfg->routes[r].destination.len,
                    (const char *)cfg->routes[r].destination.ptr);
        }
    }

    size_t unused_entries = 0;
    const facet_manifest_entry_t **unused_list = NULL;
    if (manifest->count > 0) {
        unused_list = calloc(manifest->count, sizeof(const facet_manifest_entry_t *));
        if (unused_list == NULL) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory checking strict mode diagnostics");
            return FACET_ERR_NOMEM;
        }
        for (size_t i = 0; i < manifest->count; i++) {
            uint_least8_t used = 0;
            if (entry_used != NULL) {
                used = facet_atomic_load_explicit(&entry_used[i], memory_order_relaxed);
            }
            if (used == 0) {
                unused_list[unused_entries++] = &manifest->entries[i];
            }
        }
        if (unused_entries > 1) {
            qsort(unused_list, unused_entries, sizeof(const facet_manifest_entry_t *),
                  cmp_entry_ptr_by_source_key);
        }
        for (size_t i = 0; i < unused_entries; i++) {
            fprintf(stderr,
                    "facet: strict: unreferenced manifest entry '%.*s'\n",
                    (int)unused_list[i]->source_key.len,
                    (const char *)unused_list[i]->source_key.ptr);
        }
        free(unused_list);
    }

    if (unused_routes > 0 || unused_entries > 0) {
        facet_err_set(err, FACET_ERR_STRICT,
                   "strict mode check failed (%zu unused route(s), %zu unreferenced manifest entry/entries)",
                   unused_routes, unused_entries);
        return FACET_ERR_STRICT;
    }

    return FACET_OK;
}

#ifdef _WIN32
static int facet_cli(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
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
        {"quiet", 'q', OPTPARSE_NONE},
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

    int exit_code = FACET_EXIT_ERR;

    facet_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));

    const char *manifest_path = NULL;
    const char *out_dir = NULL;
    const char *manifest_out_path = NULL;
    bool in_place = false;
    bool dry_run = false;
    bool quiet = false;
    bool strict = false;
    bool has_link_mode = false;
    facet_link_mode_t link_mode = FACET_LINK_COPY;

    const char **rewrite_exts = NULL;
    const char **exclude_dirs = NULL;

    facet_arena_t arena;
    facet_arena_init(&arena, 0);

    facet_tree_t tree;
    facet_tree_init(&tree);

    facet_stage_t stage;
    facet_stage_init(&stage);

    facet_buf_t out_json;
    facet_buf_init(&out_json);

    FACET_ATOMIC(uint_least8_t) *entry_used = NULL;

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
            if (!facet_path_layout_parse(facet_slice_from_cstr(options.optarg), &cli.path_layout)) {
                fprintf(stderr,
                        "facet: invalid --path-layout '%s' (expected preserve, flatten, or strip_prefix)\n",
                        options.optarg);
                exit_code = FACET_EXIT_USAGE;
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
            if (!facet_link_mode_parse(options.optarg, &link_mode)) {
                fprintf(stderr,
                        "facet: invalid --link-mode '%s' (expected copy, hardlink, or symlink)\n",
                        options.optarg);
                exit_code = FACET_EXIT_USAGE;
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
        case 'q':
            quiet = true;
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
            exit_code = FACET_EXIT_OK;
            goto cleanup;
        case 'V':
            printf("facet %s\n", FACET_VERSION_STRING);
            exit_code = FACET_EXIT_OK;
            goto cleanup;
        case '?':
            fprintf(stderr, "facet: %s\n", options.errmsg);
            exit_code = FACET_EXIT_USAGE;
            goto cleanup;
        default:
            fprintf(stderr, "facet: unexpected option\n");
            exit_code = FACET_EXIT_USAGE;
            goto cleanup;
        }
    }

    char *input_dir = optparse_arg(&options);
    if (input_dir == NULL || input_dir[0] == '\0') {
        fprintf(stderr, "facet: missing required <INPUT_DIR> argument\n");
        print_usage(stderr);
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (optparse_arg(&options) != NULL) {
        fprintf(stderr, "facet: expected exactly one <INPUT_DIR> argument\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }

    if (manifest_path == NULL || manifest_path[0] == '\0') {
        fprintf(stderr, "facet: missing required option --manifest\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (cli.config_path != NULL && cli.project_path != NULL) {
        fprintf(stderr, "facet: --config and --project cannot be combined\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir != NULL && in_place) {
        fprintf(stderr, "facet: --out and --in-place cannot be combined\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir == NULL && !in_place && !dry_run) {
        fprintf(stderr, "facet: must specify one of --out, --in-place, or --dry-run\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (out_dir != NULL && out_dir[0] == '\0') {
        fprintf(stderr, "facet: --out directory must not be empty\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (manifest_out_path != NULL && manifest_out_path[0] == '\0') {
        fprintf(stderr, "facet: --manifest-out path must not be empty\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }
    if (has_link_mode && in_place) {
        fprintf(stderr, "facet: --link-mode cannot be combined with --in-place\n");
        exit_code = FACET_EXIT_USAGE;
        goto cleanup;
    }

    cli.rewrite_exts = rewrite_exts;
    cli.rewrite_ext_count = arrlenu(rewrite_exts);
    cli.exclude_dirs = exclude_dirs;
    cli.exclude_dir_count = arrlenu(exclude_dirs);

    facet_err_t err;
    facet_err_clear(&err);

    /* Stage 1: Load and resolve configuration & target profile. */
    facet_config_t cfg;
    facet_status_t st = facet_config_load(&cli, &arena, &cfg, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 2: Load and strictly validate input manifest. */
    facet_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    st = facet_manifest_load_file(manifest_path, &arena, &manifest, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 3: Route evaluation & destination URL construction. */
    bool *route_used = NULL;
    if (cfg.route_count > 0) {
        route_used = facet_arena_calloc(&arena, cfg.route_count, sizeof(bool));
        if (route_used == NULL) {
            fprintf(stderr, "facet: out of memory allocating route usage tracker\n");
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }
    }

    st = route_manifest_entries(&cfg, &manifest, route_used, &arena, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 4: Input safety checks & TOCTOU-resistant tree discovery. */
    if (out_dir != NULL) {
        st = facet_fs_check_out_overlap(input_dir, out_dir, &err);
        if (st != FACET_OK) {
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }
    }

    st = facet_fs_discover(input_dir, &cfg, &arena, &tree, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 5: Compile immutable site and per-directory revved automata. */
    facet_scanner_t *site_scanner = NULL;
    st = facet_scanner_compile_site(&manifest, cli.match_revved, &arena, &site_scanner, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    const facet_scanner_t **file_scanners = NULL;
    st = facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_scanner,
                                       &arena, &file_scanners, &err);
    if (st != FACET_OK) {
        fprintf(stderr, "facet: %s\n", err.msg);
        exit_code = FACET_EXIT_ERR;
        goto cleanup;
    }

    /* Stage 6: Execute workers (dry-run, atomic --out, or --in-place) & --strict. */
    if (manifest.count > 0 && strict) {
        entry_used = calloc(manifest.count, sizeof(FACET_ATOMIC(uint_least8_t)));
        if (entry_used == NULL) {
            fprintf(stderr, "facet: out of memory allocating strict tracking table\n");
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }
        for (size_t i = 0; i < manifest.count; i++) {
            facet_atomic_init(&entry_used[i], 0);
        }
    }

    facet_worker_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    if (dry_run) {
        if (strict) {
            facet_worker_opts_t wopts;
            memset(&wopts, 0, sizeof(wopts));
            wopts.tree = &tree;
            wopts.site_scanner = site_scanner;
            wopts.file_scanners = file_scanners;
            wopts.mode = FACET_MODE_DRY_RUN;
            wopts.link_mode = link_mode;
            wopts.stage_root_fd = -1;
            wopts.entry_used = entry_used;
            wopts.entry_used_count = manifest.count;

            st = facet_worker_run(&wopts, &stats, &err);
            if (st != FACET_OK) {
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }

            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != FACET_OK) {
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
        }
    } else if (out_dir != NULL) {
        st = facet_fs_stage_begin(out_dir, &tree, &stage, &err);
        if (st != FACET_OK) {
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }

        facet_worker_opts_t wopts;
        memset(&wopts, 0, sizeof(wopts));
        wopts.tree = &tree;
        wopts.site_scanner = site_scanner;
        wopts.file_scanners = file_scanners;
        wopts.mode = FACET_MODE_OUT;
        wopts.link_mode = link_mode;
        wopts.stage_root_fd = stage.stage_root_fd;
        wopts.entry_used = entry_used;
        wopts.entry_used_count = strict ? manifest.count : 0;

        st = facet_worker_run(&wopts, &stats, &err);
        if (st != FACET_OK) {
            facet_fs_stage_abort(&stage);
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }

        if (strict) {
            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != FACET_OK) {
                facet_fs_stage_abort(&stage);
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
        }

        st = facet_fs_stage_commit(&stage, &err);
        if (st != FACET_OK) {
            facet_fs_stage_abort(&stage);
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }
    } else if (in_place) {
        /*
         * When --strict is combined with --in-place, run a read-only pass
         * first so fail-before-write holds with zero partial mutation if any
         * route or manifest entry is unused.
         */
        if (strict) {
            facet_worker_opts_t dry_opts;
            memset(&dry_opts, 0, sizeof(dry_opts));
            dry_opts.tree = &tree;
            dry_opts.site_scanner = site_scanner;
            dry_opts.file_scanners = file_scanners;
            dry_opts.mode = FACET_MODE_DRY_RUN;
            dry_opts.link_mode = link_mode;
            dry_opts.stage_root_fd = -1;
            dry_opts.entry_used = entry_used;
            dry_opts.entry_used_count = manifest.count;

            st = facet_worker_run(&dry_opts, &stats, &err);
            if (st != FACET_OK) {
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }

            st = check_strict_usage(&cfg, route_used, &manifest, entry_used, &err);
            if (st != FACET_OK) {
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
        }

        facet_worker_opts_t wopts;
        memset(&wopts, 0, sizeof(wopts));
        wopts.tree = &tree;
        wopts.site_scanner = site_scanner;
        wopts.file_scanners = file_scanners;
        wopts.mode = FACET_MODE_IN_PLACE;
        wopts.link_mode = link_mode;
        wopts.stage_root_fd = -1;
        wopts.entry_used = NULL;
        wopts.entry_used_count = 0;

        st = facet_worker_run(&wopts, &stats, &err);
        if (st != FACET_OK) {
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }
    }

    /* Stage 7: Emit deterministic sorted JSON manifest to --manifest-out & stdout. */
    bool write_manifest_file = (manifest_out_path != NULL && !dry_run);
    if (!quiet || write_manifest_file) {
        st = facet_manifest_emit(manifest.entries, manifest.count, &out_json, &err);
        if (st != FACET_OK) {
            fprintf(stderr, "facet: %s\n", err.msg);
            exit_code = FACET_EXIT_ERR;
            goto cleanup;
        }

        if (write_manifest_file) {
            st = facet_fs_write_atomic_file(manifest_out_path, facet_buf_as_slice(&out_json), 0644, &err);
            if (st != FACET_OK) {
                fprintf(stderr, "facet: %s\n", err.msg);
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
        }

        if (!quiet) {
            if (out_json.len > 0 && fwrite(out_json.data, 1, out_json.len, stdout) != out_json.len) {
                fprintf(stderr, "facet: failed writing manifest to stdout: %s\n", strerror(errno));
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
            if (fflush(stdout) != 0 || ferror(stdout)) {
                fprintf(stderr, "facet: failed flushing stdout: %s\n", strerror(errno));
                exit_code = FACET_EXIT_ERR;
                goto cleanup;
            }
        }
    }

    exit_code = FACET_EXIT_OK;

cleanup:
    facet_fs_stage_abort(&stage);
    facet_tree_close(&tree);
    facet_buf_free(&out_json);
    free(entry_used);
    arrfree(rewrite_exts);
    arrfree(exclude_dirs);
    facet_arena_destroy(&arena);
    return exit_code;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wargv) {
    /* Keep redirected manifests byte-for-byte identical across platforms. */
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0) {
        perror("facet: setting binary stream mode");
        return FACET_EXIT_ERR;
    }
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv) { perror("facet: allocating arguments"); return FACET_EXIT_ERR; }
    int i = 0;
    for (; i < argc; ++i) if (!(argv[i] = win_utf8(wargv[i]))) break;
    int rc = FACET_EXIT_ERR;
    if (i == argc) rc = facet_cli(argc, argv);
    else perror("facet: encoding arguments");
    while (i) free(argv[--i]);
    free(argv);
    return rc;
}
#endif
