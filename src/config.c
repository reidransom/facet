#include "config.h"

#include "cwalk.h"
#include "glob.h"
#include "stb_ds.h"
#include "tomlc17.h"
#include "yaml.h"
#include "yyjson.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Generous sanity cap for config file reads (16 MiB). */
#define PM_CONFIG_MAX_BYTES ((size_t)16u * 1024u * 1024u)
#define PM_CONFIG_IO_CHUNK  ((size_t)16384u)

static const char *const PM_DEFAULT_REWRITE_EXTS[] = {
    ".css",
    ".html",
    ".js",
    ".json",
    ".mjs",
    ".svg",
    ".toml",
    ".webmanifest",
    ".xml"
};

#define PM_DEFAULT_REWRITE_EXT_COUNT \
    (sizeof(PM_DEFAULT_REWRITE_EXTS) / sizeof(PM_DEFAULT_REWRITE_EXTS[0]))

/* -------------------------------------------------------------------------
 * Internal intermediate representation shared by TOML, YAML, and JSON
 * ------------------------------------------------------------------------- */

typedef struct {
    size_t line; /* 1-based, 0 if unknown */
    size_t col;  /* 1-based, 0 if unknown */
} pm_loc_t;

typedef struct {
    char *key;
    uint8_t value;
} pm_strset_t;

typedef struct {
    char *key;
    size_t value;
} pm_stridx_t;

typedef struct {
    pm_slice_t name;
    pm_loc_t name_loc;

    bool has_base_url;
    pm_slice_t base_url;
    pm_loc_t base_url_loc;

    bool has_path_layout;
    pm_path_layout_t path_layout;
    pm_loc_t path_layout_loc;

    bool has_strip_prefix;
    pm_slice_t strip_prefix;
    pm_loc_t strip_prefix_loc;

    bool has_encode_paths;
    bool encode_paths;
    pm_loc_t encode_paths_loc;
} pm_raw_dest_t;

typedef struct {
    pm_loc_t loc;

    bool has_match;
    pm_slice_t *patterns;   /* stb_ds dynamic array */
    pm_loc_t *pattern_locs; /* stb_ds dynamic array */

    bool has_destination;
    pm_slice_t destination;
    pm_loc_t destination_loc;
} pm_raw_route_t;

typedef struct {
    bool has_src_dir;
    pm_slice_t src_dir;
    pm_loc_t src_dir_loc;

    bool has_rev_dir;
    pm_slice_t rev_dir;
    pm_loc_t rev_dir_loc;

    bool has_rewrite_extensions;
    pm_slice_t *rewrite_extensions; /* stb_ds dynamic array */
    pm_loc_t *rewrite_ext_locs;     /* stb_ds dynamic array */
    pm_loc_t rewrite_extensions_loc;

    bool has_default_destination;
    pm_slice_t default_destination;
    pm_loc_t default_destination_loc;

    bool has_allow_http;
    bool allow_http;
    pm_loc_t allow_http_loc;

    bool has_destinations;
    pm_raw_dest_t *destinations; /* stb_ds dynamic array */

    bool has_routes;
    pm_raw_route_t *routes; /* stb_ds dynamic array */
} pm_raw_section_t;

typedef struct {
    pm_slice_t name;
    pm_loc_t name_loc;
    pm_raw_section_t section;
} pm_raw_target_t;

typedef struct {
    pm_raw_section_t top;
    bool has_targets;
    pm_raw_target_t *targets; /* stb_ds dynamic array */
} pm_raw_config_t;

static void pm_raw_section_free(pm_raw_section_t *sec) {
    if (sec == NULL) {
        return;
    }
    arrfree(sec->rewrite_extensions);
    arrfree(sec->rewrite_ext_locs);
    arrfree(sec->destinations);
    for (size_t i = 0; i < arrlenu(sec->routes); i++) {
        arrfree(sec->routes[i].patterns);
        arrfree(sec->routes[i].pattern_locs);
    }
    arrfree(sec->routes);
    memset(sec, 0, sizeof(*sec));
}

static void pm_raw_config_free(pm_raw_config_t *raw) {
    if (raw == NULL) {
        return;
    }
    pm_raw_section_free(&raw->top);
    for (size_t i = 0; i < arrlenu(raw->targets); i++) {
        pm_raw_section_free(&raw->targets[i].section);
    }
    arrfree(raw->targets);
    memset(raw, 0, sizeof(*raw));
}

/* -------------------------------------------------------------------------
 * Redacted error reporting & UTF-8 / string utilities
 * ------------------------------------------------------------------------- */

static inline pm_loc_t pm_loc_none(void) {
    pm_loc_t loc = {0, 0};
    return loc;
}

static void pm_cfg_err(pm_err_t *err,
                       int code,
                       const char *display_path,
                       pm_loc_t loc,
                       const char *key_path,
                       const char *reason) {
    const char *path = (display_path != NULL && display_path[0] != '\0')
                           ? display_path
                           : "<config>";
    const char *why = (reason != NULL) ? reason : "invalid configuration";

    if (loc.line > 0 && loc.col > 0) {
        if (key_path != NULL && key_path[0] != '\0') {
            pm_err_set(err, code, "%s:%zu:%zu: key '%s': %s",
                       path, loc.line, loc.col, key_path, why);
        } else {
            pm_err_set(err, code, "%s:%zu:%zu: %s",
                       path, loc.line, loc.col, why);
        }
    } else if (loc.line > 0) {
        if (key_path != NULL && key_path[0] != '\0') {
            pm_err_set(err, code, "%s:%zu: key '%s': %s",
                       path, loc.line, key_path, why);
        } else {
            pm_err_set(err, code, "%s:%zu: %s",
                       path, loc.line, why);
        }
    } else {
        if (key_path != NULL && key_path[0] != '\0') {
            pm_err_set(err, code, "%s: key '%s': %s",
                       path, key_path, why);
        } else {
            pm_err_set(err, code, "%s: %s",
                       path, why);
        }
    }
}

static void pm_fmt_key_path(char *dst, size_t dst_cap, const char *prefix, const char *leaf) {
    if (prefix != NULL && prefix[0] != '\0') {
        if (leaf != NULL && leaf[0] != '\0') {
            (void)snprintf(dst, dst_cap, "%s.%s", prefix, leaf);
        } else {
            (void)snprintf(dst, dst_cap, "%s", prefix);
        }
    } else if (leaf != NULL && leaf[0] != '\0') {
        (void)snprintf(dst, dst_cap, "%s", leaf);
    } else if (dst_cap > 0) {
        dst[0] = '\0';
    }
}

static void pm_fmt_route_path(char *dst,
                              size_t dst_cap,
                              const char *prefix,
                              size_t route_idx,
                              const char *leaf) {
    if (prefix != NULL && prefix[0] != '\0') {
        if (leaf != NULL && leaf[0] != '\0') {
            (void)snprintf(dst, dst_cap, "%s.routes[%zu].%s", prefix, route_idx, leaf);
        } else {
            (void)snprintf(dst, dst_cap, "%s.routes[%zu]", prefix, route_idx);
        }
    } else {
        if (leaf != NULL && leaf[0] != '\0') {
            (void)snprintf(dst, dst_cap, "routes[%zu].%s", route_idx, leaf);
        } else {
            (void)snprintf(dst, dst_cap, "routes[%zu]", route_idx);
        }
    }
}

static void pm_fmt_index_path(char *dst, size_t dst_cap, const char *base, size_t idx) {
    (void)snprintf(dst, dst_cap, "%s[%zu]", base, idx);
}

