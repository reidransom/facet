#ifndef PREMAP_MANIFEST_H
#define PREMAP_MANIFEST_H

#include "arena.h"
#include "premap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Single manifest mapping entry.
 *
 * `source_key` and `revved_path` are arena-owned slices (NUL-terminated at
 * `ptr[len]` for interoperability while always carrying explicit lengths).
 * `target_url` is populated during route evaluation and starts empty after
 * parsing.
 */
typedef struct {
    pm_slice_t source_key;
    pm_slice_t revved_path;
    pm_slice_t target_url;
    bool is_external;
} pm_manifest_entry_t;

typedef struct pm_manifest {
    pm_manifest_entry_t *entries;
    size_t count;
} pm_manifest_t;

/*
 * Strictly parses and validates a flat JSON object (`string -> string`)
 * manifest from `json_bytes`, allocating entry strings and array storage from
 * `arena`.
 *
 * Enforces:
 *   - Strict JSON syntax, no trailing tokens, valid UTF-8, object root,
 *     string-only values, no embedded NUL bytes, no duplicate keys.
 *   - Source keys: local root-relative ("/...") or external ("https://...").
 *   - Revved values: root-relative or relative paths with no scheme/origin,
 *     no backslashes, no ".." segments, no query/fragment, no control bytes.
 *   - Empty object "{}" succeeds with `out->count == 0`, `out->entries == NULL`.
 */
pm_status_t pm_manifest_parse(pm_slice_t json_bytes,
                              pm_arena_t *arena,
                              pm_manifest_t *out,
                              pm_err_t *err);

/*
 * Reads an entire manifest from `path` (or `stdin` when `strcmp(path, "-") == 0`)
 * with overflow-checked buffer growth, then validates it via `pm_manifest_parse`.
 */
pm_status_t pm_manifest_load_file(const char *path,
                                  pm_arena_t *arena,
                                  pm_manifest_t *out,
                                  pm_err_t *err);

/*
 * Emits a deterministic, raw UTF-8 byte-sorted, pretty-printed JSON manifest
 * terminated by a trailing '\n' into `out` without mutating `entries`.
 *
 * Each entry emits `source_key -> target_url` when `target_url.len > 0`,
 * falling back to `revved_path` when `target_url` has not yet been populated.
 * Empty manifests (`count == 0`) emit "{}\n".
 * Resets `out` and appends a trailing NUL byte without incrementing `out->len`.
 */
pm_status_t pm_manifest_emit(const pm_manifest_entry_t *entries,
                             size_t count,
                             pm_buf_t *out,
                             pm_err_t *err);

#endif /* PREMAP_MANIFEST_H */
