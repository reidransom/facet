#ifndef FACET_CONFIG_H
#define FACET_CONFIG_H

#include "arena.h"
#include "facet.h"
#include "url.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FACET_DEST_INDEX_NONE ((size_t)-1)

typedef enum {
    FACET_CFG_FMT_TOML = 0,
    FACET_CFG_FMT_YAML,
    FACET_CFG_FMT_JSON
} facet_config_format_t;

typedef struct {
    facet_slice_t name;
    facet_slice_t base_url;
    facet_path_layout_t path_layout;
    facet_slice_t strip_prefix;
    bool encode_paths;
} facet_dest_t;

typedef struct {
    facet_slice_t *patterns;
    size_t pattern_count;
    facet_slice_t destination;
    size_t dest_index;
} facet_route_t;

typedef struct {
    const char *config_path;
    const char *project_path;
    const char *target_name;
    const char *cdn_url;
    bool has_path_layout;
    facet_path_layout_t path_layout;
    const char *src_dir;
    const char *rev_dir;
    const char *const *rewrite_exts;
    size_t rewrite_ext_count;
    const char *const *exclude_dirs;
    size_t exclude_dir_count;
    bool allow_http;
    bool match_revved;
} facet_cli_overrides_t;

typedef struct facet_config {
    facet_slice_t src_dir;
    facet_slice_t rev_dir;
    facet_slice_t *rewrite_exts;
    size_t rewrite_ext_count;
    facet_slice_t *exclude_dirs;
    size_t exclude_dir_count;
    facet_slice_t default_destination;
    size_t default_dest_index;
    bool allow_http;
    facet_dest_t *destinations;
    size_t dest_count;
    facet_route_t *routes;
    size_t route_count;
} facet_config_t;

/*
 * Auto-discovers a config file in `cwd_or_null` (or current directory when
 * NULL) in strict priority order:
 *   facet.toml -> facet.yaml -> facet.yml -> facet.json -> project.toml
 *
 * Only regular files (via stat + S_ISREG) match. On match, writes the path
 * (NUL-terminated) into `found_path` and returns true. Otherwise resets
 * `found_path` and returns false.
 */
bool facet_config_discover(const char *cwd_or_null, facet_buf_t *found_path);

/*
 * Determines the config format from a file path's lowercased extension
 * (".toml", ".yaml", ".yml", ".json"). Returns false for unknown extensions.
 */
bool facet_config_format_from_path(const char *path, facet_config_format_t *out_fmt);

/*
 * Parses config bytes of format `fmt`, resolves the selected target profile
 * (with strict cross-target isolation) and CLI overrides (`cli` may be NULL),
 * validates all active destinations, routes, globs, and directory paths, and
 * writes the resolved effective config into `out` backed by `arena`.
 *
 * Secret redaction guarantee: error messages written to `err` NEVER echo raw
 * scalar values, unknown key names, or file excerpts from `bytes`.
 */
facet_status_t facet_config_parse_bytes(facet_slice_t bytes,
                                  facet_config_format_t fmt,
                                  const char *display_path,
                                  const facet_cli_overrides_t *cli,
                                  facet_arena_t *arena,
                                  facet_config_t *out,
                                  facet_err_t *err);

/*
 * Parses shared `project.toml` bytes (reading optional `[facet]`, `[cdnware]`
 * `src`/`dest`, and `[takeoff.<target>]` `cdn_base_url` while ignoring
 * unrelated tables), resolves the selected target profile (defaulting to
 * `"default"` for `[takeoff.default]`) and CLI overrides, and writes the
 * resolved effective config into `out` backed by `arena`.
 *
 * Secret redaction guarantee: error messages written to `err` NEVER echo raw
 * scalar values, unknown key names, or file excerpts from `bytes`.
 */
facet_status_t facet_config_parse_project_bytes(facet_slice_t bytes,
                                          const char *display_path,
                                          const facet_cli_overrides_t *cli,
                                          facet_arena_t *arena,
                                          facet_config_t *out,
                                          facet_err_t *err);

/*
 * High-level config loader for CLI usage:
 *   - `cli->project_path != NULL`: loads that explicit shared project.toml.
 *   - `cli->config_path == "-"`: disables discovery (CLI-only / zero-config).
 *   - `cli->config_path != NULL`: loads that explicit path (format by ext;
 *     basename `project.toml` uses shared project.toml parsing).
 *   - Otherwise: calls `facet_config_discover(NULL, ...)`.
 *   - When no config file is loaded, synthesizes config from CLI flags
 *     (e.g. `--cdn <url>`).
 *
 * Secret redaction guarantee: error messages NEVER echo raw scalar values.
 */
facet_status_t facet_config_load(const facet_cli_overrides_t *cli,
                           facet_arena_t *arena,
                           facet_config_t *out,
                           facet_err_t *err);

#endif /* FACET_CONFIG_H */