static bool pm_is_valid_utf8(const uint8_t *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = s[i];
        if (c <= 0x7Fu) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || (s[i + 1] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2;
        } else if (c == 0xE0u) {
            if (i + 2 >= len ||
                s[i + 1] < 0xA0u || s[i + 1] > 0xBFu ||
                (s[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
        } else if ((c >= 0xE1u && c <= 0xECu) || (c >= 0xEEu && c <= 0xEFu)) {
            if (i + 2 >= len ||
                (s[i + 1] & 0xC0u) != 0x80u ||
                (s[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
        } else if (c == 0xEDu) {
            if (i + 2 >= len ||
                s[i + 1] < 0x80u || s[i + 1] > 0x9Fu ||
                (s[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
        } else if (c == 0xF0u) {
            if (i + 3 >= len ||
                s[i + 1] < 0x90u || s[i + 1] > 0xBFu ||
                (s[i + 2] & 0xC0u) != 0x80u ||
                (s[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
        } else if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len ||
                (s[i + 1] & 0xC0u) != 0x80u ||
                (s[i + 2] & 0xC0u) != 0x80u ||
                (s[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
        } else if (c == 0xF4u) {
            if (i + 3 >= len ||
                s[i + 1] < 0x80u || s[i + 1] > 0x8Fu ||
                (s[i + 2] & 0xC0u) != 0x80u ||
                (s[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

static inline bool pm_is_ascii_ctrl(uint8_t c) {
    return c < 0x20u || c == 0x7Fu;
}

static inline uint8_t pm_ascii_lower(uint8_t c) {
    if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
        return (uint8_t)(c - (uint8_t)'A' + (uint8_t)'a');
    }
    return c;
}

static bool pm_is_valid_ident_name(pm_slice_t s) {
    if (s.ptr == NULL || s.len == 0) {
        return false;
    }
    for (size_t i = 0; i < s.len; i++) {
        if (pm_is_ascii_ctrl(s.ptr[i])) {
            return false;
        }
    }
    return true;
}

static bool pm_arena_copy_slice(pm_arena_t *arena, pm_slice_t src, pm_slice_t *out) {
    char *copy = pm_arena_strndup(arena, src);
    if (copy == NULL) {
        return false;
    }
    *out = pm_slice_from_bytes(copy, src.len);
    return true;
}

static pm_loc_t pm_offset_to_loc(pm_slice_t bytes, size_t offset) {
    pm_loc_t loc = {1, 1};
    if (bytes.ptr == NULL) {
        return loc;
    }
    size_t limit = (offset < bytes.len) ? offset : bytes.len;
    for (size_t i = 0; i < limit; i++) {
        if (bytes.ptr[i] == (uint8_t)'\n') {
            loc.line++;
            loc.col = 1;
        } else {
            loc.col++;
        }
    }
    return loc;
}

/* -------------------------------------------------------------------------
 * TOML Front-End (tomlc17)
 * ------------------------------------------------------------------------- */

static pm_loc_t pm_toml_loc(toml_datum_t d) {
    pm_loc_t loc;
    loc.line = (d.lineno > 0) ? (size_t)d.lineno : 0;
    loc.col = (d.colno > 0) ? (size_t)d.colno : 0;
    return loc;
}

static pm_status_t pm_toml_get_string(toml_datum_t d,
                                      const char *display_path,
                                      const char *key_path,
                                      pm_arena_t *raw_arena,
                                      pm_slice_t *out,
                                      pm_err_t *err) {
    pm_loc_t loc = pm_toml_loc(d);
    if (d.type != TOML_STRING || d.u.str.ptr == NULL || d.u.str.len < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected string");
        return PM_ERR_CONFIG;
    }
    size_t slen = (size_t)d.u.str.len;
    if (memchr(d.u.str.ptr, '\0', slen) != NULL) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "string must not contain NUL byte");
        return PM_ERR_CONFIG;
    }
    if (!pm_arena_copy_slice(raw_arena, pm_slice_from_bytes(d.u.str.ptr, slen), out)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
        return PM_ERR_NOMEM;
    }
    return PM_OK;
}

static pm_status_t pm_toml_parse_string_array(toml_datum_t arr,
                                              const char *display_path,
                                              const char *key_path,
                                              pm_arena_t *raw_arena,
                                              pm_slice_t **out_items,
                                              pm_loc_t **out_locs,
                                              pm_err_t *err) {
    pm_loc_t loc = pm_toml_loc(arr);
    if (arr.type != TOML_ARRAY || arr.u.arr.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "expected array of strings");
        return PM_ERR_CONFIG;
    }

    size_t n = (size_t)arr.u.arr.size;
    for (size_t i = 0; i < n; i++) {
        toml_datum_t elem = arr.u.arr.elem[i];
        char elem_path[192];
        pm_fmt_index_path(elem_path, sizeof(elem_path), key_path, i);

        pm_slice_t s;
        pm_status_t st = pm_toml_get_string(elem, display_path, elem_path, raw_arena, &s, err);
        if (st != PM_OK) {
            return st;
        }
        arrput(*out_items, s);
        arrput(*out_locs, pm_toml_loc(elem));
    }
    return PM_OK;
}

static pm_status_t pm_toml_parse_dest(toml_datum_t tab,
                                      const char *display_path,
                                      const char *dest_path,
                                      pm_arena_t *raw_arena,
                                      pm_raw_dest_t *dest,
                                      pm_err_t *err) {
    pm_loc_t tloc = pm_toml_loc(tab);
    if (tab.type != TOML_TABLE || tab.u.tab.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, tloc, dest_path, "expected table");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;
    size_t n = (size_t)tab.u.tab.size;

    for (size_t i = 0; i < n; i++) {
        const char *k = tab.u.tab.key[i];
        int klen_i = tab.u.tab.len[i];
        toml_datum_t v = tab.u.tab.value[i];
        pm_loc_t vloc = pm_toml_loc(v);

        if (k == NULL || klen_i <= 0 || memchr(k, '\0', (size_t)klen_i) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, dest_path, "invalid key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t ks = pm_slice_from_bytes(k, (size_t)klen_i);
        char *ks_copy = pm_arena_strndup(raw_arena, ks);
        if (ks_copy == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
        if (shgetp_null(seen, ks_copy) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, dest_path, "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, ks_copy, (uint8_t)1u);

        char field_path[192];
        if (pm_slice_eq(ks, pm_slice_from_cstr("base_url"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "base_url");
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &dest->base_url, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            dest->has_base_url = true;
            dest->base_url_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("path_layout"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "path_layout");
            pm_slice_t layout_str;
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &layout_str, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            if (!pm_path_layout_parse(layout_str, &dest->path_layout)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, field_path,
                           "invalid path_layout (expected 'preserve', 'flatten', or 'strip_prefix')");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            dest->has_path_layout = true;
            dest->path_layout_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("strip_prefix"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "strip_prefix");
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &dest->strip_prefix, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            dest->has_strip_prefix = true;
            dest->strip_prefix_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("encode_paths"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "encode_paths");
            if (v.type != TOML_BOOLEAN) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, field_path,
                           "expected boolean");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            dest->has_encode_paths = true;
            dest->encode_paths = v.u.boolean;
            dest->encode_paths_loc = vloc;
        } else {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, dest_path, "unknown key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_toml_parse_destinations(toml_datum_t tab,
                                              const char *display_path,
                                              const char *prefix,
                                              pm_arena_t *raw_arena,
                                              pm_raw_dest_t **out_dests,
                                              pm_err_t *err) {
    char map_path[160];
    pm_fmt_key_path(map_path, sizeof(map_path), prefix, "destinations");

    pm_loc_t tloc = pm_toml_loc(tab);
    if (tab.type != TOML_TABLE || tab.u.tab.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, tloc, map_path, "expected table");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;
    size_t n = (size_t)tab.u.tab.size;

    for (size_t i = 0; i < n; i++) {
        const char *k = tab.u.tab.key[i];
        int klen_i = tab.u.tab.len[i];
        toml_datum_t v = tab.u.tab.value[i];
        pm_loc_t vloc = pm_toml_loc(v);

        if (k == NULL || klen_i <= 0 || memchr(k, '\0', (size_t)klen_i) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, map_path,
                       "invalid destination name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_raw = pm_slice_from_bytes(k, (size_t)klen_i);
        if (!pm_is_valid_ident_name(name_raw)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, map_path,
                       "invalid destination name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_copy;
        if (!pm_arena_copy_slice(raw_arena, name_raw, &name_copy)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name_copy.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, map_path, "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        char dest_path[192];
        pm_fmt_key_path(dest_path, sizeof(dest_path), map_path, name_cstr);

        pm_raw_dest_t dest;
        memset(&dest, 0, sizeof(dest));
        dest.name = name_copy;
        dest.name_loc = vloc;

        status = pm_toml_parse_dest(v, display_path, dest_path, raw_arena, &dest, err);
        if (status != PM_OK) {
            goto cleanup;
        }
        arrput(*out_dests, dest);
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_toml_parse_routes(toml_datum_t arr,
                                        const char *display_path,
                                        const char *prefix,
                                        pm_arena_t *raw_arena,
                                        pm_raw_route_t **out_routes,
                                        pm_err_t *err) {
    char routes_path[160];
    pm_fmt_key_path(routes_path, sizeof(routes_path), prefix, "routes");

    pm_loc_t aloc = pm_toml_loc(arr);
    if (arr.type != TOML_ARRAY || arr.u.arr.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, aloc, routes_path,
                   "expected array of route tables");
        return PM_ERR_CONFIG;
    }

    size_t n = (size_t)arr.u.arr.size;
    for (size_t i = 0; i < n; i++) {
        toml_datum_t elem = arr.u.arr.elem[i];
        pm_loc_t rloc = pm_toml_loc(elem);

        char route_path[192];
        pm_fmt_route_path(route_path, sizeof(route_path), prefix, i, NULL);

        if (elem.type != TOML_TABLE || elem.u.tab.size < 0) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, rloc, route_path, "expected table");
            return PM_ERR_CONFIG;
        }

        pm_raw_route_t route;
        memset(&route, 0, sizeof(route));
        route.loc = rloc;

        pm_strset_t *seen = NULL;
        pm_status_t status = PM_OK;
        size_t m = (size_t)elem.u.tab.size;

        for (size_t j = 0; j < m; j++) {
            const char *k = elem.u.tab.key[j];
            int klen_i = elem.u.tab.len[j];
            toml_datum_t v = elem.u.tab.value[j];
            pm_loc_t vloc = pm_toml_loc(v);

            if (k == NULL || klen_i <= 0 || memchr(k, '\0', (size_t)klen_i) != NULL) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, route_path, "invalid key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }

            pm_slice_t ks = pm_slice_from_bytes(k, (size_t)klen_i);
            char *ks_copy = pm_arena_strndup(raw_arena, ks);
            if (ks_copy == NULL) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
                status = PM_ERR_NOMEM;
                goto route_cleanup;
            }
            if (shgetp_null(seen, ks_copy) != NULL) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, route_path, "duplicate key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }
            shput(seen, ks_copy, (uint8_t)1u);

            char field_path[224];
            if (pm_slice_eq(ks, pm_slice_from_cstr("match"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, i, "match");
                status = pm_toml_parse_string_array(v, display_path, field_path, raw_arena,
                                                    &route.patterns, &route.pattern_locs, err);
                if (status != PM_OK) {
                    goto route_cleanup;
                }
                route.has_match = true;
            } else if (pm_slice_eq(ks, pm_slice_from_cstr("destination"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, i, "destination");
                status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                            &route.destination, err);
                if (status != PM_OK) {
                    goto route_cleanup;
                }
                route.has_destination = true;
                route.destination_loc = vloc;
            } else {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, route_path, "unknown key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }
        }

    route_cleanup:
        shfree(seen);
        if (status != PM_OK) {
            arrfree(route.patterns);
            arrfree(route.pattern_locs);
            return status;
        }
        arrput(*out_routes, route);
    }

    return PM_OK;
}

static pm_status_t pm_toml_parse_section(toml_datum_t tab,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err);

static pm_status_t pm_toml_parse_targets(toml_datum_t tab,
                                         const char *display_path,
                                         pm_arena_t *raw_arena,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    pm_loc_t tloc = pm_toml_loc(tab);
    if (tab.type != TOML_TABLE || tab.u.tab.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, tloc, "targets", "expected table");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;
    size_t n = (size_t)tab.u.tab.size;

    for (size_t i = 0; i < n; i++) {
        const char *k = tab.u.tab.key[i];
        int klen_i = tab.u.tab.len[i];
        toml_datum_t v = tab.u.tab.value[i];
        pm_loc_t vloc = pm_toml_loc(v);

        if (k == NULL || klen_i <= 0 || memchr(k, '\0', (size_t)klen_i) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, "targets", "invalid target name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_raw = pm_slice_from_bytes(k, (size_t)klen_i);
        if (!pm_is_valid_ident_name(name_raw)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, "targets", "invalid target name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_copy;
        if (!pm_arena_copy_slice(raw_arena, name_raw, &name_copy)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name_copy.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, "targets", "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        char target_path[128];
        pm_fmt_key_path(target_path, sizeof(target_path), "targets", name_cstr);

        pm_raw_target_t tgt;
        memset(&tgt, 0, sizeof(tgt));
        tgt.name = name_copy;
        tgt.name_loc = vloc;

        status = pm_toml_parse_section(v, false, display_path, target_path,
                                       raw_arena, &tgt.section, NULL, err);
        if (status != PM_OK) {
            pm_raw_section_free(&tgt.section);
            goto cleanup;
        }
        arrput(root_cfg->targets, tgt);
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_toml_parse_section(toml_datum_t tab,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    pm_loc_t tloc = pm_toml_loc(tab);
    if (tab.type != TOML_TABLE || tab.u.tab.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, tloc, prefix, "expected table");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;
    size_t n = (size_t)tab.u.tab.size;

    for (size_t i = 0; i < n; i++) {
        const char *k = tab.u.tab.key[i];
        int klen_i = tab.u.tab.len[i];
        toml_datum_t v = tab.u.tab.value[i];
        pm_loc_t vloc = pm_toml_loc(v);

        if (k == NULL || klen_i <= 0 || memchr(k, '\0', (size_t)klen_i) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, prefix, "invalid key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t ks = pm_slice_from_bytes(k, (size_t)klen_i);
        char *ks_copy = pm_arena_strndup(raw_arena, ks);
        if (ks_copy == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
        if (shgetp_null(seen, ks_copy) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, prefix, "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, ks_copy, (uint8_t)1u);

        char field_path[160];
        if (pm_slice_eq(ks, pm_slice_from_cstr("src_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "src_dir");
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &sec->src_dir, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_src_dir = true;
            sec->src_dir_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rev_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rev_dir");
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &sec->rev_dir, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_rev_dir = true;
            sec->rev_dir_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rewrite_extensions"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rewrite_extensions");
            status = pm_toml_parse_string_array(v, display_path, field_path, raw_arena,
                                                &sec->rewrite_extensions,
                                                &sec->rewrite_ext_locs, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_rewrite_extensions = true;
            sec->rewrite_extensions_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("default_destination"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "default_destination");
            status = pm_toml_get_string(v, display_path, field_path, raw_arena,
                                        &sec->default_destination, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_default_destination = true;
            sec->default_destination_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("allow_http"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "allow_http");
            if (v.type != TOML_BOOLEAN) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, field_path,
                           "expected boolean");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            sec->has_allow_http = true;
            sec->allow_http = v.u.boolean;
            sec->allow_http_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("destinations"))) {
            status = pm_toml_parse_destinations(v, display_path, prefix, raw_arena,
                                                &sec->destinations, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_destinations = true;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("routes"))) {
            status = pm_toml_parse_routes(v, display_path, prefix, raw_arena,
                                          &sec->routes, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_routes = true;
        } else if (allow_targets && root_cfg != NULL &&
                   pm_slice_eq(ks, pm_slice_from_cstr("targets"))) {
            status = pm_toml_parse_targets(v, display_path, raw_arena, root_cfg, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            root_cfg->has_targets = true;
        } else {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, prefix, "unknown key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_parse_toml(pm_slice_t bytes,
                                 const char *display_path,
                                 pm_arena_t *raw_arena,
                                 pm_raw_config_t *raw,
                                 pm_err_t *err) {
    if (bytes.len > (size_t)INT_MAX) {
        pm_cfg_err(err, PM_ERR_OVERFLOW, display_path, pm_loc_none(), NULL,
                   "config input exceeds parser limit");
        return PM_ERR_OVERFLOW;
    }
    if (bytes.len > 0 && memchr(bytes.ptr, '\0', bytes.len) != NULL) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "toml parse error");
        return PM_ERR_CONFIG;
    }

    const char *src = (bytes.ptr != NULL) ? (const char *)bytes.ptr : "";
    toml_result_t res = toml_parse(src, (int)bytes.len);
    if (!res.ok) {
        /*
         * Secret redaction: NEVER echo res.errmsg verbatim because tomlc17
         * may quote offending scalar values or source lines.
         */
        toml_free(res);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "toml parse error");
        return PM_ERR_CONFIG;
    }

    pm_status_t st = pm_toml_parse_section(res.toptab, true, display_path, NULL,
                                           raw_arena, &raw->top, raw, err);
    toml_free(res);
    return st;
}

static bool pm_path_is_project_toml(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    const char *base = strrchr(path, '/');
    base = (base != NULL) ? (base + 1) : path;
    return strcmp(base, "project.toml") == 0;
}

static bool pm_toml_find_key(toml_datum_t tab, const char *name, toml_datum_t *out) {
    if (tab.type != TOML_TABLE || tab.u.tab.size < 0) {
        return false;
    }
    pm_slice_t want = pm_slice_from_cstr(name);
    size_t n = (size_t)tab.u.tab.size;
    for (size_t i = 0; i < n; i++) {
        const char *k = tab.u.tab.key[i];
        int klen = tab.u.tab.len[i];
        if (k != NULL && klen > 0 &&
            pm_slice_eq(pm_slice_from_bytes(k, (size_t)klen), want)) {
            if (out != NULL) {
                *out = tab.u.tab.value[i];
            }
            return true;
        }
    }
    return false;
}

static pm_status_t pm_build_rev_strip_prefix(pm_slice_t rev_dir,
                                             pm_arena_t *raw_arena,
                                             pm_slice_t *out,
                                             pm_err_t *err) {
    size_t start = 0;
    size_t end = rev_dir.len;
    while (start < end && rev_dir.ptr[start] == (uint8_t)'/') {
        start++;
    }
    while (end > start && rev_dir.ptr[end - 1] == (uint8_t)'/') {
        end--;
    }
    size_t trimmed_len = end - start;
    if (trimmed_len == 0) {
        *out = pm_slice_from_bytes(NULL, 0);
        return PM_OK;
    }

    size_t total = 0;
    if (!pm_add_size(trimmed_len, (size_t)3, &total)) {
        pm_err_set(err, PM_ERR_OVERFLOW, "rev_dir path length overflow");
        return PM_ERR_OVERFLOW;
    }
    char *buf = pm_arena_alloc(raw_arena, total);
    if (buf == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory building strip_prefix");
        return PM_ERR_NOMEM;
    }
    buf[0] = '/';
    memcpy(buf + 1, rev_dir.ptr + start, trimmed_len);
    buf[1 + trimmed_len] = '/';
    buf[2 + trimmed_len] = '\0';
    *out = pm_slice_from_bytes(buf, trimmed_len + 2);
    return PM_OK;
}

static pm_status_t pm_parse_project_toml(pm_slice_t bytes,
                                         const char *display_path,
                                         const pm_cli_overrides_t *cli,
                                         pm_arena_t *raw_arena,
                                         pm_raw_config_t *raw,
                                         pm_err_t *err) {
    if (bytes.len > (size_t)INT_MAX) {
        pm_cfg_err(err, PM_ERR_OVERFLOW, display_path, pm_loc_none(), NULL,
                   "config input exceeds parser limit");
        return PM_ERR_OVERFLOW;
    }
    if (bytes.len > 0 && memchr(bytes.ptr, '\0', bytes.len) != NULL) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "toml parse error");
        return PM_ERR_CONFIG;
    }

    const char *src = (bytes.ptr != NULL) ? (const char *)bytes.ptr : "";
    toml_result_t res = toml_parse(src, (int)bytes.len);
    if (!res.ok) {
        /* Secret redaction: NEVER echo res.errmsg verbatim. */
        toml_free(res);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "toml parse error");
        return PM_ERR_CONFIG;
    }

    pm_status_t st = PM_OK;
    if (res.toptab.type != TOML_TABLE || res.toptab.u.tab.size < 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(res.toptab), NULL,
                   "expected table");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }

    /* 1. Optional [premap] table uses full strict premap config schema. */
    toml_datum_t premap_tab;
    if (pm_toml_find_key(res.toptab, "premap", &premap_tab)) {
        st = pm_toml_parse_section(premap_tab, true, display_path, "premap",
                                   raw_arena, &raw->top, raw, err);
        if (st != PM_OK) {
            goto cleanup;
        }
    }

    /* 2. Optional [cdnware] table provides default src_dir/rev_dir. */
    toml_datum_t cdnware_tab;
    if (pm_toml_find_key(res.toptab, "cdnware", &cdnware_tab)) {
        if (cdnware_tab.type != TOML_TABLE || cdnware_tab.u.tab.size < 0) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(cdnware_tab),
                       "cdnware", "expected table");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        toml_datum_t src_val;
        if (!raw->top.has_src_dir && pm_toml_find_key(cdnware_tab, "src", &src_val)) {
            st = pm_toml_get_string(src_val, display_path, "cdnware.src", raw_arena,
                                    &raw->top.src_dir, err);
            if (st != PM_OK) {
                goto cleanup;
            }
            raw->top.has_src_dir = true;
            raw->top.src_dir_loc = pm_toml_loc(src_val);
        }
        toml_datum_t dest_val;
        if (!raw->top.has_rev_dir && pm_toml_find_key(cdnware_tab, "dest", &dest_val)) {
            st = pm_toml_get_string(dest_val, display_path, "cdnware.dest", raw_arena,
                                    &raw->top.rev_dir, err);
            if (st != PM_OK) {
                goto cleanup;
            }
            raw->top.has_rev_dir = true;
            raw->top.rev_dir_loc = pm_toml_loc(dest_val);
        }
    }

    /* 3. Optional [takeoff.<target>] table provides cdn_base_url when not handled by [premap]. */
    toml_datum_t takeoff_tab;
    if (pm_toml_find_key(res.toptab, "takeoff", &takeoff_tab)) {
        if (takeoff_tab.type != TOML_TABLE || takeoff_tab.u.tab.size < 0) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(takeoff_tab),
                       "takeoff", "expected table");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }

        const char *cli_target = (cli != NULL && cli->target_name != NULL &&
                                  cli->target_name[0] != '\0')
                                     ? cli->target_name
                                     : NULL;
        bool premap_handles = false;
        if (cli_target != NULL) {
            pm_slice_t want_s = pm_slice_from_cstr(cli_target);
            for (size_t i = 0; i < arrlenu(raw->targets); i++) {
                if (pm_slice_eq(raw->targets[i].name, want_s)) {
                    premap_handles = true;
                    break;
                }
            }
        } else if (raw->top.has_destinations || raw->top.has_default_destination) {
            premap_handles = true;
        }

        if (!premap_handles) {
            const char *want_target = (cli_target != NULL) ? cli_target : "default";
            toml_datum_t tgt_tab;
            if (!pm_toml_find_key(takeoff_tab, want_target, &tgt_tab)) {
                if (cli != NULL && cli->cdn_url != NULL && cli_target == NULL) {
                    st = PM_OK;
                    goto cleanup;
                }
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(takeoff_tab),
                           "takeoff", "target not defined");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }
            if (tgt_tab.type != TOML_TABLE || tgt_tab.u.tab.size < 0) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(tgt_tab),
                           "takeoff", "expected table");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }

            if (cli != NULL && cli->cdn_url != NULL) {
                if (cli_target != NULL) {
                    pm_raw_target_t rt;
                    memset(&rt, 0, sizeof(rt));
                    if (!pm_arena_copy_slice(raw_arena, pm_slice_from_cstr(cli_target), &rt.name)) {
                        pm_err_set(err, PM_ERR_NOMEM, "out of memory copying target name");
                        st = PM_ERR_NOMEM;
                        goto cleanup;
                    }
                    arrput(raw->targets, rt);
                    raw->has_targets = true;
                }
                st = PM_OK;
                goto cleanup;
            }

            toml_datum_t url_val;
            if (!pm_toml_find_key(tgt_tab, "cdn_base_url", &url_val)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_toml_loc(tgt_tab),
                           "takeoff.cdn_base_url", "missing required cdn_base_url");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }

            pm_slice_t cdn_url;
            st = pm_toml_get_string(url_val, display_path, "takeoff.cdn_base_url",
                                    raw_arena, &cdn_url, err);
            if (st != PM_OK) {
                goto cleanup;
            }

            pm_slice_t eff_rev = pm_slice_from_cstr("assets-rev");
            if (raw->top.has_rev_dir) {
                eff_rev = raw->top.rev_dir;
            }
            if (cli != NULL && cli->rev_dir != NULL && cli->rev_dir[0] != '\0') {
                eff_rev = pm_slice_from_cstr(cli->rev_dir);
            }

            pm_slice_t strip_prefix;
            st = pm_build_rev_strip_prefix(eff_rev, raw_arena, &strip_prefix, err);
            if (st != PM_OK) {
                goto cleanup;
            }

            pm_slice_t dest_name;
            if (!pm_arena_copy_slice(raw_arena, pm_slice_from_cstr("default"), &dest_name)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory copying destination name");
                st = PM_ERR_NOMEM;
                goto cleanup;
            }

            pm_raw_dest_t dest;
            memset(&dest, 0, sizeof(dest));
            dest.name = dest_name;
            dest.has_base_url = true;
            dest.base_url = cdn_url;
            dest.base_url_loc = pm_toml_loc(url_val);
            dest.has_path_layout = true;
            dest.path_layout = PM_LAYOUT_STRIP_PREFIX;
            dest.path_layout_loc = pm_toml_loc(url_val);
            dest.has_strip_prefix = true;
            dest.strip_prefix = strip_prefix;
            dest.strip_prefix_loc = pm_toml_loc(url_val);
            dest.has_encode_paths = true;
            dest.encode_paths = true;

            if (cli_target != NULL) {
                pm_raw_target_t rt;
                memset(&rt, 0, sizeof(rt));
                if (!pm_arena_copy_slice(raw_arena, pm_slice_from_cstr(cli_target), &rt.name)) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory copying target name");
                    st = PM_ERR_NOMEM;
                    goto cleanup;
                }
                arrput(rt.section.destinations, dest);
                rt.section.has_destinations = true;
                rt.section.has_default_destination = true;
                rt.section.default_destination = dest_name;
                rt.section.default_destination_loc = pm_toml_loc(url_val);
                arrput(raw->targets, rt);
                raw->has_targets = true;
            } else {
                arrput(raw->top.destinations, dest);
                raw->top.has_destinations = true;
                raw->top.has_default_destination = true;
                raw->top.default_destination = dest_name;
                raw->top.default_destination_loc = pm_toml_loc(url_val);
            }
        }
    }

cleanup:
    toml_free(res);
    return st;
}

/* -------------------------------------------------------------------------
 * YAML Front-End (libyaml event parser)
 * ------------------------------------------------------------------------- */

static pm_loc_t pm_yaml_loc(yaml_mark_t mark) {
    pm_loc_t loc;
    loc.line = mark.line + 1;
    loc.col = mark.column + 1;
    return loc;
}

static pm_status_t pm_yaml_next(yaml_parser_t *parser,
                                yaml_event_t *event,
                                const char *display_path,
                                pm_err_t *err) {
    if (!yaml_parser_parse(parser, event)) {
        if (parser->error == YAML_MEMORY_ERROR) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing yaml config");
            return PM_ERR_NOMEM;
        }
        /*
         * Secret redaction: NEVER echo parser->problem or parser->context.
         */
        pm_loc_t loc = pm_yaml_loc(parser->problem_mark);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL, "yaml syntax error");
        return PM_ERR_CONFIG;
    }
    return PM_OK;
}

static bool pm_yaml_event_has_anchor(const yaml_event_t *ev) {
    switch (ev->type) {
        case YAML_SCALAR_EVENT:
            return ev->data.scalar.anchor != NULL;
        case YAML_SEQUENCE_START_EVENT:
            return ev->data.sequence_start.anchor != NULL;
        case YAML_MAPPING_START_EVENT:
            return ev->data.mapping_start.anchor != NULL;
        default:
            return false;
    }
}

static pm_status_t pm_yaml_reject_anchor_or_alias(const yaml_event_t *ev,
                                                  const char *display_path,
                                                  const char *key_path,
                                                  pm_err_t *err) {
    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type == YAML_ALIAS_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "yaml aliases are not supported");
        return PM_ERR_CONFIG;
    }
    if (pm_yaml_event_has_anchor(ev)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "yaml anchors are not supported");
        return PM_ERR_CONFIG;
    }
    return PM_OK;
}

/*
 * Checks whether an unquoted YAML plain scalar resolves to a non-string type
 * under the YAML 1.2 Core Schema (null, bool, int, float).
 */
static bool pm_yaml_plain_is_non_string(const uint8_t *s, size_t len) {
    if (len == 0) {
        return true; /* empty plain scalar is null */
    }

    pm_slice_t sl = pm_slice_from_bytes(s, len);
    if (pm_slice_eq(sl, pm_slice_from_cstr("~")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("null")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("Null")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("NULL")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("true")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("True")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("TRUE")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("false")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("False")) ||
        pm_slice_eq(sl, pm_slice_from_cstr("FALSE"))) {
        return true;
    }

    /* Optional leading sign for numeric literals. */
    size_t i = 0;
    if (s[i] == (uint8_t)'+' || s[i] == (uint8_t)'-') {
        i++;
        if (i >= len) {
            return false;
        }
    }

    pm_slice_t rem = pm_slice_from_bytes(s + i, len - i);
    if (pm_slice_eq(rem, pm_slice_from_cstr(".inf")) ||
        pm_slice_eq(rem, pm_slice_from_cstr(".Inf")) ||
        pm_slice_eq(rem, pm_slice_from_cstr(".INF"))) {
        return true;
    }
    if (i == 0 &&
        (pm_slice_eq(sl, pm_slice_from_cstr(".nan")) ||
         pm_slice_eq(sl, pm_slice_from_cstr(".NaN")) ||
         pm_slice_eq(sl, pm_slice_from_cstr(".NAN")))) {
        return true;
    }

    /* Octal 0o[0-7]+ or Hex 0x[0-9a-fA-F]+ (no sign per YAML 1.2 Core). */
    if (i == 0 && len >= 3 && s[0] == (uint8_t)'0' && s[1] == (uint8_t)'o') {
        for (size_t j = 2; j < len; j++) {
            if (s[j] < (uint8_t)'0' || s[j] > (uint8_t)'7') {
                return false;
            }
        }
        return true;
    }
    if (i == 0 && len >= 3 && s[0] == (uint8_t)'0' && s[1] == (uint8_t)'x') {
        for (size_t j = 2; j < len; j++) {
            uint8_t c = s[j];
            bool hex = (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
                       (c >= (uint8_t)'a' && c <= (uint8_t)'f') ||
                       (c >= (uint8_t)'A' && c <= (uint8_t)'F');
            if (!hex) {
                return false;
            }
        }
        return true;
    }

    /* Decimal int or float: [+-]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][+-]?[0-9]+)? */
    size_t int_digits = 0;
    while (i < len && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') {
        int_digits++;
        i++;
    }
    size_t frac_digits = 0;
    bool has_dot = false;
    if (i < len && s[i] == (uint8_t)'.') {
        has_dot = true;
        i++;
        while (i < len && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') {
            frac_digits++;
            i++;
        }
    }
    if (int_digits == 0 && (!has_dot || frac_digits == 0)) {
        return false;
    }
    if (i < len && (s[i] == (uint8_t)'e' || s[i] == (uint8_t)'E')) {
        i++;
        if (i < len && (s[i] == (uint8_t)'+' || s[i] == (uint8_t)'-')) {
            i++;
        }
        size_t exp_digits = 0;
        while (i < len && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') {
            exp_digits++;
            i++;
        }
        if (exp_digits == 0) {
            return false;
        }
    }
    return i == len;
}

static pm_status_t pm_yaml_parse_string_event(const yaml_event_t *ev,
                                              const char *display_path,
                                              const char *key_path,
                                              pm_arena_t *raw_arena,
                                              pm_slice_t *out,
                                              pm_err_t *err) {
    pm_status_t st = pm_yaml_reject_anchor_or_alias(ev, display_path, key_path, err);
    if (st != PM_OK) {
        return st;
    }

    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type != YAML_SCALAR_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected string");
        return PM_ERR_CONFIG;
    }

    const yaml_char_t *tag = ev->data.scalar.tag;
    if (tag != NULL && strcmp((const char *)tag, YAML_STR_TAG) != 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected string");
        return PM_ERR_CONFIG;
    }

    const uint8_t *val = (const uint8_t *)ev->data.scalar.value;
    size_t len = ev->data.scalar.length;

    if (tag == NULL && ev->data.scalar.style == YAML_PLAIN_SCALAR_STYLE) {
        if (pm_yaml_plain_is_non_string(val, len)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected string");
            return PM_ERR_CONFIG;
        }
    }

    if (len > 0 && (val == NULL || memchr(val, '\0', len) != NULL)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "string must not contain NUL byte");
        return PM_ERR_CONFIG;
    }

    if (!pm_arena_copy_slice(raw_arena, pm_slice_from_bytes(val, len), out)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
        return PM_ERR_NOMEM;
    }
    return PM_OK;
}

static pm_status_t pm_yaml_parse_bool_event(const yaml_event_t *ev,
                                            const char *display_path,
                                            const char *key_path,
                                            bool *out,
                                            pm_err_t *err) {
    pm_status_t st = pm_yaml_reject_anchor_or_alias(ev, display_path, key_path, err);
    if (st != PM_OK) {
        return st;
    }

    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type != YAML_SCALAR_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected boolean");
        return PM_ERR_CONFIG;
    }

    const yaml_char_t *tag = ev->data.scalar.tag;
    if (tag != NULL && strcmp((const char *)tag, YAML_BOOL_TAG) != 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected boolean");
        return PM_ERR_CONFIG;
    }
    if (ev->data.scalar.style != YAML_PLAIN_SCALAR_STYLE) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected boolean");
        return PM_ERR_CONFIG;
    }

    pm_slice_t sl = pm_slice_from_bytes(ev->data.scalar.value, ev->data.scalar.length);
    if (pm_slice_eq(sl, pm_slice_from_cstr("true"))) {
        *out = true;
        return PM_OK;
    }
    if (pm_slice_eq(sl, pm_slice_from_cstr("false"))) {
        *out = false;
        return PM_OK;
    }

    pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected boolean");
    return PM_ERR_CONFIG;
}

static pm_status_t pm_yaml_parse_map_key_event(const yaml_event_t *ev,
                                               const char *display_path,
                                               const char *container_path,
                                               pm_arena_t *raw_arena,
                                               pm_slice_t *out,
                                               pm_err_t *err) {
    pm_status_t st = pm_yaml_reject_anchor_or_alias(ev, display_path, container_path, err);
    if (st != PM_OK) {
        return st;
    }

    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type != YAML_SCALAR_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, container_path,
                   "mapping key must be a scalar string");
        return PM_ERR_CONFIG;
    }

    const yaml_char_t *tag = ev->data.scalar.tag;
    if (tag != NULL && strcmp((const char *)tag, YAML_STR_TAG) != 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, container_path,
                   "mapping key must be a string");
        return PM_ERR_CONFIG;
    }

    const uint8_t *val = (const uint8_t *)ev->data.scalar.value;
    size_t len = ev->data.scalar.length;
    if (len == 0 || val == NULL || memchr(val, '\0', len) != NULL) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, container_path,
                   "invalid mapping key");
        return PM_ERR_CONFIG;
    }
    if (tag == NULL && ev->data.scalar.style == YAML_PLAIN_SCALAR_STYLE &&
        pm_yaml_plain_is_non_string(val, len)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, container_path,
                   "mapping key must be a string");
        return PM_ERR_CONFIG;
    }

    if (!pm_arena_copy_slice(raw_arena, pm_slice_from_bytes(val, len), out)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
        return PM_ERR_NOMEM;
    }
    return PM_OK;
}

static pm_status_t pm_yaml_expect_mapping_start(const yaml_event_t *ev,
                                                const char *display_path,
                                                const char *key_path,
                                                pm_err_t *err) {
    pm_status_t st = pm_yaml_reject_anchor_or_alias(ev, display_path, key_path, err);
    if (st != PM_OK) {
        return st;
    }
    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type != YAML_MAPPING_START_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected mapping");
        return PM_ERR_CONFIG;
    }
    const yaml_char_t *tag = ev->data.mapping_start.tag;
    if (tag != NULL && strcmp((const char *)tag, YAML_MAP_TAG) != 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected mapping");
        return PM_ERR_CONFIG;
    }
    return PM_OK;
}

static pm_status_t pm_yaml_expect_seq_start(const yaml_event_t *ev,
                                            const char *display_path,
                                            const char *key_path,
                                            pm_err_t *err) {
    pm_status_t st = pm_yaml_reject_anchor_or_alias(ev, display_path, key_path, err);
    if (st != PM_OK) {
        return st;
    }
    pm_loc_t loc = pm_yaml_loc(ev->start_mark);
    if (ev->type != YAML_SEQUENCE_START_EVENT) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected sequence");
        return PM_ERR_CONFIG;
    }
    const yaml_char_t *tag = ev->data.sequence_start.tag;
    if (tag != NULL && strcmp((const char *)tag, YAML_SEQ_TAG) != 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path, "expected sequence");
        return PM_ERR_CONFIG;
    }
    return PM_OK;
}

static pm_status_t pm_yaml_parse_string_seq(yaml_parser_t *parser,
                                            const yaml_event_t *start_ev,
                                            const char *display_path,
                                            const char *key_path,
                                            pm_arena_t *raw_arena,
                                            pm_slice_t **out_items,
                                            pm_loc_t **out_locs,
                                            pm_err_t *err) {
    pm_status_t st = pm_yaml_expect_seq_start(start_ev, display_path, key_path, err);
    if (st != PM_OK) {
        return st;
    }

    size_t idx = 0;
    for (;;) {
        yaml_event_t ev;
        st = pm_yaml_next(parser, &ev, display_path, err);
        if (st != PM_OK) {
            return st;
        }
        if (ev.type == YAML_SEQUENCE_END_EVENT) {
            yaml_event_delete(&ev);
            return PM_OK;
        }

        char elem_path[224];
        pm_fmt_index_path(elem_path, sizeof(elem_path), key_path, idx);

        pm_slice_t s;
        pm_loc_t loc = pm_yaml_loc(ev.start_mark);
        st = pm_yaml_parse_string_event(&ev, display_path, elem_path, raw_arena, &s, err);
        yaml_event_delete(&ev);
        if (st != PM_OK) {
            return st;
        }

        arrput(*out_items, s);
        arrput(*out_locs, loc);
        idx++;
    }
}

static pm_status_t pm_yaml_parse_dest(yaml_parser_t *parser,
                                      const yaml_event_t *start_ev,
                                      const char *display_path,
                                      const char *dest_path,
                                      pm_arena_t *raw_arena,
                                      pm_raw_dest_t *dest,
                                      pm_err_t *err) {
    pm_status_t st = pm_yaml_expect_mapping_start(start_ev, display_path, dest_path, err);
    if (st != PM_OK) {
        return st;
    }

    pm_strset_t *seen = NULL;
    for (;;) {
        yaml_event_t kev;
        st = pm_yaml_next(parser, &kev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (kev.type == YAML_MAPPING_END_EVENT) {
            yaml_event_delete(&kev);
            st = PM_OK;
            goto cleanup;
        }

        pm_loc_t kloc = pm_yaml_loc(kev.start_mark);
        pm_slice_t ks;
        st = pm_yaml_parse_map_key_event(&kev, display_path, dest_path, raw_arena, &ks, err);
        yaml_event_delete(&kev);
        if (st != PM_OK) {
            goto cleanup;
        }

        char *key_cstr = (char *)(uintptr_t)ks.ptr;
        if (shgetp_null(seen, key_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, dest_path, "duplicate key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, key_cstr, (uint8_t)1u);

        yaml_event_t vev;
        st = pm_yaml_next(parser, &vev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        pm_loc_t vloc = pm_yaml_loc(vev.start_mark);

        char field_path[224];
        if (pm_slice_eq(ks, pm_slice_from_cstr("base_url"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "base_url");
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &dest->base_url, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            dest->has_base_url = true;
            dest->base_url_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("path_layout"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "path_layout");
            pm_slice_t layout_str;
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &layout_str, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            if (!pm_path_layout_parse(layout_str, &dest->path_layout)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, vloc, field_path,
                           "invalid path_layout (expected 'preserve', 'flatten', or 'strip_prefix')");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }
            dest->has_path_layout = true;
            dest->path_layout_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("strip_prefix"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "strip_prefix");
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &dest->strip_prefix, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            dest->has_strip_prefix = true;
            dest->strip_prefix_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("encode_paths"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "encode_paths");
            st = pm_yaml_parse_bool_event(&vev, display_path, field_path,
                                          &dest->encode_paths, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            dest->has_encode_paths = true;
            dest->encode_paths_loc = vloc;
        } else {
            yaml_event_delete(&vev);
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, dest_path, "unknown key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return st;
}

static pm_status_t pm_yaml_parse_destinations(yaml_parser_t *parser,
                                              const yaml_event_t *start_ev,
                                              const char *display_path,
                                              const char *prefix,
                                              pm_arena_t *raw_arena,
                                              pm_raw_dest_t **out_dests,
                                              pm_err_t *err) {
    char map_path[160];
    pm_fmt_key_path(map_path, sizeof(map_path), prefix, "destinations");

    pm_status_t st = pm_yaml_expect_mapping_start(start_ev, display_path, map_path, err);
    if (st != PM_OK) {
        return st;
    }

    pm_strset_t *seen = NULL;
    for (;;) {
        yaml_event_t kev;
        st = pm_yaml_next(parser, &kev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (kev.type == YAML_MAPPING_END_EVENT) {
            yaml_event_delete(&kev);
            st = PM_OK;
            goto cleanup;
        }

        pm_loc_t kloc = pm_yaml_loc(kev.start_mark);
        pm_slice_t name;
        st = pm_yaml_parse_map_key_event(&kev, display_path, map_path, raw_arena, &name, err);
        yaml_event_delete(&kev);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (!pm_is_valid_ident_name(name)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, map_path,
                       "invalid destination name");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, map_path, "duplicate key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        yaml_event_t vev;
        st = pm_yaml_next(parser, &vev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }

        char dest_path[192];
        pm_fmt_key_path(dest_path, sizeof(dest_path), map_path, name_cstr);

        pm_raw_dest_t dest;
        memset(&dest, 0, sizeof(dest));
        dest.name = name;
        dest.name_loc = kloc;

        st = pm_yaml_parse_dest(parser, &vev, display_path, dest_path, raw_arena, &dest, err);
        yaml_event_delete(&vev);
        if (st != PM_OK) {
            goto cleanup;
        }
        arrput(*out_dests, dest);
    }

cleanup:
    shfree(seen);
    return st;
}

static pm_status_t pm_yaml_parse_routes(yaml_parser_t *parser,
                                        const yaml_event_t *start_ev,
                                        const char *display_path,
                                        const char *prefix,
                                        pm_arena_t *raw_arena,
                                        pm_raw_route_t **out_routes,
                                        pm_err_t *err) {
    char routes_path[160];
    pm_fmt_key_path(routes_path, sizeof(routes_path), prefix, "routes");

    pm_status_t st = pm_yaml_expect_seq_start(start_ev, display_path, routes_path, err);
    if (st != PM_OK) {
        return st;
    }

    size_t ridx = 0;
    for (;;) {
        yaml_event_t rev;
        st = pm_yaml_next(parser, &rev, display_path, err);
        if (st != PM_OK) {
            return st;
        }
        if (rev.type == YAML_SEQUENCE_END_EVENT) {
            yaml_event_delete(&rev);
            return PM_OK;
        }

        char route_path[192];
        pm_fmt_route_path(route_path, sizeof(route_path), prefix, ridx, NULL);
        pm_loc_t rloc = pm_yaml_loc(rev.start_mark);

        st = pm_yaml_expect_mapping_start(&rev, display_path, route_path, err);
        yaml_event_delete(&rev);
        if (st != PM_OK) {
            return st;
        }

        pm_raw_route_t route;
        memset(&route, 0, sizeof(route));
        route.loc = rloc;

        pm_strset_t *seen = NULL;
        for (;;) {
            yaml_event_t kev;
            st = pm_yaml_next(parser, &kev, display_path, err);
            if (st != PM_OK) {
                goto route_fail;
            }
            if (kev.type == YAML_MAPPING_END_EVENT) {
                yaml_event_delete(&kev);
                break;
            }

            pm_loc_t kloc = pm_yaml_loc(kev.start_mark);
            pm_slice_t ks;
            st = pm_yaml_parse_map_key_event(&kev, display_path, route_path,
                                             raw_arena, &ks, err);
            yaml_event_delete(&kev);
            if (st != PM_OK) {
                goto route_fail;
            }

            char *key_cstr = (char *)(uintptr_t)ks.ptr;
            if (shgetp_null(seen, key_cstr) != NULL) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, route_path, "duplicate key");
                st = PM_ERR_CONFIG;
                goto route_fail;
            }
            shput(seen, key_cstr, (uint8_t)1u);

            yaml_event_t vev;
            st = pm_yaml_next(parser, &vev, display_path, err);
            if (st != PM_OK) {
                goto route_fail;
            }
            pm_loc_t vloc = pm_yaml_loc(vev.start_mark);

            char field_path[224];
            if (pm_slice_eq(ks, pm_slice_from_cstr("match"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, ridx, "match");
                st = pm_yaml_parse_string_seq(parser, &vev, display_path, field_path,
                                              raw_arena, &route.patterns, &route.pattern_locs,
                                              err);
                yaml_event_delete(&vev);
                if (st != PM_OK) {
                    goto route_fail;
                }
                route.has_match = true;
            } else if (pm_slice_eq(ks, pm_slice_from_cstr("destination"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, ridx, "destination");
                st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                                &route.destination, err);
                yaml_event_delete(&vev);
                if (st != PM_OK) {
                    goto route_fail;
                }
                route.has_destination = true;
                route.destination_loc = vloc;
            } else {
                yaml_event_delete(&vev);
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, route_path, "unknown key");
                st = PM_ERR_CONFIG;
                goto route_fail;
            }
        }

        shfree(seen);
        arrput(*out_routes, route);
        ridx++;
        continue;

    route_fail:
        shfree(seen);
        arrfree(route.patterns);
        arrfree(route.pattern_locs);
        return st;
    }
}

static pm_status_t pm_yaml_parse_section(yaml_parser_t *parser,
                                         const yaml_event_t *start_ev,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err);

static pm_status_t pm_yaml_parse_targets(yaml_parser_t *parser,
                                         const yaml_event_t *start_ev,
                                         const char *display_path,
                                         pm_arena_t *raw_arena,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    pm_status_t st = pm_yaml_expect_mapping_start(start_ev, display_path, "targets", err);
    if (st != PM_OK) {
        return st;
    }

    pm_strset_t *seen = NULL;
    for (;;) {
        yaml_event_t kev;
        st = pm_yaml_next(parser, &kev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (kev.type == YAML_MAPPING_END_EVENT) {
            yaml_event_delete(&kev);
            st = PM_OK;
            goto cleanup;
        }

        pm_loc_t kloc = pm_yaml_loc(kev.start_mark);
        pm_slice_t name;
        st = pm_yaml_parse_map_key_event(&kev, display_path, "targets", raw_arena, &name, err);
        yaml_event_delete(&kev);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (!pm_is_valid_ident_name(name)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, "targets",
                       "invalid target name");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, "targets", "duplicate key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        yaml_event_t vev;
        st = pm_yaml_next(parser, &vev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }

        char target_path[128];
        pm_fmt_key_path(target_path, sizeof(target_path), "targets", name_cstr);

        pm_raw_target_t tgt;
        memset(&tgt, 0, sizeof(tgt));
        tgt.name = name;
        tgt.name_loc = kloc;

        st = pm_yaml_parse_section(parser, &vev, false, display_path, target_path,
                                   raw_arena, &tgt.section, NULL, err);
        yaml_event_delete(&vev);
        if (st != PM_OK) {
            pm_raw_section_free(&tgt.section);
            goto cleanup;
        }
        arrput(root_cfg->targets, tgt);
    }

cleanup:
    shfree(seen);
    return st;
}

static pm_status_t pm_yaml_parse_section(yaml_parser_t *parser,
                                         const yaml_event_t *start_ev,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    pm_status_t st = pm_yaml_expect_mapping_start(start_ev, display_path, prefix, err);
    if (st != PM_OK) {
        return st;
    }

    pm_strset_t *seen = NULL;
    for (;;) {
        yaml_event_t kev;
        st = pm_yaml_next(parser, &kev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        if (kev.type == YAML_MAPPING_END_EVENT) {
            yaml_event_delete(&kev);
            st = PM_OK;
            goto cleanup;
        }

        pm_loc_t kloc = pm_yaml_loc(kev.start_mark);
        pm_slice_t ks;
        st = pm_yaml_parse_map_key_event(&kev, display_path, prefix, raw_arena, &ks, err);
        yaml_event_delete(&kev);
        if (st != PM_OK) {
            goto cleanup;
        }

        char *key_cstr = (char *)(uintptr_t)ks.ptr;
        if (shgetp_null(seen, key_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, prefix, "duplicate key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, key_cstr, (uint8_t)1u);

        yaml_event_t vev;
        st = pm_yaml_next(parser, &vev, display_path, err);
        if (st != PM_OK) {
            goto cleanup;
        }
        pm_loc_t vloc = pm_yaml_loc(vev.start_mark);

        char field_path[160];
        if (pm_slice_eq(ks, pm_slice_from_cstr("src_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "src_dir");
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &sec->src_dir, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_src_dir = true;
            sec->src_dir_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rev_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rev_dir");
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &sec->rev_dir, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_rev_dir = true;
            sec->rev_dir_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rewrite_extensions"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rewrite_extensions");
            st = pm_yaml_parse_string_seq(parser, &vev, display_path, field_path, raw_arena,
                                          &sec->rewrite_extensions, &sec->rewrite_ext_locs,
                                          err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_rewrite_extensions = true;
            sec->rewrite_extensions_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("default_destination"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "default_destination");
            st = pm_yaml_parse_string_event(&vev, display_path, field_path, raw_arena,
                                            &sec->default_destination, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_default_destination = true;
            sec->default_destination_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("allow_http"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "allow_http");
            st = pm_yaml_parse_bool_event(&vev, display_path, field_path,
                                          &sec->allow_http, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_allow_http = true;
            sec->allow_http_loc = vloc;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("destinations"))) {
            st = pm_yaml_parse_destinations(parser, &vev, display_path, prefix, raw_arena,
                                            &sec->destinations, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_destinations = true;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("routes"))) {
            st = pm_yaml_parse_routes(parser, &vev, display_path, prefix, raw_arena,
                                      &sec->routes, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            sec->has_routes = true;
        } else if (allow_targets && root_cfg != NULL &&
                   pm_slice_eq(ks, pm_slice_from_cstr("targets"))) {
            st = pm_yaml_parse_targets(parser, &vev, display_path, raw_arena, root_cfg, err);
            yaml_event_delete(&vev);
            if (st != PM_OK) {
                goto cleanup;
            }
            root_cfg->has_targets = true;
        } else {
            yaml_event_delete(&vev);
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, kloc, prefix, "unknown key");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return st;
}

static pm_status_t pm_parse_yaml(pm_slice_t bytes,
                                 const char *display_path,
                                 pm_arena_t *raw_arena,
                                 pm_raw_config_t *raw,
                                 pm_err_t *err) {
    yaml_parser_t parser;
    if (!yaml_parser_initialize(&parser)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory initializing yaml parser");
        return PM_ERR_NOMEM;
    }

    static const unsigned char empty_yaml[] = "";
    const unsigned char *input = (bytes.ptr != NULL) ? bytes.ptr : empty_yaml;
    yaml_parser_set_encoding(&parser, YAML_UTF8_ENCODING);
    yaml_parser_set_input_string(&parser, input, bytes.len);

    pm_status_t st = PM_OK;
    yaml_event_t ev;

    /* 1. Expect STREAM_START */
    st = pm_yaml_next(&parser, &ev, display_path, err);
    if (st != PM_OK) {
        goto cleanup;
    }
    if (ev.type != YAML_STREAM_START_EVENT) {
        pm_loc_t loc = pm_yaml_loc(ev.start_mark);
        yaml_event_delete(&ev);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL, "yaml syntax error");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }
    yaml_event_delete(&ev);

    /* 2. Expect DOCUMENT_START or STREAM_END (empty file) */
    st = pm_yaml_next(&parser, &ev, display_path, err);
    if (st != PM_OK) {
        goto cleanup;
    }
    if (ev.type == YAML_STREAM_END_EVENT) {
        yaml_event_delete(&ev);
        st = PM_OK;
        goto cleanup;
    }
    if (ev.type != YAML_DOCUMENT_START_EVENT) {
        pm_loc_t loc = pm_yaml_loc(ev.start_mark);
        yaml_event_delete(&ev);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL, "yaml syntax error");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }
    yaml_event_delete(&ev);

    /* 3. Expect root mapping (or empty plain scalar for empty document '---') */
    st = pm_yaml_next(&parser, &ev, display_path, err);
    if (st != PM_OK) {
        goto cleanup;
    }
    if (ev.type == YAML_SCALAR_EVENT &&
        ev.data.scalar.style == YAML_PLAIN_SCALAR_STYLE &&
        ev.data.scalar.length == 0 &&
        ev.data.scalar.tag == NULL &&
        ev.data.scalar.anchor == NULL) {
        yaml_event_delete(&ev);
    } else if (ev.type == YAML_DOCUMENT_END_EVENT) {
        yaml_event_delete(&ev);
        goto check_stream_end;
    } else {
        st = pm_yaml_parse_section(&parser, &ev, true, display_path, NULL,
                                   raw_arena, &raw->top, raw, err);
        yaml_event_delete(&ev);
        if (st != PM_OK) {
            goto cleanup;
        }
    }

    /* 4. Expect DOCUMENT_END */
    st = pm_yaml_next(&parser, &ev, display_path, err);
    if (st != PM_OK) {
        goto cleanup;
    }
    if (ev.type != YAML_DOCUMENT_END_EVENT) {
        pm_loc_t loc = pm_yaml_loc(ev.start_mark);
        yaml_event_delete(&ev);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL, "yaml syntax error");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }
    yaml_event_delete(&ev);

check_stream_end:
    /* 5. Expect STREAM_END (reject multi-document YAML streams) */
    st = pm_yaml_next(&parser, &ev, display_path, err);
    if (st != PM_OK) {
        goto cleanup;
    }
    if (ev.type != YAML_STREAM_END_EVENT) {
        pm_loc_t loc = pm_yaml_loc(ev.start_mark);
        yaml_event_delete(&ev);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL,
                   "multiple yaml documents are not supported");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }
    yaml_event_delete(&ev);
    st = PM_OK;

cleanup:
    yaml_parser_delete(&parser);
    return st;
}

/* -------------------------------------------------------------------------
 * JSON Front-End (yyjson)
 * ------------------------------------------------------------------------- */

static pm_status_t pm_json_get_string(yyjson_val *v,
                                      const char *display_path,
                                      const char *key_path,
                                      pm_arena_t *raw_arena,
                                      pm_slice_t *out,
                                      pm_err_t *err) {
    if (v == NULL || !yyjson_is_str(v)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), key_path,
                   "expected string");
        return PM_ERR_CONFIG;
    }
    const char *ptr = yyjson_get_str(v);
    size_t len = yyjson_get_len(v);
    if (ptr == NULL || (len > 0 && memchr(ptr, '\0', len) != NULL)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), key_path,
                   "string must not contain NUL byte");
        return PM_ERR_CONFIG;
    }
    if (!pm_arena_copy_slice(raw_arena, pm_slice_from_bytes(ptr, len), out)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
        return PM_ERR_NOMEM;
    }
    return PM_OK;
}

static pm_status_t pm_json_parse_string_array(yyjson_val *arr,
                                              const char *display_path,
                                              const char *key_path,
                                              pm_arena_t *raw_arena,
                                              pm_slice_t **out_items,
                                              pm_loc_t **out_locs,
                                              pm_err_t *err) {
    if (arr == NULL || !yyjson_is_arr(arr)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), key_path,
                   "expected array of strings");
        return PM_ERR_CONFIG;
    }

    yyjson_arr_iter iter;
    yyjson_arr_iter_init(arr, &iter);
    yyjson_val *elem = NULL;
    size_t idx = 0;
    while ((elem = yyjson_arr_iter_next(&iter)) != NULL) {
        char elem_path[224];
        pm_fmt_index_path(elem_path, sizeof(elem_path), key_path, idx);

        pm_slice_t s;
        pm_status_t st = pm_json_get_string(elem, display_path, elem_path, raw_arena, &s, err);
        if (st != PM_OK) {
            return st;
        }
        arrput(*out_items, s);
        arrput(*out_locs, pm_loc_none());
        idx++;
    }
    return PM_OK;
}

static pm_status_t pm_json_parse_dest(yyjson_val *obj,
                                      const char *display_path,
                                      const char *dest_path,
                                      pm_arena_t *raw_arena,
                                      pm_raw_dest_t *dest,
                                      pm_err_t *err) {
    if (obj == NULL || !yyjson_is_obj(obj)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), dest_path,
                   "expected object");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;

    yyjson_obj_iter iter;
    yyjson_obj_iter_init(obj, &iter);
    yyjson_val *kval = NULL;
    while ((kval = yyjson_obj_iter_next(&iter)) != NULL) {
        yyjson_val *vval = yyjson_obj_iter_get_val(kval);
        const char *k = yyjson_get_str(kval);
        size_t klen = yyjson_get_len(kval);
        if (k == NULL || klen == 0 || memchr(k, '\0', klen) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), dest_path,
                       "invalid key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t ks = pm_slice_from_bytes(k, klen);
        char *ks_copy = pm_arena_strndup(raw_arena, ks);
        if (ks_copy == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
        if (shgetp_null(seen, ks_copy) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), dest_path,
                       "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, ks_copy, (uint8_t)1u);

        char field_path[224];
        if (pm_slice_eq(ks, pm_slice_from_cstr("base_url"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "base_url");
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &dest->base_url, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            dest->has_base_url = true;
            dest->base_url_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("path_layout"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "path_layout");
            pm_slice_t layout_str;
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &layout_str, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            if (!pm_path_layout_parse(layout_str, &dest->path_layout)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), field_path,
                           "invalid path_layout (expected 'preserve', 'flatten', or 'strip_prefix')");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            dest->has_path_layout = true;
            dest->path_layout_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("strip_prefix"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "strip_prefix");
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &dest->strip_prefix, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            dest->has_strip_prefix = true;
            dest->strip_prefix_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("encode_paths"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), dest_path, "encode_paths");
            if (vval == NULL || !yyjson_is_bool(vval)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), field_path,
                           "expected boolean");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            dest->has_encode_paths = true;
            dest->encode_paths = yyjson_get_bool(vval);
            dest->encode_paths_loc = pm_loc_none();
        } else {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), dest_path,
                       "unknown key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_json_parse_destinations(yyjson_val *obj,
                                              const char *display_path,
                                              const char *prefix,
                                              pm_arena_t *raw_arena,
                                              pm_raw_dest_t **out_dests,
                                              pm_err_t *err) {
    char map_path[160];
    pm_fmt_key_path(map_path, sizeof(map_path), prefix, "destinations");

    if (obj == NULL || !yyjson_is_obj(obj)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), map_path,
                   "expected object");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;

    yyjson_obj_iter iter;
    yyjson_obj_iter_init(obj, &iter);
    yyjson_val *kval = NULL;
    while ((kval = yyjson_obj_iter_next(&iter)) != NULL) {
        yyjson_val *vval = yyjson_obj_iter_get_val(kval);
        const char *k = yyjson_get_str(kval);
        size_t klen = yyjson_get_len(kval);
        if (k == NULL || klen == 0 || memchr(k, '\0', klen) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), map_path,
                       "invalid destination name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_raw = pm_slice_from_bytes(k, klen);
        if (!pm_is_valid_ident_name(name_raw)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), map_path,
                       "invalid destination name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_copy;
        if (!pm_arena_copy_slice(raw_arena, name_raw, &name_copy)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name_copy.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), map_path,
                       "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        char dest_path[192];
        pm_fmt_key_path(dest_path, sizeof(dest_path), map_path, name_cstr);

        pm_raw_dest_t dest;
        memset(&dest, 0, sizeof(dest));
        dest.name = name_copy;
        dest.name_loc = pm_loc_none();

        status = pm_json_parse_dest(vval, display_path, dest_path, raw_arena, &dest, err);
        if (status != PM_OK) {
            goto cleanup;
        }
        arrput(*out_dests, dest);
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_json_parse_routes(yyjson_val *arr,
                                        const char *display_path,
                                        const char *prefix,
                                        pm_arena_t *raw_arena,
                                        pm_raw_route_t **out_routes,
                                        pm_err_t *err) {
    char routes_path[160];
    pm_fmt_key_path(routes_path, sizeof(routes_path), prefix, "routes");

    if (arr == NULL || !yyjson_is_arr(arr)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), routes_path,
                   "expected array of route objects");
        return PM_ERR_CONFIG;
    }

    yyjson_arr_iter iter;
    yyjson_arr_iter_init(arr, &iter);
    yyjson_val *elem = NULL;
    size_t ridx = 0;

    while ((elem = yyjson_arr_iter_next(&iter)) != NULL) {
        char route_path[192];
        pm_fmt_route_path(route_path, sizeof(route_path), prefix, ridx, NULL);

        if (!yyjson_is_obj(elem)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), route_path,
                       "expected object");
            return PM_ERR_CONFIG;
        }

        pm_raw_route_t route;
        memset(&route, 0, sizeof(route));
        route.loc = pm_loc_none();

        pm_strset_t *seen = NULL;
        pm_status_t status = PM_OK;

        yyjson_obj_iter riter;
        yyjson_obj_iter_init(elem, &riter);
        yyjson_val *kval = NULL;
        while ((kval = yyjson_obj_iter_next(&riter)) != NULL) {
            yyjson_val *vval = yyjson_obj_iter_get_val(kval);
            const char *k = yyjson_get_str(kval);
            size_t klen = yyjson_get_len(kval);
            if (k == NULL || klen == 0 || memchr(k, '\0', klen) != NULL) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), route_path,
                           "invalid key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }

            pm_slice_t ks = pm_slice_from_bytes(k, klen);
            char *ks_copy = pm_arena_strndup(raw_arena, ks);
            if (ks_copy == NULL) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
                status = PM_ERR_NOMEM;
                goto route_cleanup;
            }
            if (shgetp_null(seen, ks_copy) != NULL) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), route_path,
                           "duplicate key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }
            shput(seen, ks_copy, (uint8_t)1u);

            char field_path[224];
            if (pm_slice_eq(ks, pm_slice_from_cstr("match"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, ridx, "match");
                status = pm_json_parse_string_array(vval, display_path, field_path, raw_arena,
                                                    &route.patterns, &route.pattern_locs, err);
                if (status != PM_OK) {
                    goto route_cleanup;
                }
                route.has_match = true;
            } else if (pm_slice_eq(ks, pm_slice_from_cstr("destination"))) {
                pm_fmt_route_path(field_path, sizeof(field_path), prefix, ridx, "destination");
                status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                            &route.destination, err);
                if (status != PM_OK) {
                    goto route_cleanup;
                }
                route.has_destination = true;
                route.destination_loc = pm_loc_none();
            } else {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), route_path,
                           "unknown key");
                status = PM_ERR_CONFIG;
                goto route_cleanup;
            }
        }

    route_cleanup:
        shfree(seen);
        if (status != PM_OK) {
            arrfree(route.patterns);
            arrfree(route.pattern_locs);
            return status;
        }
        arrput(*out_routes, route);
        ridx++;
    }

    return PM_OK;
}

