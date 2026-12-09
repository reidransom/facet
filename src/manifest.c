#include "manifest.h"

#include "stb_ds.h"
#include "yyjson.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include "windows_path.h"
#endif

/* Generous sanity cap for manifest file/stdin reads (256 MiB). */
#define FACET_MANIFEST_MAX_BYTES ((size_t)256u * 1024u * 1024u)
#define FACET_MANIFEST_IO_CHUNK  ((size_t)16384u)

typedef struct {
    char *key;
    uint8_t value;
} facet_manifest_keyset_t;

static inline bool facet_is_ascii_ctrl(uint8_t c) {
    return c < 0x20u || c == 0x7Fu;
}

static inline bool facet_is_ascii_digit(uint8_t c) {
    return c >= (uint8_t)'0' && c <= (uint8_t)'9';
}

static bool facet_has_dotdot_segment(const uint8_t *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        size_t seg_start = i;
        while (i < len && s[i] != (uint8_t)'/') {
            i++;
        }
        size_t seg_len = i - seg_start;
        if (seg_len == 2 && s[seg_start] == (uint8_t)'.' && s[seg_start + 1] == (uint8_t)'.') {
            return true;
        }
        if (i < len) {
            i++; /* skip '/' */
        }
    }
    return false;
}

static bool facet_contains_scheme_sep(const uint8_t *s, size_t len) {
    if (len < 3) {
        return false;
    }
    for (size_t i = 0; i + 2 < len; i++) {
        if (s[i] == (uint8_t)':' && s[i + 1] == (uint8_t)'/' && s[i + 2] == (uint8_t)'/') {
            return true;
        }
    }
    return false;
}

static bool facet_validate_external_source_key(facet_slice_t key, facet_err_t *err) {
    /* Caller verified prefix "https://" (8 bytes). */
    const size_t auth_start = 8;
    size_t auth_end = auth_start;
    while (auth_end < key.len &&
           key.ptr[auth_end] != (uint8_t)'/' &&
           key.ptr[auth_end] != (uint8_t)'?' &&
           key.ptr[auth_end] != (uint8_t)'#') {
        auth_end++;
    }

    size_t auth_len = auth_end - auth_start;
    if (auth_len == 0) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid external manifest source key: missing host");
        return false;
    }

    const uint8_t *auth = key.ptr + auth_start;
    for (size_t i = 0; i < auth_len; i++) {
        uint8_t c = auth[i];
        if (c <= 0x20u || c == 0x7Fu) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: authority contains whitespace or control byte");
            return false;
        }
        if (c == (uint8_t)'\\') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: authority contains backslash");
            return false;
        }
        if (c == (uint8_t)'@') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: userinfo '@' is not permitted");
            return false;
        }
    }

    /* Validate non-empty host (and optional :port) inside authority. */
    if (auth[0] == (uint8_t)'[') {
        size_t close = 1;
        while (close < auth_len && auth[close] != (uint8_t)']') {
            close++;
        }
        if (close >= auth_len || close <= 1) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: malformed bracketed host");
            return false;
        }
        if (close + 1 < auth_len) {
            if (auth[close + 1] != (uint8_t)':' || close + 2 >= auth_len) {
                facet_err_set(err, FACET_ERR_MANIFEST,
                           "invalid external manifest source key: malformed port");
                return false;
            }
            for (size_t i = close + 2; i < auth_len; i++) {
                if (!facet_is_ascii_digit(auth[i])) {
                    facet_err_set(err, FACET_ERR_MANIFEST,
                               "invalid external manifest source key: non-numeric port");
                    return false;
                }
            }
        }
    } else {
        size_t colon = auth_len;
        for (size_t i = 0; i < auth_len; i++) {
            if (auth[i] == (uint8_t)':') {
                colon = i;
                break;
            }
        }
        if (colon == 0) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: empty host before port");
            return false;
        }
        if (colon < auth_len) {
            if (colon + 1 >= auth_len) {
                facet_err_set(err, FACET_ERR_MANIFEST,
                           "invalid external manifest source key: empty port");
                return false;
            }
            for (size_t i = colon + 1; i < auth_len; i++) {
                if (!facet_is_ascii_digit(auth[i])) {
                    facet_err_set(err, FACET_ERR_MANIFEST,
                               "invalid external manifest source key: non-numeric port");
                    return false;
                }
            }
        }
    }

    /* Check remainder of external URL for ASCII control characters. */
    for (size_t i = auth_end; i < key.len; i++) {
        if (facet_is_ascii_ctrl(key.ptr[i])) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid external manifest source key: contains ASCII control byte");
            return false;
        }
    }

    return true;
}

