#include "url.h"

#include "cwalk.h"
#include "stb_ds.h"

#include <stdio.h>
#include <string.h>

static inline bool facet_is_ascii_digit(uint8_t c) {
    return c >= (uint8_t)'0' && c <= (uint8_t)'9';
}

static inline bool facet_is_ascii_alpha(uint8_t c) {
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
           (c >= (uint8_t)'a' && c <= (uint8_t)'z');
}

static inline bool facet_is_ascii_alnum(uint8_t c) {
    return facet_is_ascii_alpha(c) || facet_is_ascii_digit(c);
}

static inline bool facet_is_ascii_hex(uint8_t c) {
    return facet_is_ascii_digit(c) ||
           (c >= (uint8_t)'A' && c <= (uint8_t)'F') ||
           (c >= (uint8_t)'a' && c <= (uint8_t)'f');
}

static inline bool facet_is_rfc3986_path_literal(uint8_t c) {
    return facet_is_ascii_alnum(c) ||
           c == (uint8_t)'-' ||
           c == (uint8_t)'.' ||
           c == (uint8_t)'_' ||
           c == (uint8_t)'~' ||
           c == (uint8_t)'/';
}

static bool facet_is_valid_port(const uint8_t *s, size_t len) {
    if (len == 0 || len > 5) {
        return false;
    }
    uint32_t port = 0;
    for (size_t i = 0; i < len; i++) {
        if (!facet_is_ascii_digit(s[i])) {
            return false;
        }
        port = port * 10u + (uint32_t)(s[i] - (uint8_t)'0');
    }
    return port >= 1u && port <= 65535u;
}

static bool facet_is_valid_ipv4(const uint8_t *s, size_t len) {
    if (len < 7 || len > 15) {
        return false;
    }
    size_t i = 0;
    for (int octet = 0; octet < 4; octet++) {
        if (octet > 0) {
            if (i >= len || s[i] != (uint8_t)'.') {
                return false;
            }
            i++;
        }
        if (i >= len || !facet_is_ascii_digit(s[i])) {
            return false;
        }
        if (s[i] == (uint8_t)'0' && i + 1 < len && facet_is_ascii_digit(s[i + 1])) {
            return false; /* reject leading zeroes */
        }
        uint32_t val = 0;
        size_t digits = 0;
        while (i < len && facet_is_ascii_digit(s[i])) {
            val = val * 10u + (uint32_t)(s[i] - (uint8_t)'0');
            digits++;
            i++;
            if (digits > 3 || val > 255u) {
                return false;
            }
        }
    }
    return i == len;
}

static bool facet_is_valid_ipv6(const uint8_t *s, size_t len) {
    if (len < 2 || len > 45) {
        return false;
    }

    size_t i = 0;
    int groups = 0;
    bool has_compress = false;

    if (s[0] == (uint8_t)':') {
        if (s[1] != (uint8_t)':') {
            return false;
        }
        has_compress = true;
        i = 2;
        if (i == len) {
            return true; /* "::" */
        }
    }

    while (i < len) {
        /* Check whether the remainder starts an embedded IPv4 dotted quad. */
        bool has_dot_before_colon = false;
        for (size_t j = i; j < len && s[j] != (uint8_t)':'; j++) {
            if (s[j] == (uint8_t)'.') {
                has_dot_before_colon = true;
                break;
            }
        }
        if (has_dot_before_colon) {
            if (!facet_is_valid_ipv4(s + i, len - i)) {
                return false;
            }
            groups += 2;
            i = len;
            break;
        }

        size_t hex_len = 0;
        while (i < len && facet_is_ascii_hex(s[i])) {
            hex_len++;
            i++;
            if (hex_len > 4) {
                return false;
            }
        }
        if (hex_len == 0) {
            return false;
        }
        groups++;

        if (i == len) {
            break;
        }
        if (s[i] != (uint8_t)':') {
            return false;
        }
        i++;
        if (i == len) {
            return false; /* trailing single ':' */
        }
        if (s[i] == (uint8_t)':') {
            if (has_compress) {
                return false; /* multiple "::" */
            }
            has_compress = true;
            i++;
            if (i == len) {
                break; /* trailing "::" */
            }
        }
    }

    if (has_compress) {
        return groups <= 7;
    }
    return groups == 8;
}

