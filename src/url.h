#ifndef PREMAP_URL_H
#define PREMAP_URL_H

#include "arena.h"
#include "premap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PM_LAYOUT_PRESERVE = 0,
    PM_LAYOUT_FLATTEN,
    PM_LAYOUT_STRIP_PREFIX
} pm_path_layout_t;

/*
 * Parses a layout name ("preserve", "flatten", "strip_prefix") into `out`.
 * Returns false if `s` is not a recognized layout name.
 */
bool pm_path_layout_parse(pm_slice_t s, pm_path_layout_t *out);

/*
 * Strictly validates a destination `base_url`:
 *   - Scheme must be "https://" (or "http://" iff `allow_http == true`).
 *   - Non-empty valid hostname (or bracketed IPv6 literal) with optional :port.
 *   - No userinfo ('@'), whitespace, ASCII control bytes (< 0x20 or 0x7F), or '\'.
 *   - Path must start with '/' and end with '/'.
 *   - No '?' query string or '#' fragment.
 *   - No empty path segments ("//"), dot segments ("." or ".."), or
 *     percent-encoded path separators ("%2f", "%2F", "%5c", "%5C").
 *
 * Secret redaction: error messages written to `err` NEVER echo any substring
 * of the raw `url` input.
 */
bool pm_validate_base_url(pm_slice_t url, bool allow_http, pm_err_t *err);

/*
 * Encodes `path` in a single pass using cdnware-compatible RFC 3986 path
 * encoding: ASCII [A-Za-z0-9\-._~/] remain literal; every other byte is
 * encoded as uppercase "%HH". Resets `out` and appends a trailing NUL byte
 * without incrementing `out->len`.
 */
bool pm_encode_rfc3986_path(pm_slice_t path, pm_buf_t *out);

/*
 * Normalizes a POSIX relative or root-relative asset path via cwalk:
 *   - Rejects empty input, NUL/control bytes, backslashes, and ".." segments.
 *   - Strips leading '/' and normalizes redundant slashes / "." segments.
 *   - Rejects paths that normalize to empty or ".".
 * Resets `out` and appends a trailing NUL byte without incrementing `out->len`.
 */
bool pm_normalize_rel_path(pm_slice_t path, pm_buf_t *out, pm_err_t *err);

/*
 * Constructs the full destination absolute URL for `revved_path` by applying
 * `layout` (preserve | flatten | strip_prefix), optionally RFC 3986 encoding
 * the resulting relative path, and joining it onto `base_url`.
 * Resets `out` and appends a trailing NUL byte without incrementing `out->len`.
 */
bool pm_build_dest_url(pm_slice_t base_url,
                       pm_path_layout_t layout,
                       pm_slice_t strip_prefix,
                       bool encode_paths,
                       pm_slice_t revved_path,
                       pm_buf_t *out,
                       pm_err_t *err);

/* -------------------------------------------------------------------------
 * Flatten collision tracker
 * ------------------------------------------------------------------------- */

typedef struct pm_flatten_entry {
    char *key;
    const char *value; /* canonical normalized revved path */
} pm_flatten_entry_t;

typedef struct {
    pm_flatten_entry_t *map;
    pm_arena_t arena;
} pm_flatten_tracker_t;

void pm_flatten_tracker_init(pm_flatten_tracker_t *tracker);
void pm_flatten_tracker_free(pm_flatten_tracker_t *tracker);

/*
 * Records `(dest_idx, basename(norm(revved_path))) -> norm(revved_path)`.
 * Succeeds if unseen or if the same canonical normalized revved path is seen
 * again (deduplicated manifest entries). Fails with PM_ERR_COLLISION if a
 * distinct canonical revved path flattens to the same basename on `dest_idx`.
 */
bool pm_flatten_collision_check(pm_flatten_tracker_t *tracker,
                                size_t dest_idx,
                                pm_slice_t revved_path,
                                pm_err_t *err);

#endif /* PREMAP_URL_H */
