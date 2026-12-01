#ifndef FACET_URL_H
#define FACET_URL_H

#include "arena.h"
#include "facet.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FACET_LAYOUT_PRESERVE = 0,
    FACET_LAYOUT_FLATTEN,
    FACET_LAYOUT_STRIP_PREFIX
} facet_path_layout_t;

/*
 * Parses a layout name ("preserve", "flatten", "strip_prefix") into `out`.
 * Returns false if `s` is not a recognized layout name.
 */
bool facet_path_layout_parse(facet_slice_t s, facet_path_layout_t *out);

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
bool facet_validate_base_url(facet_slice_t url, bool allow_http, facet_err_t *err);

/*
 * Encodes `path` in a single pass using cdnware-compatible RFC 3986 path
 * encoding: ASCII [A-Za-z0-9\-._~/] remain literal; every other byte is
 * encoded as uppercase "%HH". Resets `out` and appends a trailing NUL byte
 * without incrementing `out->len`.
 */
bool facet_encode_rfc3986_path(facet_slice_t path, facet_buf_t *out);

/*
 * Normalizes a POSIX relative or root-relative asset path via cwalk:
 *   - Rejects empty input, NUL/control bytes, backslashes, and ".." segments.
 *   - Strips leading '/' and normalizes redundant slashes / "." segments.
 *   - Rejects paths that normalize to empty or ".".
 * Resets `out` and appends a trailing NUL byte without incrementing `out->len`.
 */
bool facet_normalize_rel_path(facet_slice_t path, facet_buf_t *out, facet_err_t *err);

/*
 * Constructs the full destination absolute URL for `revved_path` by applying
 * `layout` (preserve | flatten | strip_prefix), optionally RFC 3986 encoding
 * the resulting relative path, and joining it onto `base_url`.
 * Resets `out` and appends a trailing NUL byte without incrementing `out->len`.
 */
bool facet_build_dest_url(facet_slice_t base_url,
                       facet_path_layout_t layout,
                       facet_slice_t strip_prefix,
                       bool encode_paths,
                       facet_slice_t revved_path,
                       facet_buf_t *out,
                       facet_err_t *err);

/* -------------------------------------------------------------------------
 * Flatten collision tracker
 * ------------------------------------------------------------------------- */

typedef struct facet_flatten_entry {
    char *key;
    const char *value; /* canonical normalized revved path */
} facet_flatten_entry_t;

typedef struct {
    facet_flatten_entry_t *map;
    facet_arena_t arena;
} facet_flatten_tracker_t;

void facet_flatten_tracker_init(facet_flatten_tracker_t *tracker);
void facet_flatten_tracker_free(facet_flatten_tracker_t *tracker);

/*
 * Records `(dest_idx, basename(norm(revved_path))) -> norm(revved_path)`.
 * Succeeds if unseen or if the same canonical normalized revved path is seen
 * again (deduplicated manifest entries). Fails with FACET_ERR_COLLISION if a
 * distinct canonical revved path flattens to the same basename on `dest_idx`.
 */
bool facet_flatten_collision_check(facet_flatten_tracker_t *tracker,
                                size_t dest_idx,
                                facet_slice_t revved_path,
                                facet_err_t *err);

#endif /* FACET_URL_H */