static bool facet_is_valid_hostname(const uint8_t *s, size_t len) {
    if (len == 0) {
        return false;
    }
    if (s[0] == (uint8_t)'.') {
        return false;
    }

    /* Allow a single trailing '.' for FQDN (e.g. "cdn.example.com."). */
    size_t eff_len = len;
    if (s[eff_len - 1] == (uint8_t)'.') {
        eff_len--;
        if (eff_len == 0) {
            return false;
        }
    }

    bool has_alnum = false;
    size_t label_start = 0;
    for (size_t i = 0; i <= eff_len; i++) {
        if (i == eff_len || s[i] == (uint8_t)'.') {
            size_t label_len = i - label_start;
            if (label_len == 0) {
                return false; /* empty label ("..") */
            }
            if (s[label_start] == (uint8_t)'-' || s[i - 1] == (uint8_t)'-') {
                return false; /* label must not start or end with '-' */
            }
            label_start = i + 1;
            continue;
        }
        uint8_t c = s[i];
        if (facet_is_ascii_alnum(c)) {
            has_alnum = true;
        } else if (c == (uint8_t)'-' || c == (uint8_t)'_') {
            /* valid hostname punctuation */
        } else {
            return false;
        }
    }
    return has_alnum;
}

static bool facet_encode_rfc3986_path_append(facet_slice_t path, facet_buf_t *out) {
    static const char hex_digits[] = "0123456789ABCDEF";
    if (out == NULL) {
        return false;
    }
    if (path.len == 0) {
        return true;
    }
    if (path.ptr == NULL) {
        return false;
    }

    if (!facet_buf_reserve(out, path.len)) {
        return false;
    }

    for (size_t i = 0; i < path.len; i++) {
        uint8_t c = path.ptr[i];
        if (facet_is_rfc3986_path_literal(c)) {
            if (!facet_buf_append_byte(out, c)) {
                return false;
            }
        } else {
            uint8_t enc[3];
            enc[0] = (uint8_t)'%';
            enc[1] = (uint8_t)hex_digits[(c >> 4) & 0x0Fu];
            enc[2] = (uint8_t)hex_digits[c & 0x0Fu];
            if (!facet_buf_append(out, enc, sizeof(enc))) {
                return false;
            }
        }
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

bool facet_path_layout_parse(facet_slice_t s, facet_path_layout_t *out) {
    if (facet_slice_eq(s, facet_slice_from_cstr("preserve"))) {
        if (out != NULL) {
            *out = FACET_LAYOUT_PRESERVE;
        }
        return true;
    }
    if (facet_slice_eq(s, facet_slice_from_cstr("flatten"))) {
        if (out != NULL) {
            *out = FACET_LAYOUT_FLATTEN;
        }
        return true;
    }
    if (facet_slice_eq(s, facet_slice_from_cstr("strip_prefix"))) {
        if (out != NULL) {
            *out = FACET_LAYOUT_STRIP_PREFIX;
        }
        return true;
    }
    return false;
}

bool facet_validate_base_url(facet_slice_t url, bool allow_http, facet_err_t *err) {
    facet_err_clear(err);

    if (url.len == 0 || url.ptr == NULL) {
        facet_err_set(err, FACET_ERR_URL, "base_url must not be empty");
        return false;
    }

    /* Reject control characters, whitespace, and backslashes anywhere. */
    for (size_t i = 0; i < url.len; i++) {
        uint8_t c = url.ptr[i];
        if (c < 0x20u || c == 0x7Fu) {
            facet_err_set(err, FACET_ERR_URL, "base_url must not contain control characters");
            return false;
        }
        if (c == (uint8_t)' ') {
            facet_err_set(err, FACET_ERR_URL, "base_url must not contain whitespace");
            return false;
        }
        if (c == (uint8_t)'\\') {
            facet_err_set(err, FACET_ERR_URL, "base_url must not contain backslashes");
            return false;
        }
    }

    /* Validate scheme. */
    size_t offset = 0;
    if (facet_slice_starts_with(url, facet_slice_from_cstr("https://"))) {
        offset = 8;
    } else if (facet_slice_starts_with(url, facet_slice_from_cstr("http://"))) {
        if (!allow_http) {
            facet_err_set(err, FACET_ERR_URL, "base_url scheme must be https");
            return false;
        }
        offset = 7;
    } else {
        if (allow_http) {
            facet_err_set(err, FACET_ERR_URL, "base_url scheme must be https or http");
        } else {
            facet_err_set(err, FACET_ERR_URL, "base_url scheme must be https");
        }
        return false;
    }

    /* Reject query string or fragment anywhere after scheme. */
    for (size_t i = offset; i < url.len; i++) {
        if (url.ptr[i] == (uint8_t)'?') {
            facet_err_set(err, FACET_ERR_URL, "base_url must not contain query string");
            return false;
        }
        if (url.ptr[i] == (uint8_t)'#') {
            facet_err_set(err, FACET_ERR_URL, "base_url must not contain fragment");
            return false;
        }
    }

    /* Locate start of path ('/'). */
    size_t slash_pos = offset;
    while (slash_pos < url.len && url.ptr[slash_pos] != (uint8_t)'/') {
        slash_pos++;
    }
    if (slash_pos == url.len) {
        facet_err_set(err, FACET_ERR_URL, "base_url path must start and end with '/'");
        return false;
    }

    /* Validate authority (host + optional :port). */
    const uint8_t *auth = url.ptr + offset;
    size_t auth_len = slash_pos - offset;
    if (auth_len == 0) {
        facet_err_set(err, FACET_ERR_URL, "base_url host must not be empty");
        return false;
    }
    if (memchr(auth, '@', auth_len) != NULL) {
        facet_err_set(err, FACET_ERR_URL, "base_url must not contain userinfo");
        return false;
    }

    if (auth[0] == (uint8_t)'[') {
        const uint8_t *close_bracket = memchr(auth + 1, ']', auth_len - 1);
        if (close_bracket == NULL) {
            facet_err_set(err, FACET_ERR_URL, "base_url has malformed IPv6 host");
            return false;
        }
        size_t close_idx = (size_t)(close_bracket - auth);
        if (!facet_is_valid_ipv6(auth + 1, close_idx - 1)) {
            facet_err_set(err, FACET_ERR_URL, "base_url has invalid IPv6 host");
            return false;
        }
        size_t after_idx = close_idx + 1;
        if (after_idx < auth_len) {
            if (auth[after_idx] != (uint8_t)':') {
                facet_err_set(err, FACET_ERR_URL, "base_url has invalid host or port");
                return false;
            }
            if (!facet_is_valid_port(auth + after_idx + 1, auth_len - (after_idx + 1))) {
                facet_err_set(err, FACET_ERR_URL, "base_url has invalid port");
                return false;
            }
        }
    } else {
        if (memchr(auth, '[', auth_len) != NULL || memchr(auth, ']', auth_len) != NULL) {
            facet_err_set(err, FACET_ERR_URL, "base_url has invalid host");
            return false;
        }
        const uint8_t *colon = memchr(auth, ':', auth_len);
        size_t host_len = auth_len;
        if (colon != NULL) {
            host_len = (size_t)(colon - auth);
            size_t port_len = auth_len - host_len - 1;
            if (!facet_is_valid_port(colon + 1, port_len)) {
                facet_err_set(err, FACET_ERR_URL, "base_url has invalid port");
                return false;
            }
        }
        if (host_len == 0) {
            facet_err_set(err, FACET_ERR_URL, "base_url host must not be empty");
            return false;
        }
        if (!facet_is_valid_hostname(auth, host_len)) {
            facet_err_set(err, FACET_ERR_URL, "base_url has invalid host");
            return false;
        }
    }

    /* Validate path: must start and end with '/'. */
    const uint8_t *path = url.ptr + slash_pos;
    size_t path_len = url.len - slash_pos;
    if (path_len == 0 || path[0] != (uint8_t)'/' || path[path_len - 1] != (uint8_t)'/') {
        facet_err_set(err, FACET_ERR_URL, "base_url path must start and end with '/'");
        return false;
    }

    /* Reject percent-encoded path separators (%2f, %2F, %5c, %5C). */
    for (size_t i = 0; i < path_len; i++) {
        if (path[i] == (uint8_t)'%' && i + 2 < path_len) {
            uint8_t h1 = path[i + 1];
            uint8_t h2 = path[i + 2];
            if ((h1 == (uint8_t)'2' && (h2 == (uint8_t)'f' || h2 == (uint8_t)'F')) ||
                (h1 == (uint8_t)'5' && (h2 == (uint8_t)'c' || h2 == (uint8_t)'C'))) {
                facet_err_set(err, FACET_ERR_URL,
                           "base_url must not contain percent-encoded path separators");
                return false;
            }
        }
    }

    /* Validate segments: reject empty segments ("//") and dot segments ("." / ".."). */
    if (path_len > 1) {
        size_t pos = 1;
        while (pos < path_len) {
            size_t next = pos;
            while (next < path_len && path[next] != (uint8_t)'/') {
                next++;
            }
            size_t seg_len = next - pos;
            if (seg_len == 0) {
                facet_err_set(err, FACET_ERR_URL, "base_url path must not contain empty segments");
                return false;
            }
            if ((seg_len == 1 && path[pos] == (uint8_t)'.') ||
                (seg_len == 2 && path[pos] == (uint8_t)'.' && path[pos + 1] == (uint8_t)'.')) {
                facet_err_set(err, FACET_ERR_URL, "base_url path must not contain dot segments");
                return false;
            }
            pos = next + 1;
        }
    }

    return true;
}

bool facet_encode_rfc3986_path(facet_slice_t path, facet_buf_t *out) {
    if (out == NULL) {
        return false;
    }
    facet_buf_reset(out);
    if (!facet_encode_rfc3986_path_append(path, out)) {
        facet_buf_reset(out);
        return false;
    }
    if (!facet_buf_append_nul(out)) {
        facet_buf_reset(out);
        return false;
    }
    return true;
}

bool facet_normalize_rel_path(facet_slice_t path, facet_buf_t *out, facet_err_t *err) {
    facet_err_clear(err);

    if (out == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "output buffer must not be NULL");
        return false;
    }
    facet_buf_reset(out);

    if (path.len == 0 || path.ptr == NULL) {
        facet_err_set(err, FACET_ERR_URL, "relative path must not be empty");
        return false;
    }

    for (size_t i = 0; i < path.len; i++) {
        uint8_t c = path.ptr[i];
        if (c < 0x20u || c == 0x7Fu) {
            facet_err_set(err, FACET_ERR_URL, "relative path must not contain control characters");
            return false;
        }
        if (c == (uint8_t)'\\') {
            facet_err_set(err, FACET_ERR_URL, "relative path must use POSIX '/' separators");
            return false;
        }
    }

    if (cwk_path_get_style() != CWK_STYLE_UNIX) {
        cwk_path_set_style(CWK_STYLE_UNIX);
    }

    facet_buf_t tmp;
    facet_buf_t norm;
    facet_buf_init(&tmp);
    facet_buf_init(&norm);

    bool ok = false;
    if (!facet_buf_append_slice(&tmp, path) || !facet_buf_append_nul(&tmp)) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory normalizing path");
        goto cleanup;
    }

    /* Reject any '..' segment before normalization so traversal cannot be masked. */
    struct cwk_segment seg;
    if (cwk_path_get_first_segment((const char *)tmp.data, &seg)) {
        do {
            if (cwk_path_get_segment_type(&seg) == CWK_BACK) {
                facet_err_set(err, FACET_ERR_URL, "relative path must not contain '..' segment");
                goto cleanup;
            }
        } while (cwk_path_get_next_segment(&seg));
    }

    size_t norm_len = cwk_path_normalize((const char *)tmp.data, NULL, 0);
    size_t buf_needed = 0;
    if (!facet_add_size(norm_len, 1, &buf_needed) || !facet_buf_reserve(&norm, buf_needed)) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory normalizing path");
        goto cleanup;
    }

    cwk_path_normalize((const char *)tmp.data, (char *)norm.data, buf_needed);
    norm.len = norm_len;

    size_t start = 0;
    while (start < norm.len && norm.data[start] == (uint8_t)'/') {
        start++;
    }
    size_t rel_len = norm.len - start;

    if (rel_len == 0 || (rel_len == 1 && norm.data[start] == (uint8_t)'.')) {
        facet_err_set(err, FACET_ERR_URL, "relative path must not be empty");
        goto cleanup;
    }

    if (!facet_buf_append(out, norm.data + start, rel_len) || !facet_buf_append_nul(out)) {
        facet_buf_reset(out);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory normalizing path");
        goto cleanup;
    }

    ok = true;