static pm_status_t pm_json_parse_section(yyjson_val *obj,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err);

static pm_status_t pm_json_parse_targets(yyjson_val *obj,
                                         const char *display_path,
                                         pm_arena_t *raw_arena,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    if (obj == NULL || !yyjson_is_obj(obj)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), "targets",
                   "expected object");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;

    yyjson_obj_iter iter;
    yyjson_obj_iter_init(obj, &iter);
    yyjson_val *kval = NULL;
    while ((kval = yyjson_obj_iter_next(&iter)) != NULL) {
        yyjson_val *vval = yyjson_obj_iter_get_val(kval);
        const char *k = yyjson_get_str(kval);
        size_t klen = yyjson_get_len(kval);
        if (k == NULL || klen == 0 || memchr(k, '\0', klen) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), "targets",
                       "invalid target name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_raw = pm_slice_from_bytes(k, klen);
        if (!pm_is_valid_ident_name(name_raw)) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), "targets",
                       "invalid target name");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t name_copy;
        if (!pm_arena_copy_slice(raw_arena, name_raw, &name_copy)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        char *name_cstr = (char *)(uintptr_t)name_copy.ptr;
        if (shgetp_null(seen, name_cstr) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), "targets",
                       "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, name_cstr, (uint8_t)1u);

        char target_path[128];
        pm_fmt_key_path(target_path, sizeof(target_path), "targets", name_cstr);

        pm_raw_target_t tgt;
        memset(&tgt, 0, sizeof(tgt));
        tgt.name = name_copy;
        tgt.name_loc = pm_loc_none();

        status = pm_json_parse_section(vval, false, display_path, target_path,
                                       raw_arena, &tgt.section, NULL, err);
        if (status != PM_OK) {
            pm_raw_section_free(&tgt.section);
            goto cleanup;
        }
        arrput(root_cfg->targets, tgt);
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_json_parse_section(yyjson_val *obj,
                                         bool allow_targets,
                                         const char *display_path,
                                         const char *prefix,
                                         pm_arena_t *raw_arena,
                                         pm_raw_section_t *sec,
                                         pm_raw_config_t *root_cfg,
                                         pm_err_t *err) {
    if (obj == NULL || !yyjson_is_obj(obj)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), prefix,
                   "expected object");
        return PM_ERR_CONFIG;
    }

    pm_strset_t *seen = NULL;
    pm_status_t status = PM_OK;

    yyjson_obj_iter iter;
    yyjson_obj_iter_init(obj, &iter);
    yyjson_val *kval = NULL;
    while ((kval = yyjson_obj_iter_next(&iter)) != NULL) {
        yyjson_val *vval = yyjson_obj_iter_get_val(kval);
        const char *k = yyjson_get_str(kval);
        size_t klen = yyjson_get_len(kval);
        if (k == NULL || klen == 0 || memchr(k, '\0', klen) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), prefix,
                       "invalid key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_slice_t ks = pm_slice_from_bytes(k, klen);
        char *ks_copy = pm_arena_strndup(raw_arena, ks);
        if (ks_copy == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing config");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
        if (shgetp_null(seen, ks_copy) != NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), prefix,
                       "duplicate key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
        shput(seen, ks_copy, (uint8_t)1u);

        char field_path[160];
        if (pm_slice_eq(ks, pm_slice_from_cstr("src_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "src_dir");
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &sec->src_dir, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_src_dir = true;
            sec->src_dir_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rev_dir"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rev_dir");
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &sec->rev_dir, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_rev_dir = true;
            sec->rev_dir_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("rewrite_extensions"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "rewrite_extensions");
            status = pm_json_parse_string_array(vval, display_path, field_path, raw_arena,
                                                &sec->rewrite_extensions,
                                                &sec->rewrite_ext_locs, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_rewrite_extensions = true;
            sec->rewrite_extensions_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("default_destination"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "default_destination");
            status = pm_json_get_string(vval, display_path, field_path, raw_arena,
                                        &sec->default_destination, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_default_destination = true;
            sec->default_destination_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("allow_http"))) {
            pm_fmt_key_path(field_path, sizeof(field_path), prefix, "allow_http");
            if (vval == NULL || !yyjson_is_bool(vval)) {
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), field_path,
                           "expected boolean");
                status = PM_ERR_CONFIG;
                goto cleanup;
            }
            sec->has_allow_http = true;
            sec->allow_http = yyjson_get_bool(vval);
            sec->allow_http_loc = pm_loc_none();
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("destinations"))) {
            status = pm_json_parse_destinations(vval, display_path, prefix, raw_arena,
                                                &sec->destinations, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_destinations = true;
        } else if (pm_slice_eq(ks, pm_slice_from_cstr("routes"))) {
            status = pm_json_parse_routes(vval, display_path, prefix, raw_arena,
                                          &sec->routes, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            sec->has_routes = true;
        } else if (allow_targets && root_cfg != NULL &&
                   pm_slice_eq(ks, pm_slice_from_cstr("targets"))) {
            status = pm_json_parse_targets(vval, display_path, raw_arena, root_cfg, err);
            if (status != PM_OK) {
                goto cleanup;
            }
            root_cfg->has_targets = true;
        } else {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), prefix,
                       "unknown key");
            status = PM_ERR_CONFIG;
            goto cleanup;
        }
    }