static bool facet_validate_local_source_key(facet_slice_t key, facet_err_t *err) {
    /* Caller verified key.len >= 1 && key.ptr[0] == '/'. */
    if (key.len < 2) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid local manifest source key: bare '/' is not allowed");
        return false;
    }
    if (key.ptr[1] == (uint8_t)'/') {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid local manifest source key: leading '//' is not allowed");
        return false;
    }

    for (size_t i = 0; i < key.len; i++) {
        uint8_t c = key.ptr[i];
        if (facet_is_ascii_ctrl(c)) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid local manifest source key: contains ASCII control byte");
            return false;
        }
        if (c == (uint8_t)'\\') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid local manifest source key: backslash is not allowed");
            return false;
        }
        if (c == (uint8_t)'?') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid local manifest source key: query '?' is not allowed");
            return false;
        }
        if (c == (uint8_t)'#') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid local manifest source key: fragment '#' is not allowed");
            return false;
        }
    }

    if (facet_has_dotdot_segment(key.ptr, key.len)) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid local manifest source key: '..' path segment is not allowed");
        return false;
    }

    return true;
}

static bool facet_validate_source_key(facet_slice_t key, bool *is_external, facet_err_t *err) {
    if (key.ptr == NULL || key.len == 0) {
        facet_err_set(err, FACET_ERR_MANIFEST, "manifest source key must not be empty");
        return false;
    }

    if (key.ptr[0] == (uint8_t)'/') {
        *is_external = false;
        return facet_validate_local_source_key(key, err);
    }

    static const uint8_t https_prefix[] = "https://";
    if (facet_slice_starts_with(key, facet_slice_from_bytes(https_prefix, sizeof(https_prefix) - 1))) {
        *is_external = true;
        return facet_validate_external_source_key(key, err);
    }

    facet_err_set(err, FACET_ERR_MANIFEST,
               "invalid manifest source key: must start with '/' or 'https://'");
    return false;
}

static bool facet_validate_revved_path(facet_slice_t val, facet_err_t *err) {
    if (val.ptr == NULL || val.len == 0) {
        facet_err_set(err, FACET_ERR_MANIFEST, "manifest revved value must not be empty");
        return false;
    }

    if (val.len == 1 && (val.ptr[0] == (uint8_t)'/' || val.ptr[0] == (uint8_t)'.')) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest revved value: bare '/' or '.' is not allowed");
        return false;
    }
    if (val.len == 2 && val.ptr[0] == (uint8_t)'.' && val.ptr[1] == (uint8_t)'/') {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest revved value: bare './' is not allowed");
        return false;
    }
    if (val.len >= 2 && val.ptr[0] == (uint8_t)'/' && val.ptr[1] == (uint8_t)'/') {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest revved value: scheme-relative '//' is not allowed");
        return false;
    }

    if (facet_contains_scheme_sep(val.ptr, val.len)) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest revved value: scheme/origin '://' is not allowed");
        return false;
    }

    for (size_t i = 0; i < val.len; i++) {
        uint8_t c = val.ptr[i];
        if (facet_is_ascii_ctrl(c)) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid manifest revved value: contains ASCII control byte");
            return false;
        }
        if (c == (uint8_t)'\\') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid manifest revved value: backslash is not allowed");
            return false;
        }
        if (c == (uint8_t)'?') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid manifest revved value: query '?' is not allowed");
            return false;
        }
        if (c == (uint8_t)'#') {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "invalid manifest revved value: fragment '#' is not allowed");
            return false;
        }
    }

    if (facet_has_dotdot_segment(val.ptr, val.len)) {
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest revved value: '..' path segment is not allowed");
        return false;
    }

    return true;
}