cleanup:
    facet_buf_free(&tmp);
    facet_buf_free(&norm);
    return ok;
}

bool facet_build_dest_url(facet_slice_t base_url,
                       facet_path_layout_t layout,
                       facet_slice_t strip_prefix,
                       bool encode_paths,
                       facet_slice_t revved_path,
                       facet_buf_t *out,
                       facet_err_t *err) {
    facet_err_clear(err);

    if (out == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "output buffer must not be NULL");
        return false;
    }
    facet_buf_reset(out);

    if (base_url.len == 0 || base_url.ptr == NULL || base_url.ptr[base_url.len - 1] != (uint8_t)'/') {
        facet_err_set(err, FACET_ERR_URL, "base_url must be non-empty and end with '/'");
        return false;
    }

    facet_buf_t norm_rel;
    facet_buf_t norm_prefix;
    facet_buf_init(&norm_rel);
    facet_buf_init(&norm_prefix);

    bool ok = false;
    if (!facet_normalize_rel_path(revved_path, &norm_rel, err)) {
        goto cleanup;
    }

    facet_slice_t transformed = {NULL, 0};
    switch (layout) {
        case FACET_LAYOUT_PRESERVE:
            transformed = facet_buf_as_slice(&norm_rel);
            break;

        case FACET_LAYOUT_FLATTEN: {
            const char *base = NULL;
            size_t base_len = 0;
            cwk_path_get_basename((const char *)norm_rel.data, &base, &base_len);
            if (base == NULL || base_len == 0) {
                facet_err_set(err, FACET_ERR_URL, "revved path has no basename");
                goto cleanup;
            }
            transformed = facet_slice_from_bytes(base, base_len);
            break;
        }

        case FACET_LAYOUT_STRIP_PREFIX: {
            facet_err_t prefix_err;
            if (!facet_normalize_rel_path(strip_prefix, &norm_prefix, &prefix_err)) {
                facet_err_set(err, FACET_ERR_URL, "strip_prefix must be a valid non-empty path");
                goto cleanup;
            }
            if (!facet_buf_append_byte(&norm_prefix, (uint8_t)'/')) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory normalizing strip_prefix");
                goto cleanup;
            }

            facet_slice_t rel_slice = facet_buf_as_slice(&norm_rel);
            facet_slice_t prefix_slice = facet_buf_as_slice(&norm_prefix);
            if (!facet_slice_starts_with(rel_slice, prefix_slice)) {
                facet_err_set(err, FACET_ERR_URL,
                           "revved path does not start with configured strip_prefix");
                goto cleanup;
            }

            size_t rem_len = rel_slice.len - prefix_slice.len;
            if (rem_len == 0) {
                facet_err_set(err, FACET_ERR_URL, "strip_prefix leaves empty path remainder");
                goto cleanup;
            }
            transformed = facet_slice_from_bytes(rel_slice.ptr + prefix_slice.len, rem_len);
            break;
        }

        default:
            facet_err_set(err, FACET_ERR_URL, "unknown path layout");
            goto cleanup;
    }

    if (!facet_buf_append_slice(out, base_url)) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory building destination URL");
        goto cleanup;
    }

    if (encode_paths) {
        if (!facet_encode_rfc3986_path_append(transformed, out)) {
            facet_buf_reset(out);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory encoding destination URL");
            goto cleanup;
        }
    } else {
        if (!facet_buf_append_slice(out, transformed)) {
            facet_buf_reset(out);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory building destination URL");
            goto cleanup;
        }
    }

    if (!facet_buf_append_nul(out)) {
        facet_buf_reset(out);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory building destination URL");
        goto cleanup;
    }

    ok = true;

