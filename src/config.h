#ifndef PREMAP_CONFIG_H
#define PREMAP_CONFIG_H

#include "arena.h"
#include "premap.h"
#include "url.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PM_DEST_INDEX_NONE ((size_t)-1)

typedef enum {
    PM_CFG_FMT_TOML = 0,
    PM_CFG_FMT_YAML,
    PM_CFG_FMT_JSON
} pm_config_format_t;

typedef struct {
    pm_slice_t name;
    pm_slice_t base_url;
    pm_path_layout_t path_layout;
    pm_slice_t strip_prefix;
    bool encode_paths;
} pm_dest_t;

typedef struct {
    pm_slice_t *patterns;
    size_t pattern_count;
    pm_slice_t destination;
    size_t dest_index;
} pm_route_t;

typedef struct {
    const char *config_path;
    const char *project_path;
    const char *target_name;
    const char *cdn_url;
    bool has_path_layout;
    pm_path_layout_t path_layout;
    const char *src_dir;
    const char *rev_dir;
    const char *const *rewrite_exts;
    size_t rewrite_ext_count;
    const char *const *exclude_dirs;
    size_t exclude_dir_count;
    bool allow_http;
    bool match_revved;
} pm_cli_overrides_t;

typedef struct pm_config {
    pm_slice_t src_dir;
    pm_slice_t rev_dir;
    pm_slice_t *rewrite_exts;
    size_t rewrite_ext_count;
    pm_slice_t *exclude_dirs;
    size_t exclude_dir_count;
    pm_slice_t default_destination;
    size_t default_dest_index;
    bool allow_http;
    pm_dest_t *destinations;
    size_t dest_count;
    pm_route_t *routes;
    size_t route_count;
} pm_config_t;

/*
 * Auto-discovers a config file in `cwd_or_null` (or current directory when
 * NULL) in strict priority order:
 *   premap.toml -> premap.yaml -> premap.yml -> premap.json -> project.toml
 *
 * Only regular files (via stat + S_ISREG) match. On match, writes the path
 * (NUL-terminated) into `found_path` and returns true. Otherwise resets
 * `found_path` and returns false.
 */
bool pm_config_discover(const char *cwd_or_null, pm_buf_t *found_path);

/*
 * Determines the config format from a file path's lowercased extension
 * (".toml", ".yaml", ".yml", ".json"). Returns false for unknown extensions.
 */
bool pm_config_format_from_path(const char *path, pm_config_format_t *out_fmt);

/*
 * Parses config bytes of format `fmt`, resolves the selected target profile
 * (with strict cross-target isolation) and CLI overrides (`cli` may be NULL),
 * validates all active destinations, routes, globs, and directory paths, and
 * writes the resolved effective config into `out` backed by `arena`.
 *
 * Secret redaction guarantee: error messages written to `err` NEVER echo raw
 * scalar values, unknown key names, or file excerpts from `bytes`.
 */
pm_status_t pm_config_parse_bytes(pm_slice_t bytes,
                                  pm_config_format_t fmt,
                                  const char *display_path,
                                  const pm_cli_overrides_t *cli,
                                  pm_arena_t *arena,
                                  pm_config_t *out,
                                  pm_err_t *err);

/*
 * Parses shared `project.toml` bytes (reading optional `[premap]`, `[cdnware]`
 * `src`/`dest`, and `[takeoff.<target>]` `cdn_base_url` while ignoring
 * unrelated tables), resolves the selected target profile (defaulting to
 * `"default"` for `[takeoff.default]`) and CLI overrides, and writes the
 * resolved effective config into `out` backed by `arena`.
 *
 * Secret redaction guarantee: error messages written to `err` NEVER echo raw
 * scalar values, unknown key names, or file excerpts from `bytes`.
 */
pm_status_t pm_config_parse_project_bytes(pm_slice_t bytes,
                                          const char *display_path,
                                          const pm_cli_overrides_t *cli,
                                          pm_arena_t *arena,
                                          pm_config_t *out,
                                          pm_err_t *err);

/*
 * High-level config loader for CLI usage:
 *   - `cli->project_path != NULL`: loads that explicit shared project.toml.
 *   - `cli->config_path == "-"`: disables discovery (CLI-only / zero-config).
 *   - `cli->config_path != NULL`: loads that explicit path (format by ext;
 *     basename `project.toml` uses shared project.toml parsing).
 *   - Otherwise: calls `pm_config_discover(NULL, ...)`.
 *   - When no config file is loaded, synthesizes config from CLI flags
 *     (e.g. `--cdn <url>`).
 *
 * Secret redaction guarantee: error messages NEVER echo raw scalar values.
 */
pm_status_t pm_config_load(const pm_cli_overrides_t *cli,
                           pm_arena_t *arena,
                           pm_config_t *out,
                           pm_err_t *err);

#endif /* PREMAP_CONFIG_H */