facet_status_t facet_manifest_parse(facet_slice_t json_bytes,
                              facet_arena_t *arena,
                              facet_manifest_t *out,
                              facet_err_t *err) {
    facet_err_clear(err);

    if (arena == NULL || out == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "manifest parse arguments must not be NULL");
        return FACET_ERR_INTERNAL;
    }

    out->entries = NULL;
    out->count = 0;

    if (json_bytes.ptr == NULL || json_bytes.len == 0) {
        facet_err_set(err, FACET_ERR_MANIFEST, "manifest JSON input is empty");
        return FACET_ERR_MANIFEST;
    }

    yyjson_read_err jerr;
    memset(&jerr, 0, sizeof(jerr));
    /*
     * YYJSON_READ_NOFLAG enforces strict RFC 8259 JSON, rejects trailing
     * tokens, validates UTF-8 strictly, and never mutates the caller buffer.
     */
    yyjson_doc *doc = yyjson_read_opts((char *)(uintptr_t)json_bytes.ptr,
                                       json_bytes.len,
                                       YYJSON_READ_NOFLAG,
                                       NULL,
                                       &jerr);
    if (doc == NULL) {
        if (jerr.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory parsing manifest JSON");
            return FACET_ERR_NOMEM;
        }
        facet_err_set(err, FACET_ERR_MANIFEST,
                   "invalid manifest JSON at byte %zu: %s",
                   jerr.pos,
                   (jerr.msg != NULL) ? jerr.msg : "parse error");
        return FACET_ERR_MANIFEST;
    }

    facet_status_t status = FACET_OK;
    facet_manifest_keyset_t *seen = NULL;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (root == NULL || !yyjson_is_obj(root)) {
        facet_err_set(err, FACET_ERR_MANIFEST, "manifest root must be a JSON object");
        status = FACET_ERR_MANIFEST;
        goto cleanup;
    }

    size_t count = yyjson_obj_size(root);
    if (count == 0) {
        out->entries = NULL;
        out->count = 0;
        status = FACET_OK;
        goto cleanup;
    }

    facet_manifest_entry_t *entries = facet_arena_calloc(arena, count, sizeof(facet_manifest_entry_t));
    if (entries == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory allocating manifest entries");
        status = FACET_ERR_NOMEM;
        goto cleanup;
    }

    yyjson_obj_iter iter;
    yyjson_obj_iter_init(root, &iter);
    yyjson_val *key = NULL;
    size_t idx = 0;

    while ((key = yyjson_obj_iter_next(&iter)) != NULL) {
        yyjson_val *val = yyjson_obj_iter_get_val(key);
        if (!yyjson_is_str(key)) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: key must be a JSON string", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }
        if (val == NULL || !yyjson_is_str(val)) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: value must be a JSON string", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }

        const char *key_ptr = yyjson_get_str(key);
        size_t key_len = yyjson_get_len(key);
        const char *val_ptr = yyjson_get_str(val);
        size_t val_len = yyjson_get_len(val);

        if (key_ptr == NULL || val_ptr == NULL) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: missing string buffer", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }

        if (memchr(key_ptr, '\0', key_len) != NULL) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: source key contains embedded NUL byte", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }
        if (memchr(val_ptr, '\0', val_len) != NULL) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: revved value contains embedded NUL byte", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }

        /* Duplicate key check (safe with C strings after embedded-NUL check). */
        if (shgetp_null(seen, (char *)(uintptr_t)key_ptr) != NULL) {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "manifest entry %zu: duplicate source key", idx);
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }

        facet_slice_t key_slice = facet_slice_from_bytes(key_ptr, key_len);
        facet_slice_t val_slice = facet_slice_from_bytes(val_ptr, val_len);

        bool is_external = false;
        if (!facet_validate_source_key(key_slice, &is_external, err)) {
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }
        if (!facet_validate_revved_path(val_slice, err)) {
            status = FACET_ERR_MANIFEST;
            goto cleanup;
        }

        char *arena_key = facet_arena_strndup(arena, key_slice);
        char *arena_val = facet_arena_strndup(arena, val_slice);
        if (arena_key == NULL || arena_val == NULL) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory copying manifest entry");
            status = FACET_ERR_NOMEM;
            goto cleanup;
        }

        shput(seen, arena_key, (uint8_t)1u);

        entries[idx].source_key = facet_slice_from_bytes(arena_key, key_len);
        entries[idx].revved_path = facet_slice_from_bytes(arena_val, val_len);
        entries[idx].target_url = facet_slice_from_bytes(NULL, 0);
        entries[idx].is_external = is_external;
        idx++;
    }

    out->entries = entries;
    out->count = idx;
    status = FACET_OK;