cleanup:
    shfree(seen);
    return status;
}

static pm_status_t pm_parse_json(pm_slice_t bytes,
                                 const char *display_path,
                                 pm_arena_t *raw_arena,
                                 pm_raw_config_t *raw,
                                 pm_err_t *err) {
    if (bytes.ptr == NULL || bytes.len == 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "json syntax error");
        return PM_ERR_CONFIG;
    }

    yyjson_read_err jerr;
    memset(&jerr, 0, sizeof(jerr));
    yyjson_doc *doc = yyjson_read_opts((char *)(uintptr_t)bytes.ptr,
                                       bytes.len,
                                       YYJSON_READ_NOFLAG,
                                       NULL,
                                       &jerr);
    if (doc == NULL) {
        if (jerr.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory parsing json config");
            return PM_ERR_NOMEM;
        }
        pm_loc_t loc = pm_offset_to_loc(bytes, jerr.pos);
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, NULL, "json syntax error");
        return PM_ERR_CONFIG;
    }

    yyjson_val *root = yyjson_doc_get_root(doc);
    pm_status_t st = pm_json_parse_section(root, true, display_path, NULL,
                                           raw_arena, &raw->top, raw, err);
    yyjson_doc_free(doc);
    return st;
}

/* -------------------------------------------------------------------------
 * Normalization & post-merge resolution / validation
 * ------------------------------------------------------------------------- */