cleanup:
    facet_buf_free(&norm_rel);
    facet_buf_free(&norm_prefix);
    return ok;
}

/* -------------------------------------------------------------------------
 * Flatten collision tracker
 * ------------------------------------------------------------------------- */

void facet_flatten_tracker_init(facet_flatten_tracker_t *tracker) {
    if (tracker == NULL) {
        return;
    }
    tracker->map = NULL;
    facet_arena_init(&tracker->arena, 0);
}

void facet_flatten_tracker_free(facet_flatten_tracker_t *tracker) {
    if (tracker == NULL) {
        return;
    }
    shfree(tracker->map);
    facet_arena_destroy(&tracker->arena);
}

bool facet_flatten_collision_check(facet_flatten_tracker_t *tracker,
                                size_t dest_idx,
                                facet_slice_t revved_path,
                                facet_err_t *err) {
    facet_err_clear(err);

    if (tracker == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "flatten tracker must not be NULL");
        return false;
    }

    facet_buf_t norm_rel;
    facet_buf_t key_buf;
    facet_buf_init(&norm_rel);
    facet_buf_init(&key_buf);

    bool ok = false;
    if (!facet_normalize_rel_path(revved_path, &norm_rel, err)) {
        goto cleanup;
    }

    const char *base = NULL;
    size_t base_len = 0;
    cwk_path_get_basename((const char *)norm_rel.data, &base, &base_len);
    if (base == NULL || base_len == 0) {
        facet_err_set(err, FACET_ERR_URL, "revved path has no basename");
        goto cleanup;
    }

    /* Composite key: "<dest_idx>\x1f<basename>" (\x1f cannot occur in normalized paths). */
    char idx_str[32];
    int idx_n = snprintf(idx_str, sizeof(idx_str), "%zu", dest_idx);
    if (idx_n < 0 || (size_t)idx_n >= sizeof(idx_str)) {
        facet_err_set(err, FACET_ERR_INTERNAL, "failed to format destination index");
        goto cleanup;
    }

    if (!facet_buf_append(&key_buf, idx_str, (size_t)idx_n) ||
        !facet_buf_append_byte(&key_buf, 0x1Fu) ||
        !facet_buf_append(&key_buf, base, base_len) ||
        !facet_buf_append_nul(&key_buf)) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory building flatten key");
        goto cleanup;
    }

    facet_flatten_entry_t *existing = shgetp_null(tracker->map, (char *)key_buf.data);
    if (existing != NULL) {
        if (strcmp(existing->value, (const char *)norm_rel.data) == 0) {
            ok = true; /* Same canonical revved path (deduplicated manifest entry) */
            goto cleanup;
        }
        facet_err_set(err, FACET_ERR_COLLISION,
                   "flatten collision: distinct revved paths map to the same basename");
        goto cleanup;
    }

    char *key_copy = facet_arena_strndup(&tracker->arena, facet_buf_as_slice(&key_buf));
    char *canon_copy = facet_arena_strndup(&tracker->arena, facet_buf_as_slice(&norm_rel));
    if (key_copy == NULL || canon_copy == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording flattened path");
        goto cleanup;
    }

    shput(tracker->map, key_copy, canon_copy);
    ok = true;

cleanup:
    facet_buf_free(&norm_rel);
    facet_buf_free(&key_buf);
    return ok;
}