cleanup:
    shfree(seen);
    yyjson_doc_free(doc);
    return status;
}

facet_status_t facet_manifest_load_file(const char *path,
                                  facet_arena_t *arena,
                                  facet_manifest_t *out,
                                  facet_err_t *err) {
    facet_err_clear(err);

    if (arena == NULL || out == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "manifest load arguments must not be NULL");
        return FACET_ERR_INTERNAL;
    }

    out->entries = NULL;
    out->count = 0;

    if (path == NULL || path[0] == '\0') {
        facet_err_set(err, FACET_ERR_IO, "manifest path must not be empty");
        return FACET_ERR_IO;
    }

    bool use_stdin = (strcmp(path, "-") == 0);
    FILE *fp = NULL;

    if (use_stdin) {
        fp = stdin;
    } else {
#ifdef _WIN32
        fp = win_fopen_read(path);
#else
        fp = fopen(path, "rb");
#endif
        if (fp == NULL) {
            facet_err_set(err, FACET_ERR_IO,
                       "failed to open manifest '%s': %s", path, strerror(errno));
            return FACET_ERR_IO;
        }

        struct stat st;
        if (fstat(fileno(fp), &st) == 0 && S_ISDIR(st.st_mode)) {
            fclose(fp);
            facet_err_set(err, FACET_ERR_IO,
                       "manifest path '%s' is a directory", path);
            return FACET_ERR_IO;
        }
    }

    facet_buf_t buf;
    facet_buf_init(&buf);
    facet_status_t status = FACET_OK;

    uint8_t chunk[FACET_MANIFEST_IO_CHUNK];
    for (;;) {
        size_t nread = fread(chunk, 1, sizeof(chunk), fp);
        if (nread > 0) {
            size_t next_len = 0;
            if (!facet_add_size(buf.len, nread, &next_len) || next_len > FACET_MANIFEST_MAX_BYTES) {
                facet_err_set(err, FACET_ERR_OVERFLOW,
                           "manifest input exceeds maximum allowed size (%zu bytes)",
                           FACET_MANIFEST_MAX_BYTES);
                status = FACET_ERR_OVERFLOW;
                goto cleanup;
            }
            if (!facet_buf_append(&buf, chunk, nread)) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory reading manifest");
                status = FACET_ERR_NOMEM;
                goto cleanup;
            }
        }
        if (nread < sizeof(chunk)) {
            if (ferror(fp)) {
                facet_err_set(err, FACET_ERR_IO,
                           "failed reading manifest '%s': %s",
                           use_stdin ? "-" : path,
                           strerror(errno));
                status = FACET_ERR_IO;
                goto cleanup;
            }
            break; /* EOF */
        }
    }

    status = facet_manifest_parse(facet_buf_as_slice(&buf), arena, out, err);

cleanup:
    if (!use_stdin && fp != NULL) {
        fclose(fp);
    }
    facet_buf_free(&buf);
    return status;
}