static pm_status_t pm_normalize_dir_path(pm_slice_t raw,
                                         const char *display_path,
                                         pm_loc_t loc,
                                         const char *key_path,
                                         pm_arena_t *arena,
                                         pm_slice_t *out,
                                         pm_err_t *err) {
    if (raw.ptr == NULL || raw.len == 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "directory path must not be empty");
        return PM_ERR_CONFIG;
    }
    if (raw.ptr[0] == (uint8_t)'/') {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "directory path must be relative, not absolute");
        return PM_ERR_CONFIG;
    }

    pm_buf_t norm;
    pm_buf_init(&norm);
    pm_err_t sub_err;
    if (!pm_normalize_rel_path(raw, &norm, &sub_err)) {
        pm_buf_free(&norm);
        int code = (sub_err.code == PM_ERR_NOMEM) ? PM_ERR_NOMEM : PM_ERR_CONFIG;
        pm_cfg_err(err, code, display_path, loc, key_path,
                   (sub_err.msg[0] != '\0') ? sub_err.msg : "invalid directory path");
        return (pm_status_t)code;
    }

    bool ok = pm_arena_copy_slice(arena, pm_buf_as_slice(&norm), out);
    pm_buf_free(&norm);
    if (!ok) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating directory path");
        return PM_ERR_NOMEM;
    }
    return PM_OK;
}