static int facet_manifest_entry_ptr_cmp(const void *a, const void *b) {
    const facet_manifest_entry_t *const *ea = (const facet_manifest_entry_t *const *)a;
    const facet_manifest_entry_t *const *eb = (const facet_manifest_entry_t *const *)b;
    return facet_slice_cmp((*ea)->source_key, (*eb)->source_key);
}

facet_status_t facet_manifest_emit(const facet_manifest_entry_t *entries,
                             size_t count,
                             facet_buf_t *out,
                             facet_err_t *err) {
    facet_err_clear(err);

    if (out == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "manifest emit output buffer must not be NULL");
        return FACET_ERR_INTERNAL;
    }

    facet_buf_reset(out);

    if (count > 0 && entries == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "manifest entries must not be NULL when count > 0");
        return FACET_ERR_INTERNAL;
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (doc == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory creating JSON document");
        return FACET_ERR_NOMEM;
    }

    facet_status_t status = FACET_OK;
    const facet_manifest_entry_t **sorted = NULL;
    char *json_str = NULL;

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    if (root == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory creating JSON root object");
        status = FACET_ERR_NOMEM;
        goto cleanup;
    }
    yyjson_mut_doc_set_root(doc, root);

    if (count > 0) {
        size_t ptr_bytes = 0;
        if (!facet_mul_size(count, sizeof(*sorted), &ptr_bytes)) {
            facet_err_set(err, FACET_ERR_OVERFLOW, "manifest entry count overflow");
            status = FACET_ERR_OVERFLOW;
            goto cleanup;
        }
        sorted = (const facet_manifest_entry_t **)malloc(ptr_bytes);
        if (sorted == NULL) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory sorting manifest entries");
            status = FACET_ERR_NOMEM;
            goto cleanup;
        }

        for (size_t i = 0; i < count; i++) {
            sorted[i] = &entries[i];
        }
        qsort(sorted, count, sizeof(*sorted), facet_manifest_entry_ptr_cmp);

        for (size_t i = 0; i < count; i++) {
            const facet_manifest_entry_t *e = sorted[i];
            facet_slice_t val = (e->target_url.len > 0) ? e->target_url : e->revved_path;

            const char *kptr = (e->source_key.ptr != NULL) ? (const char *)e->source_key.ptr : "";
            const char *vptr = (val.ptr != NULL) ? (const char *)val.ptr : "";

            yyjson_mut_val *kval = yyjson_mut_strn(doc, kptr, e->source_key.len);
            yyjson_mut_val *vval = yyjson_mut_strn(doc, vptr, val.len);
            if (kval == NULL || vval == NULL || !yyjson_mut_obj_add(root, kval, vval)) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory building output manifest JSON");
                status = FACET_ERR_NOMEM;
                goto cleanup;
            }
        }
    }

    size_t json_len = 0;
    yyjson_write_err werr;
    memset(&werr, 0, sizeof(werr));
    json_str = yyjson_mut_write_opts(doc, YYJSON_WRITE_PRETTY, NULL, &json_len, &werr);
    if (json_str == NULL) {
        if (werr.code == YYJSON_WRITE_ERROR_MEMORY_ALLOCATION) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory serializing output manifest");
            status = FACET_ERR_NOMEM;
        } else {
            facet_err_set(err, FACET_ERR_MANIFEST,
                       "failed to serialize output manifest: %s",
                       (werr.msg != NULL) ? werr.msg : "write error");
            status = FACET_ERR_MANIFEST;
        }
        goto cleanup;
    }

    if (!facet_buf_append(out, json_str, json_len) ||
        !facet_buf_append_byte(out, (uint8_t)'\n') ||
        !facet_buf_append_nul(out)) {
        facet_buf_reset(out);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory writing output manifest buffer");
        status = FACET_ERR_NOMEM;
        goto cleanup;
    }

    status = FACET_OK;

cleanup:
    free(json_str);
    free(sorted);
    yyjson_mut_doc_free(doc);
    return status;
}