static pm_status_t pm_normalize_ext(pm_slice_t raw,
                                    const char *display_path,
                                    pm_loc_t loc,
                                    const char *key_path,
                                    pm_arena_t *arena,
                                    pm_slice_t *out,
                                    pm_err_t *err) {
    if (raw.ptr == NULL || raw.len == 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "extension must not be empty");
        return PM_ERR_CONFIG;
    }

    for (size_t i = 0; i < raw.len; i++) {
        uint8_t c = raw.ptr[i];
        if (c <= 0x20u || c == 0x7Fu || c == (uint8_t)'/' || c == (uint8_t)'\\') {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                       "invalid file extension");
            return PM_ERR_CONFIG;
        }
    }

    bool has_dot = (raw.ptr[0] == (uint8_t)'.');
    if (has_dot && raw.len == 1) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, loc, key_path,
                   "invalid file extension");
        return PM_ERR_CONFIG;
    }

    size_t out_len = 0;
    size_t alloc_len = 0;
    if (!pm_add_size(raw.len, has_dot ? 0u : 1u, &out_len) ||
        !pm_add_size(out_len, 1u, &alloc_len)) {
        pm_err_set(err, PM_ERR_OVERFLOW, "extension length overflow");
        return PM_ERR_OVERFLOW;
    }

    char *buf = (char *)pm_arena_alloc(arena, alloc_len);
    if (buf == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating extension");
        return PM_ERR_NOMEM;
    }

    size_t pos = 0;
    if (!has_dot) {
        buf[pos++] = '.';
    }
    for (size_t i = 0; i < raw.len; i++) {
        buf[pos++] = (char)pm_ascii_lower(raw.ptr[i]);
    }
    buf[pos] = '\0';

    *out = pm_slice_from_bytes(buf, out_len);
    return PM_OK;
}

typedef struct {
    pm_slice_t name;
    bool has_base_url;
    pm_slice_t base_url;
    pm_loc_t base_url_loc;
    bool from_target_base_url;

    pm_path_layout_t path_layout;
    pm_loc_t path_layout_loc;
    bool layout_from_cli;

    bool has_strip_prefix;
    pm_slice_t strip_prefix;
    pm_loc_t strip_prefix_loc;

    bool encode_paths;
    bool from_cli_cdn;
} pm_merged_dest_t;

static pm_status_t pm_resolve_config(const pm_raw_config_t *raw,
                                     bool has_config_file,
                                     const char *display_path,
                                     const pm_cli_overrides_t *cli,
                                     pm_arena_t *arena,
                                     pm_config_t *out,
                                     pm_err_t *err) {
    memset(out, 0, sizeof(*out));
    out->default_dest_index = PM_DEST_INDEX_NONE;

    const pm_raw_target_t *selected_target = NULL;
    const char *target_name = (cli != NULL && cli->target_name != NULL &&
                               cli->target_name[0] != '\0')
                                  ? cli->target_name
                                  : NULL;

    if (target_name != NULL) {
        if (!has_config_file || raw == NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                       "target specified without a config file");
            return PM_ERR_CONFIG;
        }
        pm_slice_t target_slice = pm_slice_from_cstr(target_name);
        for (size_t i = 0; i < arrlenu(raw->targets); i++) {
            if (pm_slice_eq(raw->targets[i].name, target_slice)) {
                selected_target = &raw->targets[i];
                break;
            }
        }
        if (selected_target == NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), "targets",
                       "unknown target");
            return PM_ERR_CONFIG;
        }
    }

    const pm_raw_section_t *top = (raw != NULL) ? &raw->top : NULL;
    const pm_raw_section_t *tgt = (selected_target != NULL) ? &selected_target->section : NULL;

    /* 1. src_dir: CLI > target > top > default ("assets") */
    pm_slice_t src_dir_raw = pm_slice_from_cstr("assets");
    pm_loc_t src_dir_loc = pm_loc_none();
    const char *src_dir_key = "src_dir";
    const char *src_dir_src = display_path;
    if (top != NULL && top->has_src_dir) {
        src_dir_raw = top->src_dir;
        src_dir_loc = top->src_dir_loc;
    }
    if (tgt != NULL && tgt->has_src_dir) {
        src_dir_raw = tgt->src_dir;
        src_dir_loc = tgt->src_dir_loc;
    }
    if (cli != NULL && cli->src_dir != NULL) {
        src_dir_raw = pm_slice_from_cstr(cli->src_dir);
        src_dir_loc = pm_loc_none();
        src_dir_key = "--src-dir";
        src_dir_src = "<cli>";
    }
    pm_status_t st = pm_normalize_dir_path(src_dir_raw, src_dir_src, src_dir_loc,
                                           src_dir_key, arena, &out->src_dir, err);
    if (st != PM_OK) {
        return st;
    }

    /* 2. rev_dir: CLI > target > top > default ("assets-rev") */
    pm_slice_t rev_dir_raw = pm_slice_from_cstr("assets-rev");
    pm_loc_t rev_dir_loc = pm_loc_none();
    const char *rev_dir_key = "rev_dir";
    const char *rev_dir_src = display_path;
    if (top != NULL && top->has_rev_dir) {
        rev_dir_raw = top->rev_dir;
        rev_dir_loc = top->rev_dir_loc;
    }
    if (tgt != NULL && tgt->has_rev_dir) {
        rev_dir_raw = tgt->rev_dir;
        rev_dir_loc = tgt->rev_dir_loc;
    }
    if (cli != NULL && cli->rev_dir != NULL) {
        rev_dir_raw = pm_slice_from_cstr(cli->rev_dir);
        rev_dir_loc = pm_loc_none();
        rev_dir_key = "--rev-dir";
        rev_dir_src = "<cli>";
    }
    st = pm_normalize_dir_path(rev_dir_raw, rev_dir_src, rev_dir_loc,
                               rev_dir_key, arena, &out->rev_dir, err);
    if (st != PM_OK) {
        return st;
    }

    /* 3. allow_http: CLI > target > top > default (false) */
    bool allow_http = false;
    if (top != NULL && top->has_allow_http) {
        allow_http = top->allow_http;
    }
    if (tgt != NULL && tgt->has_allow_http) {
        allow_http = tgt->allow_http;
    }
    if (cli != NULL && cli->allow_http) {
        allow_http = true;
    }
    out->allow_http = allow_http;

    /* 4. exclude_dirs (from CLI) */
    if (cli != NULL && cli->exclude_dir_count > 0) {
        if (cli->exclude_dirs == NULL) {
            pm_err_set(err, PM_ERR_INTERNAL, "exclude_dirs pointer is NULL with non-zero count");
            return PM_ERR_INTERNAL;
        }
        pm_slice_t *ex = pm_arena_calloc(arena, cli->exclude_dir_count, sizeof(pm_slice_t));
        if (ex == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating exclude_dirs");
            return PM_ERR_NOMEM;
        }
        for (size_t i = 0; i < cli->exclude_dir_count; i++) {
            const char *d = cli->exclude_dirs[i];
            st = pm_normalize_dir_path(pm_slice_from_cstr(d), "<cli>", pm_loc_none(),
                                       "--exclude-dir", arena, &ex[i], err);
            if (st != PM_OK) {
                return st;
            }
        }
        out->exclude_dirs = ex;
        out->exclude_dir_count = cli->exclude_dir_count;
    }

    /* 5. rewrite_extensions: CLI > target > top > defaults */
    if (cli != NULL && cli->rewrite_ext_count > 0) {
        if (cli->rewrite_exts == NULL) {
            pm_err_set(err, PM_ERR_INTERNAL, "rewrite_exts pointer is NULL with non-zero count");
            return PM_ERR_INTERNAL;
        }
        pm_slice_t *exts = pm_arena_calloc(arena, cli->rewrite_ext_count, sizeof(pm_slice_t));
        if (exts == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating rewrite_exts");
            return PM_ERR_NOMEM;
        }
        for (size_t i = 0; i < cli->rewrite_ext_count; i++) {
            st = pm_normalize_ext(pm_slice_from_cstr(cli->rewrite_exts[i]),
                                  "<cli>", pm_loc_none(), "--rewrite-ext",
                                  arena, &exts[i], err);
            if (st != PM_OK) {
                return st;
            }
        }
        out->rewrite_exts = exts;
        out->rewrite_ext_count = cli->rewrite_ext_count;
    } else if ((tgt != NULL && tgt->has_rewrite_extensions) ||
               (top != NULL && top->has_rewrite_extensions)) {
        const pm_raw_section_t *ext_sec = (tgt != NULL && tgt->has_rewrite_extensions) ? tgt : top;
        size_t n = arrlenu(ext_sec->rewrite_extensions);
        if (n > 0) {
            pm_slice_t *exts = pm_arena_calloc(arena, n, sizeof(pm_slice_t));
            if (exts == NULL) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating rewrite_extensions");
                return PM_ERR_NOMEM;
            }
            for (size_t i = 0; i < n; i++) {
                char epath[128];
                pm_fmt_index_path(epath, sizeof(epath), "rewrite_extensions", i);
                st = pm_normalize_ext(ext_sec->rewrite_extensions[i],
                                      display_path, ext_sec->rewrite_ext_locs[i],
                                      epath, arena, &exts[i], err);
                if (st != PM_OK) {
                    return st;
                }
            }
            out->rewrite_exts = exts;
            out->rewrite_ext_count = n;
        }
    } else {
        pm_slice_t *exts = pm_arena_calloc(arena, PM_DEFAULT_REWRITE_EXT_COUNT, sizeof(pm_slice_t));
        if (exts == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating default rewrite_extensions");
            return PM_ERR_NOMEM;
        }
        for (size_t i = 0; i < PM_DEFAULT_REWRITE_EXT_COUNT; i++) {
            if (!pm_arena_copy_slice(arena, pm_slice_from_cstr(PM_DEFAULT_REWRITE_EXTS[i]),
                                     &exts[i])) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory copying default rewrite_extensions");
                return PM_ERR_NOMEM;
            }
        }
        out->rewrite_exts = exts;
        out->rewrite_ext_count = PM_DEFAULT_REWRITE_EXT_COUNT;
    }

    /* 6. Destinations, routes, and default_destination */
    pm_merged_dest_t *merged_dests = NULL;
    pm_stridx_t *dest_map = NULL;
    const pm_raw_route_t *active_routes = NULL;
    size_t active_route_count = 0;
    bool has_default_dest = false;
    pm_slice_t default_dest_name = {NULL, 0};
    pm_loc_t default_dest_loc = pm_loc_none();

    if (cli != NULL && cli->cdn_url != NULL) {
        /* Zero-config / CLI --cdn override synthesizes a single "default" destination. */
        pm_merged_dest_t d;
        memset(&d, 0, sizeof(d));
        d.name = pm_slice_from_cstr("default");
        d.has_base_url = true;
        d.base_url = pm_slice_from_cstr(cli->cdn_url);
        d.base_url_loc = pm_loc_none();
        d.path_layout = cli->has_path_layout ? cli->path_layout : PM_LAYOUT_FLATTEN;
        d.layout_from_cli = cli->has_path_layout;
        d.has_strip_prefix = false;
        d.encode_paths = true;
        d.from_cli_cdn = true;

        arrput(merged_dests, d);
        shput(dest_map, (char *)(uintptr_t)"default", (size_t)0);

        has_default_dest = true;
        default_dest_name = d.name;
        default_dest_loc = pm_loc_none();
        active_routes = NULL;
        active_route_count = 0;
    } else {
        /* Start with top-level destinations. */
        if (top != NULL) {
            for (size_t i = 0; i < arrlenu(top->destinations); i++) {
                const pm_raw_dest_t *rd = &top->destinations[i];
                pm_merged_dest_t md;
                memset(&md, 0, sizeof(md));
                md.name = rd->name;
                md.has_base_url = rd->has_base_url;
                md.base_url = rd->base_url;
                md.base_url_loc = rd->base_url_loc;
                md.path_layout = rd->has_path_layout ? rd->path_layout : PM_LAYOUT_PRESERVE;
                md.path_layout_loc = rd->path_layout_loc;
                md.has_strip_prefix = rd->has_strip_prefix;
                md.strip_prefix = rd->strip_prefix;
                md.strip_prefix_loc = rd->strip_prefix_loc;
                md.encode_paths = rd->has_encode_paths ? rd->encode_paths : true;

                size_t idx = arrlenu(merged_dests);
                arrput(merged_dests, md);
                shput(dest_map, (char *)(uintptr_t)rd->name.ptr, idx);
            }
        }

        /* Merge ONLY selected target's destinations (strict target isolation). */
        if (tgt != NULL) {
            for (size_t i = 0; i < arrlenu(tgt->destinations); i++) {
                const pm_raw_dest_t *td = &tgt->destinations[i];
                pm_stridx_t *found = shgetp_null(dest_map, (char *)(uintptr_t)td->name.ptr);
                if (found != NULL) {
                    pm_merged_dest_t *md = &merged_dests[found->value];
                    if (td->has_base_url) {
                        md->has_base_url = true;
                        md->base_url = td->base_url;
                        md->base_url_loc = td->base_url_loc;
                        md->from_target_base_url = true;
                    }
                    if (td->has_path_layout) {
                        md->path_layout = td->path_layout;
                        md->path_layout_loc = td->path_layout_loc;
                        if (td->path_layout != PM_LAYOUT_STRIP_PREFIX && !td->has_strip_prefix) {
                            md->has_strip_prefix = false;
                            md->strip_prefix = pm_slice_from_bytes(NULL, 0);
                        }
                    }
                    if (td->has_strip_prefix) {
                        md->has_strip_prefix = true;
                        md->strip_prefix = td->strip_prefix;
                        md->strip_prefix_loc = td->strip_prefix_loc;
                    }
                    if (td->has_encode_paths) {
                        md->encode_paths = td->encode_paths;
                    }
                } else {
                    pm_merged_dest_t md;
                    memset(&md, 0, sizeof(md));
                    md.name = td->name;
                    md.has_base_url = td->has_base_url;
                    md.base_url = td->base_url;
                    md.base_url_loc = td->base_url_loc;
                    md.from_target_base_url = true;
                    md.path_layout = td->has_path_layout ? td->path_layout : PM_LAYOUT_PRESERVE;
                    md.path_layout_loc = td->path_layout_loc;
                    md.has_strip_prefix = td->has_strip_prefix;
                    md.strip_prefix = td->strip_prefix;
                    md.strip_prefix_loc = td->strip_prefix_loc;
                    md.encode_paths = td->has_encode_paths ? td->encode_paths : true;

                    size_t idx = arrlenu(merged_dests);
                    arrput(merged_dests, md);
                    shput(dest_map, (char *)(uintptr_t)td->name.ptr, idx);
                }
            }
        }

        /* Apply CLI --path-layout override to all active destinations. */
        if (cli != NULL && cli->has_path_layout) {
            for (size_t i = 0; i < arrlenu(merged_dests); i++) {
                merged_dests[i].path_layout = cli->path_layout;
                merged_dests[i].layout_from_cli = true;
                if (cli->path_layout != PM_LAYOUT_STRIP_PREFIX) {
                    merged_dests[i].has_strip_prefix = false;
                    merged_dests[i].strip_prefix = pm_slice_from_bytes(NULL, 0);
                }
            }
        }

        /* Routes: target replaces top if set. */
        if (tgt != NULL && tgt->has_routes) {
            active_routes = tgt->routes;
            active_route_count = arrlenu(tgt->routes);
        } else if (top != NULL && top->has_routes) {
            active_routes = top->routes;
            active_route_count = arrlenu(top->routes);
        }

        /* default_destination: target overrides top if set. */
        if (tgt != NULL && tgt->has_default_destination) {
            has_default_dest = true;
            default_dest_name = tgt->default_destination;
            default_dest_loc = tgt->default_destination_loc;
        } else if (top != NULL && top->has_default_destination) {
            has_default_dest = true;
            default_dest_name = top->default_destination;
            default_dest_loc = top->default_destination_loc;
        }
    }

    /* 7. Validate active destinations */
    size_t dest_count = arrlenu(merged_dests);
    if (dest_count == 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "no destinations configured (provide --cdn or a config file)");
        st = PM_ERR_CONFIG;
        goto cleanup;
    }

    pm_dest_t *out_dests = pm_arena_calloc(arena, dest_count, sizeof(pm_dest_t));
    if (out_dests == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating destinations");
        st = PM_ERR_NOMEM;
        goto cleanup;
    }

    for (size_t i = 0; i < dest_count; i++) {
        const pm_merged_dest_t *md = &merged_dests[i];
        char key_buf[224];
        const char *err_file = md->from_cli_cdn ? "<cli>" : display_path;

        if (!md->has_base_url) {
            if (selected_target != NULL && md->from_target_base_url) {
                (void)snprintf(key_buf, sizeof(key_buf), "targets.%s.destinations.%s.base_url",
                               target_name, (const char *)md->name.ptr);
            } else {
                (void)snprintf(key_buf, sizeof(key_buf), "destinations.%s.base_url",
                               (const char *)md->name.ptr);
            }
            pm_cfg_err(err, PM_ERR_CONFIG, err_file, pm_loc_none(), key_buf,
                       "missing required base_url");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }

        pm_err_t url_err;
        if (!pm_validate_base_url(md->base_url, allow_http, &url_err)) {
            if (md->from_cli_cdn) {
                (void)snprintf(key_buf, sizeof(key_buf), "--cdn");
            } else if (selected_target != NULL && md->from_target_base_url) {
                (void)snprintf(key_buf, sizeof(key_buf), "targets.%s.destinations.%s.base_url",
                               target_name, (const char *)md->name.ptr);
            } else {
                (void)snprintf(key_buf, sizeof(key_buf), "destinations.%s.base_url",
                               (const char *)md->name.ptr);
            }
            pm_cfg_err(err, PM_ERR_URL, err_file, md->base_url_loc, key_buf,
                       (url_err.msg[0] != '\0') ? url_err.msg : "invalid base_url");
            st = PM_ERR_URL;
            goto cleanup;
        }

        if (md->path_layout == PM_LAYOUT_STRIP_PREFIX) {
            (void)snprintf(key_buf, sizeof(key_buf), "destinations.%s.strip_prefix",
                           (const char *)md->name.ptr);
            if (!md->has_strip_prefix || md->strip_prefix.len == 0) {
                pm_cfg_err(err, PM_ERR_CONFIG, err_file, md->path_layout_loc, key_buf,
                           "strip_prefix is required when path_layout is 'strip_prefix'");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }
            pm_buf_t sp_norm;
            pm_buf_init(&sp_norm);
            pm_err_t sp_err;
            if (!pm_normalize_rel_path(md->strip_prefix, &sp_norm, &sp_err)) {
                pm_buf_free(&sp_norm);
                pm_cfg_err(err, PM_ERR_URL, err_file, md->strip_prefix_loc, key_buf,
                           "invalid strip_prefix");
                st = PM_ERR_URL;
                goto cleanup;
            }
            pm_buf_free(&sp_norm);
        } else if (md->has_strip_prefix && !md->layout_from_cli) {
            (void)snprintf(key_buf, sizeof(key_buf), "destinations.%s.strip_prefix",
                           (const char *)md->name.ptr);
            pm_cfg_err(err, PM_ERR_CONFIG, err_file, md->strip_prefix_loc, key_buf,
                       "strip_prefix is only allowed when path_layout is 'strip_prefix'");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }

        if (!pm_arena_copy_slice(arena, md->name, &out_dests[i].name) ||
            !pm_arena_copy_slice(arena, md->base_url, &out_dests[i].base_url)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory copying destination");
            st = PM_ERR_NOMEM;
            goto cleanup;
        }
        if (md->path_layout == PM_LAYOUT_STRIP_PREFIX && md->has_strip_prefix) {
            if (!pm_arena_copy_slice(arena, md->strip_prefix, &out_dests[i].strip_prefix)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory copying strip_prefix");
                st = PM_ERR_NOMEM;
                goto cleanup;
            }
        } else {
            out_dests[i].strip_prefix = pm_slice_from_bytes(NULL, 0);
        }
        out_dests[i].path_layout = md->path_layout;
        out_dests[i].encode_paths = md->encode_paths;
    }

    out->destinations = out_dests;
    out->dest_count = dest_count;

    /* 8. Validate active routes & resolve destination indices */
    if (active_route_count > 0) {
        pm_route_t *out_routes = pm_arena_calloc(arena, active_route_count, sizeof(pm_route_t));
        if (out_routes == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating routes");
            st = PM_ERR_NOMEM;
            goto cleanup;
        }

        for (size_t i = 0; i < active_route_count; i++) {
            const pm_raw_route_t *rr = &active_routes[i];
            char rpath[192];

            size_t pat_count = arrlenu(rr->patterns);
            if (!rr->has_match || pat_count == 0) {
                pm_fmt_route_path(rpath, sizeof(rpath), NULL, i, "match");
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, rr->loc, rpath,
                           "route must specify a non-empty match array");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }
            if (!rr->has_destination || rr->destination.len == 0) {
                pm_fmt_route_path(rpath, sizeof(rpath), NULL, i, "destination");
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, rr->loc, rpath,
                           "route must specify a non-empty destination");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }

            pm_stridx_t *found_dest =
                shgetp_null(dest_map, (char *)(uintptr_t)rr->destination.ptr);
            if (found_dest == NULL) {
                pm_fmt_route_path(rpath, sizeof(rpath), NULL, i, "destination");
                pm_cfg_err(err, PM_ERR_CONFIG, display_path, rr->destination_loc, rpath,
                           "references undefined destination");
                st = PM_ERR_CONFIG;
                goto cleanup;
            }

            pm_slice_t *out_pats = pm_arena_calloc(arena, pat_count, sizeof(pm_slice_t));
            if (out_pats == NULL) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating route patterns");
                st = PM_ERR_NOMEM;
                goto cleanup;
            }

            for (size_t j = 0; j < pat_count; j++) {
                pm_err_t gerr;
                pm_status_t gst = pm_glob_validate(rr->patterns[j], &gerr);
                if (gst != PM_OK) {
                    char mbase[192];
                    char mpath[224];
                    pm_fmt_route_path(mbase, sizeof(mbase), NULL, i, "match");
                    pm_fmt_index_path(mpath, sizeof(mpath), mbase, j);
                    pm_cfg_err(err, PM_ERR_ROUTE, display_path, rr->pattern_locs[j], mpath,
                               (gerr.msg[0] != '\0') ? gerr.msg : "invalid glob pattern");
                    st = PM_ERR_ROUTE;
                    goto cleanup;
                }
                if (!pm_arena_copy_slice(arena, rr->patterns[j], &out_pats[j])) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory copying route pattern");
                    st = PM_ERR_NOMEM;
                    goto cleanup;
                }
            }

            out_routes[i].patterns = out_pats;
            out_routes[i].pattern_count = pat_count;
            if (!pm_arena_copy_slice(arena, rr->destination, &out_routes[i].destination)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory copying route destination");
                st = PM_ERR_NOMEM;
                goto cleanup;
            }
            out_routes[i].dest_index = found_dest->value;
        }

        out->routes = out_routes;
        out->route_count = active_route_count;
    }

    /* 9. Validate default_destination */
    if (has_default_dest) {
        if (default_dest_name.len == 0) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, default_dest_loc,
                       "default_destination", "must not be empty");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        pm_stridx_t *found_def =
            shgetp_null(dest_map, (char *)(uintptr_t)default_dest_name.ptr);
        if (found_def == NULL) {
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, default_dest_loc,
                       "default_destination", "references undefined destination");
            st = PM_ERR_CONFIG;
            goto cleanup;
        }
        if (!pm_arena_copy_slice(arena, default_dest_name, &out->default_destination)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory copying default_destination");
            st = PM_ERR_NOMEM;
            goto cleanup;
        }
        out->default_dest_index = found_def->value;
    } else if (active_route_count == 0) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(),
                   "default_destination", "missing default_destination");
        st = PM_ERR_CONFIG;
        goto cleanup;
    } else {
        out->default_destination = pm_slice_from_bytes(NULL, 0);
        out->default_dest_index = PM_DEST_INDEX_NONE;
    }

    st = PM_OK;

cleanup:
    shfree(dest_map);
    arrfree(merged_dests);
    if (st != PM_OK) {
        memset(out, 0, sizeof(*out));
        out->default_dest_index = PM_DEST_INDEX_NONE;
    }
    return st;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

bool pm_config_discover(const char *cwd_or_null, pm_buf_t *found_path) {
    static const char *const candidates[] = {
        "premap.toml",
        "premap.yaml",
        "premap.yml",
        "premap.json",
        "project.toml"
    };

    if (found_path == NULL) {
        return false;
    }
    pm_buf_reset(found_path);

    bool has_dir = (cwd_or_null != NULL && cwd_or_null[0] != '\0');
    size_t dir_len = has_dir ? strlen(cwd_or_null) : 0;
    bool need_sep = has_dir && cwd_or_null[dir_len - 1] != '/';

    pm_buf_t cand;
    pm_buf_init(&cand);

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        pm_buf_reset(&cand);
        if (has_dir) {
            if (!pm_buf_append(&cand, cwd_or_null, dir_len)) {
                pm_buf_free(&cand);
                return false;
            }
            if (need_sep && !pm_buf_append_byte(&cand, (uint8_t)'/')) {
                pm_buf_free(&cand);
                return false;
            }
        }
        if (!pm_buf_append_cstr(&cand, candidates[i]) || !pm_buf_append_nul(&cand)) {
            pm_buf_free(&cand);
            return false;
        }

        struct stat st;
        if (stat((const char *)cand.data, &st) == 0 && S_ISREG(st.st_mode)) {
            bool ok = pm_buf_append(found_path, cand.data, cand.len) &&
                      pm_buf_append_nul(found_path);
            pm_buf_free(&cand);
            if (!ok) {
                pm_buf_reset(found_path);
                return false;
            }
            return true;
        }
    }

    pm_buf_free(&cand);
    return false;
}

bool pm_config_format_from_path(const char *path, pm_config_format_t *out_fmt) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }

    if (cwk_path_get_style() != CWK_STYLE_UNIX) {
        cwk_path_set_style(CWK_STYLE_UNIX);
    }

    const char *ext = NULL;
    size_t ext_len = 0;
    if (!cwk_path_get_extension(path, &ext, &ext_len) || ext == NULL || ext_len == 0) {
        return false;
    }

    pm_slice_t s = pm_slice_from_bytes(ext, ext_len);
    if (pm_slice_ieq_ascii(s, pm_slice_from_cstr(".toml"))) {
        if (out_fmt != NULL) {
            *out_fmt = PM_CFG_FMT_TOML;
        }
        return true;
    }
    if (pm_slice_ieq_ascii(s, pm_slice_from_cstr(".yaml")) ||
        pm_slice_ieq_ascii(s, pm_slice_from_cstr(".yml"))) {
        if (out_fmt != NULL) {
            *out_fmt = PM_CFG_FMT_YAML;
        }
        return true;
    }
    if (pm_slice_ieq_ascii(s, pm_slice_from_cstr(".json"))) {
        if (out_fmt != NULL) {
            *out_fmt = PM_CFG_FMT_JSON;
        }
        return true;
    }
    return false;
}

pm_status_t pm_config_parse_bytes(pm_slice_t bytes,
                                  pm_config_format_t fmt,
                                  const char *display_path,
                                  const pm_cli_overrides_t *cli,
                                  pm_arena_t *arena,
                                  pm_config_t *out,
                                  pm_err_t *err) {
    pm_err_clear(err);

    if (arena == NULL || out == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "config parse arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }

    memset(out, 0, sizeof(*out));
    out->default_dest_index = PM_DEST_INDEX_NONE;

    if (bytes.len > 0 && bytes.ptr == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "config bytes pointer is NULL with non-zero length");
        return PM_ERR_INTERNAL;
    }
    if (bytes.len > 0 && !pm_is_valid_utf8(bytes.ptr, bytes.len)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "invalid UTF-8 encoding");
        return PM_ERR_CONFIG;
    }

    pm_arena_t raw_arena;
    pm_arena_init(&raw_arena, 0);

    pm_raw_config_t raw;
    memset(&raw, 0, sizeof(raw));

    pm_status_t st = PM_OK;
    switch (fmt) {
        case PM_CFG_FMT_TOML:
            st = pm_parse_toml(bytes, display_path, &raw_arena, &raw, err);
            break;
        case PM_CFG_FMT_YAML:
            st = pm_parse_yaml(bytes, display_path, &raw_arena, &raw, err);
            break;
        case PM_CFG_FMT_JSON:
            st = pm_parse_json(bytes, display_path, &raw_arena, &raw, err);
            break;
        default:
            pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                       "unsupported config format");
            st = PM_ERR_CONFIG;
            break;
    }

    if (st == PM_OK) {
        st = pm_resolve_config(&raw, true, display_path, cli, arena, out, err);
    }

    pm_raw_config_free(&raw);
    pm_arena_destroy(&raw_arena);
    return st;
}

pm_status_t pm_config_parse_project_bytes(pm_slice_t bytes,
                                          const char *display_path,
                                          const pm_cli_overrides_t *cli,
                                          pm_arena_t *arena,
                                          pm_config_t *out,
                                          pm_err_t *err) {
    pm_err_clear(err);

    if (arena == NULL || out == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "config parse arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }

    memset(out, 0, sizeof(*out));
    out->default_dest_index = PM_DEST_INDEX_NONE;

    if (bytes.len > 0 && bytes.ptr == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "config bytes pointer is NULL with non-zero length");
        return PM_ERR_INTERNAL;
    }
    if (bytes.len > 0 && !pm_is_valid_utf8(bytes.ptr, bytes.len)) {
        pm_cfg_err(err, PM_ERR_CONFIG, display_path, pm_loc_none(), NULL,
                   "invalid UTF-8 encoding");
        return PM_ERR_CONFIG;
    }

    pm_arena_t raw_arena;
    pm_arena_init(&raw_arena, 0);

    pm_raw_config_t raw;
    memset(&raw, 0, sizeof(raw));

    pm_status_t st = pm_parse_project_toml(bytes, display_path, cli, &raw_arena, &raw, err);
    if (st == PM_OK) {
        st = pm_resolve_config(&raw, true, display_path, cli, arena, out, err);
    }

    pm_raw_config_free(&raw);
    pm_arena_destroy(&raw_arena);
    return st;
}

static pm_status_t pm_read_config_file(const char *path, pm_buf_t *out, pm_err_t *err) {
    pm_buf_reset(out);

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        pm_err_set(err, PM_ERR_IO, "failed to open config '%s': %s", path, strerror(errno));
        return PM_ERR_IO;
    }

    struct stat st_buf;
    if (fstat(fileno(fp), &st_buf) == 0 && S_ISDIR(st_buf.st_mode)) {
        fclose(fp);
        pm_err_set(err, PM_ERR_IO, "config path '%s' is a directory", path);
        return PM_ERR_IO;
    }

    uint8_t chunk[PM_CONFIG_IO_CHUNK];
    pm_status_t status = PM_OK;

    for (;;) {
        size_t nread = fread(chunk, 1, sizeof(chunk), fp);
        if (nread > 0) {
            size_t next_len = 0;
            if (!pm_add_size(out->len, nread, &next_len) || next_len > PM_CONFIG_MAX_BYTES) {
                pm_err_set(err, PM_ERR_OVERFLOW,
                           "config file '%s' exceeds maximum allowed size (%zu bytes)",
                           path, PM_CONFIG_MAX_BYTES);
                status = PM_ERR_OVERFLOW;
                goto cleanup;
            }
            if (!pm_buf_append(out, chunk, nread)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory reading config file");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
        }
        if (nread < sizeof(chunk)) {
            if (ferror(fp)) {
                pm_err_set(err, PM_ERR_IO,
                           "failed reading config '%s': %s", path, strerror(errno));
                status = PM_ERR_IO;
                goto cleanup;
            }
            break;
        }
    }

cleanup:
    fclose(fp);
    if (status != PM_OK) {
        pm_buf_reset(out);
    }
    return status;
}

pm_status_t pm_config_load(const pm_cli_overrides_t *cli,
                           pm_arena_t *arena,
                           pm_config_t *out,
                           pm_err_t *err) {
    pm_err_clear(err);

    if (arena == NULL || out == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "config load arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }

    memset(out, 0, sizeof(*out));
    out->default_dest_index = PM_DEST_INDEX_NONE;

    const char *explicit_path = (cli != NULL) ? cli->config_path : NULL;
    const char *project_path = (cli != NULL) ? cli->project_path : NULL;
    if (explicit_path != NULL && project_path != NULL) {
        pm_cfg_err(err, PM_ERR_CONFIG, "<cli>", pm_loc_none(), "--project",
                   "--config and --project cannot be combined");
        return PM_ERR_CONFIG;
    }
    bool disable_discovery = (explicit_path != NULL && strcmp(explicit_path, "-") == 0);

    pm_buf_t discovered;
    pm_buf_init(&discovered);

    const char *load_path = NULL;
    bool is_project_mode = false;
    if (project_path != NULL) {
        if (project_path[0] == '\0') {
            pm_buf_free(&discovered);
            pm_cfg_err(err, PM_ERR_CONFIG, "<cli>", pm_loc_none(), "--project",
                       "project path must not be empty");
            return PM_ERR_CONFIG;
        }
        load_path = project_path;
        is_project_mode = true;
    } else if (disable_discovery) {
        load_path = NULL;
    } else if (explicit_path != NULL) {
        if (explicit_path[0] == '\0') {
            pm_buf_free(&discovered);
            pm_cfg_err(err, PM_ERR_CONFIG, "<cli>", pm_loc_none(), "--config",
                       "config path must not be empty");
            return PM_ERR_CONFIG;
        }
        load_path = explicit_path;
        is_project_mode = pm_path_is_project_toml(load_path);
    } else if (pm_config_discover(NULL, &discovered)) {
        load_path = (const char *)discovered.data;
        is_project_mode = pm_path_is_project_toml(load_path);
    }

    pm_status_t status = PM_OK;
    if (load_path == NULL) {
        status = pm_resolve_config(NULL, false, "<cli>", cli, arena, out, err);
        pm_buf_free(&discovered);
        return status;
    }

    pm_config_format_t fmt = PM_CFG_FMT_TOML;
    if (!pm_config_format_from_path(load_path, &fmt)) {
        pm_cfg_err(err, PM_ERR_CONFIG, load_path, pm_loc_none(), NULL,
                   "unsupported config file extension (expected .toml, .yaml, .yml, or .json)");
        pm_buf_free(&discovered);
        return PM_ERR_CONFIG;
    }
    if (is_project_mode && fmt != PM_CFG_FMT_TOML) {
        pm_cfg_err(err, PM_ERR_CONFIG, load_path, pm_loc_none(), "--project",
                   "project file must use .toml extension");
        pm_buf_free(&discovered);
        return PM_ERR_CONFIG;
    }

    pm_buf_t file_bytes;
    pm_buf_init(&file_bytes);
    status = pm_read_config_file(load_path, &file_bytes, err);
    if (status == PM_OK) {
        if (is_project_mode) {
            status = pm_config_parse_project_bytes(pm_buf_as_slice(&file_bytes), load_path,
                                                   cli, arena, out, err);
        } else {
            status = pm_config_parse_bytes(pm_buf_as_slice(&file_bytes), fmt, load_path,
                                           cli, arena, out, err);
        }
    }

    pm_buf_free(&file_bytes);
    pm_buf_free(&discovered);
    return status;
}
