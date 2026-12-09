#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#elif !defined(_WIN32)
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif

#include "fs_ops.h"

#include "cwalk.h"
#include "stb_ds.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include "facet_atomic.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include "fs_windows.h"
#else
#include <dirent.h>
#include <unistd.h>
#endif

#define FACET_MAX_WALK_DEPTH ((size_t)256)
#define FACET_COPY_BUF_SIZE  ((size_t)65536)
#define FACET_MAX_FILE_BYTES ((size_t)PTRDIFF_MAX)

static FACET_ATOMIC(uint64_t) g_tmp_seq = 0;

/* -------------------------------------------------------------------------
 * Link mode helpers
 * ------------------------------------------------------------------------- */

bool facet_link_mode_parse(const char *str, facet_link_mode_t *out) {
    if (str == NULL || out == NULL) {
        return false;
    }
    if (strcmp(str, "copy") == 0) {
        *out = FACET_LINK_COPY;
        return true;
    }
    if (strcmp(str, "hardlink") == 0) {
        *out = FACET_LINK_HARDLINK;
        return true;
    }
    if (strcmp(str, "symlink") == 0) {
        *out = FACET_LINK_SYMLINK;
        return true;
    }
    return false;
}

const char *facet_link_mode_name(facet_link_mode_t mode) {
    switch (mode) {
        case FACET_LINK_COPY:
            return "copy";
        case FACET_LINK_HARDLINK:
            return "hardlink";
        case FACET_LINK_SYMLINK:
            return "symlink";
    }
    return "unknown";
}

/* -------------------------------------------------------------------------
 * Tree lifecycle
 * ------------------------------------------------------------------------- */

void facet_tree_init(facet_tree_t *tree) {
    if (tree == NULL) {
        return;
    }
    memset(tree, 0, sizeof(*tree));
    tree->input_root_fd = -1;
    tree->input_root_mode = 0755;
}

void facet_tree_close(facet_tree_t *tree) {
    if (tree == NULL) {
        return;
    }
    if (tree->input_root_fd >= 0) {
        close(tree->input_root_fd);
        tree->input_root_fd = -1;
    }
}

void facet_stage_init(facet_stage_t *stage) {
    if (stage == NULL) {
        return;
    }
    memset(stage, 0, sizeof(*stage));
    stage->stage_root_fd = -1;
    stage->root_mode = 0755;
}

/* -------------------------------------------------------------------------
 * Path utilities
 * ------------------------------------------------------------------------- */

static char *facet_strdup_heap(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    size_t total = 0;
    if (!facet_add_size(len, 1, &total)) {
        return NULL;
    }
    char *copy = malloc(total);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, total);
    return copy;
}

static char *facet_strndup_heap(const char *s, size_t len) {
    size_t total = 0;
    if (!facet_add_size(len, 1, &total)) {
        return NULL;
    }
    char *copy = malloc(total);
    if (copy == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(copy, s, len);
    }
    copy[len] = '\0';
    return copy;
}

static size_t facet_root_len(const char *path) {
#ifdef _WIN32
    return win_root_len(path);
#else
    return path[0] == '/' ? 1u : 0u;
#endif
}

static char *facet_parent_copy(const char *path, const char *slash) {
    if (!slash) return facet_strdup_heap(".");
    size_t len = (size_t)(slash - path);
    size_t root = facet_root_len(path);
    return facet_strndup_heap(path, len < root ? root : len);
}

static bool facet_path_is_same_or_prefix(const char *prefix, const char *path) {
    if (prefix == NULL || path == NULL) {
        return false;
    }
    size_t root = facet_root_len(prefix);
    if (root && strlen(prefix) == root && prefix[root - 1] == '/') {
        return strncmp(prefix, path, root) == 0;
    }
    size_t plen = strlen(prefix);
    return strncmp(path, prefix, plen) == 0 &&
           (path[plen] == '\0' || path[plen] == '/');
}

#ifdef _WIN32
static bool facet_cwk_normalize_buf(const char *path, facet_buf_t *out) {
    char *full = win_fullpath(path);
    if (!full) return false;
    facet_buf_reset(out);
    bool ok = facet_buf_append_cstr(out, full) && facet_buf_append_nul(out);
    free(full);
    return ok;
}

static bool facet_cwk_absolute_buf(const char *base, const char *rel, facet_buf_t *out) {
    facet_buf_t joined;
    facet_buf_init(&joined);
    bool ok = facet_buf_append_cstr(&joined, base) &&
              facet_buf_append_byte(&joined, '/') && facet_buf_append_cstr(&joined, rel) &&
              facet_buf_append_nul(&joined) && facet_cwk_normalize_buf((const char *)joined.data, out);
    facet_buf_free(&joined);
    return ok;
}
#else
static bool facet_cwk_normalize_buf(const char *path, facet_buf_t *out) {
    facet_buf_reset(out);
    cwk_path_set_style(CWK_STYLE_UNIX);
    size_t need = cwk_path_normalize(path, NULL, 0);
    size_t cap = 0;
    if (!facet_add_size(need, 1, &cap) || !facet_buf_reserve(out, cap)) {
        return false;
    }
    size_t written = cwk_path_normalize(path, (char *)out->data, cap);
    out->len = (written < cap) ? written : (cap - 1);
    out->data[out->len] = '\0';
    return true;
}

static bool facet_cwk_absolute_buf(const char *base, const char *rel, facet_buf_t *out) {
    facet_buf_reset(out);
    cwk_path_set_style(CWK_STYLE_UNIX);
    size_t need = cwk_path_get_absolute(base, rel, NULL, 0);
    size_t cap = 0;
    if (!facet_add_size(need, 1, &cap) || !facet_buf_reserve(out, cap)) {
        return false;
    }
    size_t written = cwk_path_get_absolute(base, rel, (char *)out->data, cap);
    out->len = (written < cap) ? written : (cap - 1);
    out->data[out->len] = '\0';
    return true;
}

static bool facet_get_cwd_buf(facet_buf_t *out, facet_err_t *err) {
    facet_buf_reset(out);
    size_t cap = 256;
    for (;;) {
        if (!facet_buf_reserve(out, cap)) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory allocating cwd buffer");
            return false;
        }
        if (getcwd((char *)out->data, out->cap) != NULL) {
            out->len = strlen((const char *)out->data);
            return true;
        }
        if (errno != ERANGE) {
            facet_err_set(err, FACET_ERR_IO, "getcwd failed: %s", strerror(errno));
            return false;
        }
        size_t next_cap = 0;
        if (!facet_mul_size(cap, 2, &next_cap)) {
            facet_err_set(err, FACET_ERR_OVERFLOW, "cwd path too long");
            return false;
        }
        cap = next_cap;
    }
}
#endif

/*
 * Canonicalizes a path that may not exist yet by walking up to the deepest
 * existing ancestor, resolving it via realpath(), and resolving the remaining
 * suffix components via cwalk.
 */
static facet_status_t facet_canonicalize_maybe_missing(const char *path,
                                                 facet_buf_t *out,
                                                 facet_err_t *err) {
    facet_buf_t abs_buf;
    facet_buf_init(&abs_buf);

#ifdef _WIN32
    if (!facet_cwk_normalize_buf(path, &abs_buf)) {
        facet_err_set(err, FACET_ERR_IO, "cannot resolve path '%s': %s", path, strerror(errno));
        facet_buf_free(&abs_buf);
        return FACET_ERR_IO;
    }
#else
    if (path[0] == '/') {
        if (!facet_buf_append_cstr(&abs_buf, path) || !facet_buf_append_nul(&abs_buf)) {
            facet_buf_free(&abs_buf);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory resolving path");
            return FACET_ERR_NOMEM;
        }
    } else {
        facet_buf_t cwd;
        facet_buf_init(&cwd);
        if (!facet_get_cwd_buf(&cwd, err)) {
            facet_buf_free(&cwd);
            facet_buf_free(&abs_buf);
            return (facet_status_t)err->code;
        }
        bool ok = facet_buf_append_slice(&abs_buf, facet_buf_as_slice(&cwd)) &&
                  facet_buf_append_byte(&abs_buf, (uint8_t)'/') &&
                  facet_buf_append_cstr(&abs_buf, path) &&
                  facet_buf_append_nul(&abs_buf);
        facet_buf_free(&cwd);
        if (!ok) {
            facet_buf_free(&abs_buf);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory resolving path");
            return FACET_ERR_NOMEM;
        }
    }
#endif

    size_t root = facet_root_len((const char *)abs_buf.data);
    while (abs_buf.len > root && abs_buf.data[abs_buf.len - 1] == (uint8_t)'/') {
        abs_buf.len--;
    }
    abs_buf.data[abs_buf.len] = '\0';

    /* Walk up from full path until realpath succeeds on an existing prefix. */
    size_t split = abs_buf.len;
    char *real_base = NULL;
    for (;;) {
        char saved = (char)abs_buf.data[split];
        abs_buf.data[split] = '\0';
        const char *probe = (split == 0) ? "/" : (const char *)abs_buf.data;
        real_base = realpath(probe, NULL);
        abs_buf.data[split] = (uint8_t)saved;
        if (real_base != NULL) {
            break;
        }
        if (errno != ENOENT && errno != ENOTDIR) {
            int saved_errno = errno;
            facet_buf_free(&abs_buf);
            facet_err_set(err, FACET_ERR_IO, "cannot resolve path '%s': %s",
                       path, strerror(saved_errno));
            return FACET_ERR_IO;
        }
        if (split <= root) {
            facet_buf_free(&abs_buf);
            facet_err_set(err, FACET_ERR_IO, "cannot resolve root for path '%s'", path);
            return FACET_ERR_IO;
        }
        /* Find previous '/' */
        size_t pos = split;
        while (pos > root && abs_buf.data[pos - 1] != (uint8_t)'/') {
            pos--;
        }
        while (pos > root && abs_buf.data[pos - 1] == (uint8_t)'/') {
            pos--;
        }
        split = pos;
    }

    /* Remaining suffix starts after any '/' at `split`. */
    const char *suffix = (const char *)abs_buf.data + split;
    while (*suffix == '/') {
        suffix++;
    }

    bool ok = false;
    if (*suffix == '\0') {
        facet_buf_reset(out);
        ok = facet_buf_append_cstr(out, real_base) && facet_buf_append_nul(out);
    } else {
        ok = facet_cwk_absolute_buf(real_base, suffix, out);
    }

    free(real_base);
    facet_buf_free(&abs_buf);

    if (!ok) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory normalizing path");
        return FACET_ERR_NOMEM;
    }
    return FACET_OK;
}

static bool facet_trim_trailing_slashes_copy(const char *path, facet_buf_t *out) {
#ifdef _WIN32
    if (!facet_cwk_normalize_buf(path, out)) return false;
#else
    facet_buf_reset(out);
    if (!facet_buf_append_cstr(out, path) || !facet_buf_append_nul(out)) {
        return false;
    }
#endif
    size_t root = facet_root_len((const char *)out->data);
    while (out->len > root && out->data[out->len - 1] == (uint8_t)'/') {
        out->len--;
    }
    out->data[out->len] = '\0';
    return true;
}

/* -------------------------------------------------------------------------
 * Input validation & --out overlap rejection
 * ------------------------------------------------------------------------- */

facet_status_t facet_fs_check_out_overlap(const char *input_dir,
                                    const char *out_dir,
                                    facet_err_t *err) {
    if (input_dir == NULL || input_dir[0] == '\0') {
        facet_err_set(err, FACET_ERR_USAGE, "input directory path must not be empty");
        return FACET_ERR_USAGE;
    }
    if (out_dir == NULL || out_dir[0] == '\0') {
        facet_err_set(err, FACET_ERR_USAGE, "--out directory path must not be empty");
        return FACET_ERR_USAGE;
    }

    struct stat in_st;
    if (stat(input_dir, &in_st) != 0) {
        facet_err_set(err, FACET_ERR_IO, "cannot access input directory '%s': %s",
                   input_dir, strerror(errno));
        return FACET_ERR_IO;
    }
    if (!S_ISDIR(in_st.st_mode)) {
        facet_err_set(err, FACET_ERR_SAFETY, "input path '%s' is not a directory", input_dir);
        return FACET_ERR_SAFETY;
    }

    char *real_in = realpath(input_dir, NULL);
    if (real_in == NULL) {
        facet_err_set(err, FACET_ERR_IO, "cannot canonicalize input directory '%s': %s",
                   input_dir, strerror(errno));
        return FACET_ERR_IO;
    }

    facet_buf_t out_trimmed;
    facet_buf_init(&out_trimmed);
    if (!facet_trim_trailing_slashes_copy(out_dir, &out_trimmed)) {
        free(real_in);
        facet_buf_free(&out_trimmed);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory checking --out path");
        return FACET_ERR_NOMEM;
    }

    struct stat out_lst;
    bool out_exists = false;
    if (lstat((const char *)out_trimmed.data, &out_lst) == 0) {
        out_exists = true;
        if (S_ISLNK(out_lst.st_mode)) {
            free(real_in);
            facet_buf_free(&out_trimmed);
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' must not be a symlink", out_dir);
            return FACET_ERR_SAFETY;
        }
        if (!S_ISDIR(out_lst.st_mode)) {
            free(real_in);
            facet_buf_free(&out_trimmed);
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' exists and is not a directory", out_dir);
            return FACET_ERR_SAFETY;
        }
        if (out_lst.st_dev == in_st.st_dev && out_lst.st_ino == in_st.st_ino) {
            free(real_in);
            facet_buf_free(&out_trimmed);
            facet_err_set(err, FACET_ERR_SAFETY, "--out directory '%s' must not equal input directory", out_dir);
            return FACET_ERR_SAFETY;
        }
    } else if (errno != ENOENT && errno != ENOTDIR) {
        int saved_errno = errno;
        free(real_in);
        facet_buf_free(&out_trimmed);
        facet_err_set(err, FACET_ERR_IO, "cannot inspect --out path '%s': %s",
                   out_dir, strerror(saved_errno));
        return FACET_ERR_IO;
    }

    facet_buf_t canon_out;
    facet_buf_init(&canon_out);
    facet_status_t st = facet_canonicalize_maybe_missing((const char *)out_trimmed.data,
                                                   &canon_out, err);
    facet_buf_free(&out_trimmed);
    if (st != FACET_OK) {
        free(real_in);
        facet_buf_free(&canon_out);
        return st;
    }

    const char *out_canon_str = (const char *)canon_out.data;
    if (strcmp(real_in, out_canon_str) == 0) {
        free(real_in);
        facet_buf_free(&canon_out);
        facet_err_set(err, FACET_ERR_SAFETY, "--out directory '%s' must not equal input directory", out_dir);
        return FACET_ERR_SAFETY;
    }
#ifdef _WIN32
    /* Conservatively reject case-insensitive aliases, even on a directory
     * with Windows per-directory case sensitivity enabled. */
    if (win_path_prefix(real_in, out_canon_str)) {
#else
    if (facet_path_is_same_or_prefix(real_in, out_canon_str)) {
#endif
        free(real_in);
        facet_buf_free(&canon_out);
        facet_err_set(err, FACET_ERR_SAFETY, "--out directory '%s' must not be nested inside input directory", out_dir);
        return FACET_ERR_SAFETY;
    }
#ifdef _WIN32
    if (win_path_prefix(out_canon_str, real_in)) {
#else
    if (facet_path_is_same_or_prefix(out_canon_str, real_in)) {
#endif
        free(real_in);
        facet_buf_free(&canon_out);
        facet_err_set(err, FACET_ERR_SAFETY, "--out directory '%s' must not be an ancestor of input directory", out_dir);
        return FACET_ERR_SAFETY;
    }

    (void)out_exists;
    free(real_in);
    facet_buf_free(&canon_out);
    return FACET_OK;
}

/* -------------------------------------------------------------------------
 * Safe relative path traversal (no '..', no symlinks)
 * ------------------------------------------------------------------------- */

static facet_status_t facet_fs_open_parent_at(int root_fd,
                                        const char *rel_path,
                                        int *out_parent_fd,
                                        const char **out_base,
                                        bool *out_close_parent,
                                        facet_err_t *err) {
    if (root_fd < 0 || rel_path == NULL || rel_path[0] == '\0') {
        facet_err_set(err, FACET_ERR_SAFETY, "invalid relative path for fd-relative operation");
        return FACET_ERR_SAFETY;
    }
    if (rel_path[0] == '/') {
        facet_err_set(err, FACET_ERR_SAFETY, "relative path '%s' must not be absolute", rel_path);
        return FACET_ERR_SAFETY;
    }

    int cur_fd = root_fd;
    bool owns_cur = false;
    const char *p = rel_path;

    for (;;) {
        const char *slash = strchr(p, '/');
        if (slash == NULL) {
            if (*p == '\0' || strcmp(p, ".") == 0 || strcmp(p, "..") == 0) {
                if (owns_cur) {
                    close(cur_fd);
                }
                facet_err_set(err, FACET_ERR_SAFETY, "unsafe path component in '%s'", rel_path);
                return FACET_ERR_SAFETY;
            }
            *out_parent_fd = cur_fd;
            *out_base = p;
            *out_close_parent = owns_cur;
            return FACET_OK;
        }

        size_t seg_len = (size_t)(slash - p);
        if (seg_len == 0 ||
            (seg_len == 1 && p[0] == '.') ||
            (seg_len == 2 && p[0] == '.' && p[1] == '.')) {
            if (owns_cur) {
                close(cur_fd);
            }
            facet_err_set(err, FACET_ERR_SAFETY, "unsafe path segment in '%s'", rel_path);
            return FACET_ERR_SAFETY;
        }

        char stack_seg[256];
        char *seg_buf = stack_seg;
        if (seg_len >= sizeof(stack_seg)) {
            seg_buf = facet_strndup_heap(p, seg_len);
            if (seg_buf == NULL) {
                if (owns_cur) {
                    close(cur_fd);
                }
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory traversing path");
                return FACET_ERR_NOMEM;
            }
        } else {
            memcpy(seg_buf, p, seg_len);
            seg_buf[seg_len] = '\0';
        }

        int next_fd = openat(cur_fd, seg_buf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int saved_errno = errno;
        if (seg_buf != stack_seg) {
            free(seg_buf);
        }
        if (owns_cur) {
            close(cur_fd);
        }
        if (next_fd < 0) {
            int code = (saved_errno == ELOOP || saved_errno == ENOTDIR)
                           ? FACET_ERR_SAFETY
                           : FACET_ERR_IO;
            facet_err_set(err, code, "cannot traverse directory for '%s': %s",
                       rel_path, strerror(saved_errno));
            return (facet_status_t)code;
        }
        cur_fd = next_fd;
        owns_cur = true;
        p = slash + 1;
    }
}

/* -------------------------------------------------------------------------
 * Directory walk & file classification
 * ------------------------------------------------------------------------- */

static bool facet_rel_path_in_dir(facet_slice_t rel_path, facet_slice_t dir) {
    if (dir.ptr == NULL || dir.len == 0) {
        return false;
    }
    if (rel_path.len <= dir.len) {
        return false;
    }
    return memcmp(rel_path.ptr, dir.ptr, dir.len) == 0 &&
           rel_path.ptr[dir.len] == (uint8_t)'/';
}

static bool facet_has_rewrite_ext(facet_slice_t rel_path, const facet_config_t *config) {
    if (config == NULL || config->rewrite_exts == NULL || config->rewrite_ext_count == 0) {
        return false;
    }
    /* Find start of basename */
    size_t base_start = 0;
    for (size_t i = rel_path.len; i > 0; i--) {
        if (rel_path.ptr[i - 1] == (uint8_t)'/') {
            base_start = i;
            break;
        }
    }
    /* Find last '.' in basename */
    size_t dot_pos = SIZE_MAX;
    for (size_t i = rel_path.len; i > base_start; i--) {
        if (rel_path.ptr[i - 1] == (uint8_t)'.') {
            dot_pos = i - 1;
            break;
        }
    }
    if (dot_pos == SIZE_MAX) {
        return false;
    }
    facet_slice_t ext = {rel_path.ptr + dot_pos, rel_path.len - dot_pos};
    for (size_t i = 0; i < config->rewrite_ext_count; i++) {
        if (facet_slice_ieq_ascii(ext, config->rewrite_exts[i])) {
            return true;
        }
    }
    return false;
}

static facet_file_kind_t facet_classify_regular_file(facet_slice_t rel_path,
                                               const facet_config_t *config,
                                               facet_slice_t *out_rev_subdir) {
    out_rev_subdir->ptr = (const uint8_t *)"";
    out_rev_subdir->len = 0;

    if (config == NULL) {
        return FACET_FILE_UNTOUCHED;
    }

    if (facet_rel_path_in_dir(rel_path, config->src_dir)) {
        return FACET_FILE_UNTOUCHED;
    }
    for (size_t i = 0; i < config->exclude_dir_count; i++) {
        if (facet_rel_path_in_dir(rel_path, config->exclude_dirs[i])) {
            return FACET_FILE_UNTOUCHED;
        }
    }

    if (!facet_has_rewrite_ext(rel_path, config)) {
        return FACET_FILE_UNTOUCHED;
    }

    if (facet_rel_path_in_dir(rel_path, config->rev_dir)) {
        size_t start = config->rev_dir.len + 1;
        size_t last_slash = SIZE_MAX;
        for (size_t i = rel_path.len; i > start; i--) {
            if (rel_path.ptr[i - 1] == (uint8_t)'/') {
                last_slash = i - 1;
                break;
            }
        }
        if (last_slash != SIZE_MAX && last_slash > start) {
            out_rev_subdir->ptr = rel_path.ptr + start;
            out_rev_subdir->len = last_slash - start;
        }
        return FACET_FILE_REV_REWRITE;
    }

    return FACET_FILE_SITE_REWRITE;
}

static facet_status_t facet_readlinkat_buf(int dirfd,
                                     const char *name,
                                     facet_buf_t *out,
                                     facet_err_t *err) {
    facet_buf_reset(out);
    size_t cap = 256;
    for (;;) {
        if (!facet_buf_reserve(out, cap)) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory reading symlink target");
            return FACET_ERR_NOMEM;
        }
        ssize_t n = readlinkat(dirfd, name, (char *)out->data, cap - 1);
        if (n < 0) {
#ifdef _WIN32
            if (errno == EINVAL) {
                facet_err_set(err, FACET_ERR_SAFETY, "unsupported reparse point '%s' in input directory", name);
                return FACET_ERR_SAFETY;
            }
#endif
            facet_err_set(err, FACET_ERR_IO, "readlinkat('%s') failed: %s", name, strerror(errno));
            return FACET_ERR_IO;
        }
        if ((size_t)n < cap - 1) {
            out->len = (size_t)n;
            out->data[out->len] = '\0';
            return FACET_OK;
        }
        size_t next_cap = 0;
        if (!facet_mul_size(cap, 2, &next_cap)) {
            facet_err_set(err, FACET_ERR_OVERFLOW, "symlink target too long");
            return FACET_ERR_OVERFLOW;
        }
        cap = next_cap;
    }
}

typedef struct {
    const facet_config_t *config;
    facet_arena_t *arena;
    const char *input_real_path;
    facet_dir_entry_t *dirs;   /* stb_ds dynamic array */
    facet_file_entry_t *files; /* stb_ds dynamic array */
} facet_walk_ctx_t;

static facet_status_t facet_validate_symlink_inside_root(const facet_walk_ctx_t *ctx,
                                                   const char *rel_prefix,
                                                   const char *rel_path,
                                                   const char *target,
                                                   facet_err_t *err) {
    if (target[0] == '\0') {
        facet_err_set(err, FACET_ERR_SAFETY, "empty symlink target at '%s'", rel_path);
        return FACET_ERR_SAFETY;
    }

    facet_buf_t resolved;
    facet_buf_init(&resolved);

    if (facet_root_len(target) > 0) {
        if (!facet_cwk_normalize_buf(target, &resolved)) {
            facet_buf_free(&resolved);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory validating symlink");
            return FACET_ERR_NOMEM;
        }
    } else {
        facet_buf_t link_dir;
        facet_buf_init(&link_dir);
        bool ok = facet_buf_append_cstr(&link_dir, ctx->input_real_path);
        if (ok && rel_prefix[0] != '\0') {
            if (link_dir.len == 0 || link_dir.data[link_dir.len - 1] != (uint8_t)'/') {
                ok = facet_buf_append_byte(&link_dir, (uint8_t)'/');
            }
            if (ok) {
                ok = facet_buf_append_cstr(&link_dir, rel_prefix);
            }
        }
        if (ok) {
            ok = facet_buf_append_nul(&link_dir);
        }
        if (!ok || !facet_cwk_absolute_buf((const char *)link_dir.data, target, &resolved)) {
            facet_buf_free(&link_dir);
            facet_buf_free(&resolved);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory validating symlink");
            return FACET_ERR_NOMEM;
        }
        facet_buf_free(&link_dir);
    }

#ifdef _WIN32
    if (win_path_prefix(ctx->input_real_path, (const char *)resolved.data) != 1) {
        facet_buf_free(&resolved);
        facet_err_set(err, FACET_ERR_SAFETY, "symlink '%s' escapes input directory", rel_path);
        return FACET_ERR_SAFETY;
    }
    /* Compare canonical casing on case-sensitive NTFS directories. Also
     * resolve any existing ancestor before accepting a dangling link. */
    facet_buf_t canon;
    facet_buf_init(&canon);
    facet_status_t target_status = facet_canonicalize_maybe_missing((const char *)resolved.data, &canon, err);
    facet_buf_free(&resolved);
    if (target_status != FACET_OK) {
        facet_buf_free(&canon);
        return target_status;
    }
    resolved = canon;
#endif
    if (!facet_path_is_same_or_prefix(ctx->input_real_path, (const char *)resolved.data)) {
        facet_buf_free(&resolved);
        facet_err_set(err, FACET_ERR_SAFETY,
                   "symlink '%s' escapes input directory", rel_path);
        return FACET_ERR_SAFETY;
    }
    facet_buf_free(&resolved);

    /* Defense-in-depth: if the symlink resolves on disk (e.g. chained symlinks),
     * verify realpath also stays strictly inside input_real_path. */
    facet_buf_t full_link;
    facet_buf_init(&full_link);
    bool ok = facet_buf_append_cstr(&full_link, ctx->input_real_path);
    if (ok && (full_link.len == 0 || full_link.data[full_link.len - 1] != (uint8_t)'/')) {
        ok = facet_buf_append_byte(&full_link, (uint8_t)'/');
    }
    if (ok) {
        ok = facet_buf_append_cstr(&full_link, rel_path) && facet_buf_append_nul(&full_link);
    }
    if (!ok) {
        facet_buf_free(&full_link);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory validating symlink");
        return FACET_ERR_NOMEM;
    }

    char *real_target = realpath((const char *)full_link.data, NULL);
    int real_errno = errno;
    facet_buf_free(&full_link);
    if (real_target != NULL) {
        bool inside = facet_path_is_same_or_prefix(ctx->input_real_path, real_target);
        free(real_target);
        if (!inside) {
            facet_err_set(err, FACET_ERR_SAFETY,
                       "symlink '%s' resolves outside input directory", rel_path);
            return FACET_ERR_SAFETY;
        }
    } else if (real_errno == ELOOP) {
        facet_err_set(err, FACET_ERR_SAFETY, "symlink loop detected at '%s'", rel_path);
        return FACET_ERR_SAFETY;
#ifdef _WIN32
    } else if (real_errno != ENOENT && real_errno != ENOTDIR) {
        facet_err_set(err, FACET_ERR_SAFETY, "cannot validate symlink '%s': %s", rel_path, strerror(real_errno));
        return FACET_ERR_SAFETY;
#endif
    }

    return FACET_OK;
}

static facet_status_t facet_walk_dir(facet_walk_ctx_t *ctx,
                               int dirfd,
                               const char *rel_prefix,
                               size_t depth,
                               facet_err_t *err) {
    if (depth > FACET_MAX_WALK_DEPTH) {
        facet_err_set(err, FACET_ERR_SAFETY, "input directory nesting exceeds limit (%zu)",
                   FACET_MAX_WALK_DEPTH);
        return FACET_ERR_SAFETY;
    }

    int dup_fd = fcntl(dirfd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        facet_err_set(err, FACET_ERR_IO, "fcntl(F_DUPFD_CLOEXEC) failed: %s", strerror(errno));
        return FACET_ERR_IO;
    }

    DIR *d = fdopendir(dup_fd);
    if (d == NULL) {
        int saved_errno = errno;
        close(dup_fd);
        facet_err_set(err, FACET_ERR_IO, "fdopendir failed: %s", strerror(saved_errno));
        return FACET_ERR_IO;
    }

    facet_buf_t rel_buf;
    facet_buf_init(&rel_buf);
    facet_buf_t link_buf;
    facet_buf_init(&link_buf);
    facet_status_t status = FACET_OK;

    for (;;) {
        errno = 0;
        struct dirent *de = readdir(d);
        if (de == NULL) {
            if (errno != 0) {
                facet_err_set(err, FACET_ERR_IO, "readdir failed: %s", strerror(errno));
                status = FACET_ERR_IO;
            }
            break;
        }

        const char *name = de->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if (strchr(name, '/') != NULL) {
            facet_err_set(err, FACET_ERR_SAFETY, "illegal '/' in directory entry name");
            status = FACET_ERR_SAFETY;
            break;
        }

        facet_buf_reset(&rel_buf);
        bool ok = true;
        if (rel_prefix[0] != '\0') {
            ok = facet_buf_append_cstr(&rel_buf, rel_prefix) &&
                 facet_buf_append_byte(&rel_buf, (uint8_t)'/');
        }
        if (ok) {
            ok = facet_buf_append_cstr(&rel_buf, name) && facet_buf_append_nul(&rel_buf);
        }
        if (!ok) {
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory building relative path");
            status = FACET_ERR_NOMEM;
            break;
        }

        struct stat st;
        if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            facet_err_set(err, FACET_ERR_IO, "fstatat('%s') failed: %s",
                       (const char *)rel_buf.data, strerror(errno));
            status = FACET_ERR_IO;
            break;
        }

        if (S_ISDIR(st.st_mode)) {
            char *rel_copy = facet_arena_strndup(ctx->arena, facet_buf_as_slice(&rel_buf));
            if (rel_copy == NULL) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording directory");
                status = FACET_ERR_NOMEM;
                break;
            }
            facet_dir_entry_t entry;
            entry.rel_path = facet_slice_from_bytes(rel_copy, rel_buf.len);
            entry.mode = (mode_t)(st.st_mode & 07777u);
            arrput(ctx->dirs, entry);

            int child_fd = openat(dirfd, name,
                                  O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child_fd < 0) {
                int saved_errno = errno;
                int code = (saved_errno == ELOOP || saved_errno == ENOTDIR)
                               ? FACET_ERR_SAFETY
                               : FACET_ERR_IO;
                facet_err_set(err, code, "openat('%s') failed: %s",
                           rel_copy, strerror(saved_errno));
                status = (facet_status_t)code;
                break;
            }

            status = facet_walk_dir(ctx, child_fd, rel_copy, depth + 1, err);
            close(child_fd);
            if (status != FACET_OK) {
                break;
            }
        } else if (S_ISLNK(st.st_mode)) {
            status = facet_readlinkat_buf(dirfd, name, &link_buf, err);
            if (status != FACET_OK) {
                break;
            }
            status = facet_validate_symlink_inside_root(ctx, rel_prefix,
                                                     (const char *)rel_buf.data,
                                                     (const char *)link_buf.data,
                                                     err);
            if (status != FACET_OK) {
                break;
            }

            char *rel_copy = facet_arena_strndup(ctx->arena, facet_buf_as_slice(&rel_buf));
            char *tgt_copy = facet_arena_strndup(ctx->arena, facet_buf_as_slice(&link_buf));
            if (rel_copy == NULL || tgt_copy == NULL) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording symlink");
                status = FACET_ERR_NOMEM;
                break;
            }

            facet_file_entry_t entry;
            memset(&entry, 0, sizeof(entry));
            entry.rel_path = facet_slice_from_bytes(rel_copy, rel_buf.len);
            entry.rev_subdir = facet_slice_from_bytes("", 0);
            entry.symlink_target = facet_slice_from_bytes(tgt_copy, link_buf.len);
            entry.mode = 0;
            entry.size = 0;
            entry.kind = FACET_FILE_UNTOUCHED;
            entry.is_symlink = true;
#ifdef _WIN32
            entry.directory_symlink = st.directory_link;
#endif
            arrput(ctx->files, entry);
        } else if (S_ISREG(st.st_mode)) {
            char *rel_copy = facet_arena_strndup(ctx->arena, facet_buf_as_slice(&rel_buf));
            if (rel_copy == NULL) {
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording file");
                status = FACET_ERR_NOMEM;
                break;
            }
            facet_slice_t rel_slice = facet_slice_from_bytes(rel_copy, rel_buf.len);
            facet_slice_t raw_rev_subdir = {NULL, 0};
            facet_file_kind_t kind = facet_classify_regular_file(rel_slice, ctx->config, &raw_rev_subdir);

            facet_slice_t rev_subdir = facet_slice_from_bytes("", 0);
            if (kind == FACET_FILE_REV_REWRITE && raw_rev_subdir.len > 0) {
                char *sub_copy = facet_arena_strndup(ctx->arena, raw_rev_subdir);
                if (sub_copy == NULL) {
                    facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording rev_subdir");
                    status = FACET_ERR_NOMEM;
                    break;
                }
                rev_subdir = facet_slice_from_bytes(sub_copy, raw_rev_subdir.len);
            }

            facet_file_entry_t entry;
            memset(&entry, 0, sizeof(entry));
            entry.rel_path = rel_slice;
            entry.rev_subdir = rev_subdir;
            entry.symlink_target = facet_slice_from_bytes("", 0);
            entry.mode = (mode_t)(st.st_mode & 07777u);
            entry.size = st.st_size;
            entry.kind = kind;
            entry.is_symlink = false;
            arrput(ctx->files, entry);
        } else {
            facet_err_set(err, FACET_ERR_SAFETY,
                       "unsupported non-regular file '%s' in input directory",
                       (const char *)rel_buf.data);
            status = FACET_ERR_SAFETY;
            break;
        }
    }

    facet_buf_free(&link_buf);
    facet_buf_free(&rel_buf);
    closedir(d);
    return status;
}

static int facet_cmp_dir_entry(const void *a, const void *b) {
    const facet_dir_entry_t *da = (const facet_dir_entry_t *)a;
    const facet_dir_entry_t *db = (const facet_dir_entry_t *)b;
    return facet_slice_cmp(da->rel_path, db->rel_path);
}

static int facet_cmp_file_entry(const void *a, const void *b) {
    const facet_file_entry_t *fa = (const facet_file_entry_t *)a;
    const facet_file_entry_t *fb = (const facet_file_entry_t *)b;
    return facet_slice_cmp(fa->rel_path, fb->rel_path);
}

facet_status_t facet_fs_discover(const char *input_dir,
                           const facet_config_t *config,
                           facet_arena_t *arena,
                           facet_tree_t *tree,
                           facet_err_t *err) {
    if (input_dir == NULL || input_dir[0] == '\0' || arena == NULL || tree == NULL) {
        facet_err_set(err, FACET_ERR_USAGE, "invalid arguments to facet_fs_discover");
        return FACET_ERR_USAGE;
    }
    facet_tree_init(tree);

    char *real_in = realpath(input_dir, NULL);
    if (real_in == NULL) {
        facet_err_set(err, FACET_ERR_IO, "cannot resolve input directory '%s': %s",
                   input_dir, strerror(errno));
        return FACET_ERR_IO;
    }

    int root_fd = open(real_in, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root_fd < 0) {
        int saved_errno = errno;
        free(real_in);
        facet_err_set(err, FACET_ERR_IO, "cannot open input directory '%s': %s",
                   input_dir, strerror(saved_errno));
        return FACET_ERR_IO;
    }

    struct stat root_st;
    if (fstat(root_fd, &root_st) != 0) {
        int saved_errno = errno;
        close(root_fd);
        free(real_in);
        facet_err_set(err, FACET_ERR_IO, "fstat on input directory '%s' failed: %s",
                   input_dir, strerror(saved_errno));
        return FACET_ERR_IO;
    }

    char *arena_real = facet_arena_strdup(arena, real_in);
    free(real_in);
    if (arena_real == NULL) {
        close(root_fd);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory storing input root path");
        return FACET_ERR_NOMEM;
    }

    facet_walk_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.config = config;
    ctx.arena = arena;
    ctx.input_real_path = arena_real;

    facet_status_t st = facet_walk_dir(&ctx, root_fd, "", 0, err);
    if (st != FACET_OK) {
        arrfree(ctx.dirs);
        arrfree(ctx.files);
        close(root_fd);
        return st;
    }

    size_t dir_count = arrlenu(ctx.dirs);
    size_t file_count = arrlenu(ctx.files);

    if (dir_count > 1) {
        qsort(ctx.dirs, dir_count, sizeof(facet_dir_entry_t), facet_cmp_dir_entry);
    }
    if (file_count > 1) {
        qsort(ctx.files, file_count, sizeof(facet_file_entry_t), facet_cmp_file_entry);
    }

    if (dir_count > 0) {
        size_t bytes = 0;
        if (!facet_mul_size(dir_count, sizeof(facet_dir_entry_t), &bytes)) {
            arrfree(ctx.dirs);
            arrfree(ctx.files);
            close(root_fd);
            facet_err_set(err, FACET_ERR_OVERFLOW, "directory list overflow");
            return FACET_ERR_OVERFLOW;
        }
        tree->dirs = facet_arena_memdup(arena, ctx.dirs, bytes);
        if (tree->dirs == NULL) {
            arrfree(ctx.dirs);
            arrfree(ctx.files);
            close(root_fd);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory copying directory list");
            return FACET_ERR_NOMEM;
        }
        tree->dir_count = dir_count;
    }

    if (file_count > 0) {
        size_t bytes = 0;
        if (!facet_mul_size(file_count, sizeof(facet_file_entry_t), &bytes)) {
            arrfree(ctx.dirs);
            arrfree(ctx.files);
            close(root_fd);
            facet_err_set(err, FACET_ERR_OVERFLOW, "file list overflow");
            return FACET_ERR_OVERFLOW;
        }
        tree->files = facet_arena_memdup(arena, ctx.files, bytes);
        if (tree->files == NULL) {
            arrfree(ctx.dirs);
            arrfree(ctx.files);
            close(root_fd);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory copying file list");
            return FACET_ERR_NOMEM;
        }
        tree->file_count = file_count;
    }

    arrfree(ctx.dirs);
    arrfree(ctx.files);

    tree->input_real_path = arena_real;
    tree->input_root_mode = (mode_t)(root_st.st_mode & 07777u);
    tree->input_root_fd = root_fd;
    return FACET_OK;
}

/* -------------------------------------------------------------------------
 * Recursive fd-based directory removal (never follows symlinks)
 * ------------------------------------------------------------------------- */

static void facet_rm_rf_fd(int dirfd, size_t depth) {
    if (dirfd < 0 || depth > FACET_MAX_WALK_DEPTH) {
        return;
    }

    int dup_fd = fcntl(dirfd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        return;
    }
    DIR *d = fdopendir(dup_fd);
    if (d == NULL) {
        close(dup_fd);
        return;
    }

    for (;;) {
        struct dirent *de = readdir(d);
        if (de == NULL) {
            break;
        }
        const char *name = de->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        struct stat st;
        if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            int child_fd = openat(dirfd, name,
                                  O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child_fd < 0 && errno == EACCES &&
                fchmodat(dirfd, name, 0700, AT_SYMLINK_NOFOLLOW) == 0) {
                child_fd = openat(dirfd, name,
                                  O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            }
            if (child_fd >= 0) {
                (void)fchmod(child_fd, 0700);
                facet_rm_rf_fd(child_fd, depth + 1);
                close(child_fd);
            }
            if (unlinkat(dirfd, name, AT_REMOVEDIR) != 0 && errno == EACCES) {
                (void)fchmod(dirfd, 0700);
                (void)unlinkat(dirfd, name, AT_REMOVEDIR);
            }
        } else {
            if (unlinkat(dirfd, name, 0) != 0 && errno == EACCES) {
                (void)fchmod(dirfd, 0700);
                (void)unlinkat(dirfd, name, 0);
            }
        }
    }

    closedir(d);
}

static void facet_rm_rf_path(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && errno == EACCES) {
        (void)chmod(path, 0700);
        fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    if (fd >= 0) {
        (void)fchmod(fd, 0700);
        facet_rm_rf_fd(fd, 0);
        close(fd);
    }
    (void)rmdir(path);
}

/* -------------------------------------------------------------------------
 * mkdir -p helper for staging parent directory
 * ------------------------------------------------------------------------- */

static facet_status_t facet_mkdir_p(const char *path, mode_t mode, facet_err_t *err) {
    if (path == NULL || path[0] == '\0' || strcmp(path, ".") == 0 || strcmp(path, "/") == 0) {
        return FACET_OK;
    }

    struct stat st;
    if (stat(path, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            facet_err_set(err, FACET_ERR_SAFETY, "parent path '%s' exists and is not a directory", path);
            return FACET_ERR_SAFETY;
        }
        return FACET_OK;
    }

    facet_buf_t buf;
    facet_buf_init(&buf);
    if (!facet_trim_trailing_slashes_copy(path, &buf)) {
        facet_buf_free(&buf);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory creating parent directory");
        return FACET_ERR_NOMEM;
    }

    size_t start = facet_root_len((const char *)buf.data);
    for (size_t i = start ? start : 1; i < buf.len; i++) {
        if (buf.data[i] == (uint8_t)'/') {
            buf.data[i] = '\0';
            if (mkdir((const char *)buf.data, mode) != 0 && errno != EEXIST) {
                int saved_errno = errno;
                facet_err_set(err, FACET_ERR_IO, "mkdir('%s') failed: %s",
                           (const char *)buf.data, strerror(saved_errno));
                facet_buf_free(&buf);
                return FACET_ERR_IO;
            }
            buf.data[i] = (uint8_t)'/';
        }
    }

    if (mkdir((const char *)buf.data, mode) != 0 && errno != EEXIST) {
        int saved_errno = errno;
        facet_err_set(err, FACET_ERR_IO, "mkdir('%s') failed: %s",
                   (const char *)buf.data, strerror(saved_errno));
        facet_buf_free(&buf);
        return FACET_ERR_IO;
    }

    if (stat((const char *)buf.data, &st) != 0 || !S_ISDIR(st.st_mode)) {
        facet_err_set(err, FACET_ERR_SAFETY, "parent path '%s' is not a directory",
                   (const char *)buf.data);
        facet_buf_free(&buf);
        return FACET_ERR_SAFETY;
    }

    facet_buf_free(&buf);
    return FACET_OK;
}

/* -------------------------------------------------------------------------
 * Atomic --out staging
 * ------------------------------------------------------------------------- */

static void facet_stage_free_fields(facet_stage_t *stage) {
    if (stage->stage_root_fd >= 0) {
        close(stage->stage_root_fd);
        stage->stage_root_fd = -1;
    }
    if (stage->deferred_dir_modes != NULL) {
        for (size_t i = 0; i < stage->deferred_dir_mode_count; i++) {
            free(stage->deferred_dir_modes[i].rel_path);
        }
        free(stage->deferred_dir_modes);
        stage->deferred_dir_modes = NULL;
        stage->deferred_dir_mode_count = 0;
    }
    free(stage->stage_dir);
    free(stage->out_dir);
    free(stage->parent_dir);
    stage->stage_dir = NULL;
    stage->out_dir = NULL;
    stage->parent_dir = NULL;
    stage->active = false;
}

facet_status_t facet_fs_stage_begin(const char *out_dir,
                              const facet_tree_t *tree,
                              facet_stage_t *stage,
                              facet_err_t *err) {
    if (out_dir == NULL || out_dir[0] == '\0' || tree == NULL || stage == NULL) {
        facet_err_set(err, FACET_ERR_USAGE, "invalid arguments to facet_fs_stage_begin");
        return FACET_ERR_USAGE;
    }
    facet_stage_init(stage);

    facet_buf_t out_clean;
    facet_buf_init(&out_clean);
    if (!facet_trim_trailing_slashes_copy(out_dir, &out_clean)) {
        facet_buf_free(&out_clean);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory preparing --out path");
        return FACET_ERR_NOMEM;
    }
    if (facet_root_len((const char *)out_clean.data) == out_clean.len) {
        facet_buf_free(&out_clean);
        facet_err_set(err, FACET_ERR_SAFETY, "--out directory must not be a filesystem root");
        return FACET_ERR_SAFETY;
    }

    /* Fail fast if out_dir exists as a symlink or non-directory */
    struct stat out_lst;
    if (lstat((const char *)out_clean.data, &out_lst) == 0) {
        if (S_ISLNK(out_lst.st_mode)) {
            facet_buf_free(&out_clean);
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' must not be a symlink", out_dir);
            return FACET_ERR_SAFETY;
        }
        if (!S_ISDIR(out_lst.st_mode)) {
            facet_buf_free(&out_clean);
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' exists and is not a directory", out_dir);
            return FACET_ERR_SAFETY;
        }
    } else if (errno != ENOENT) {
        int saved_errno = errno;
        facet_buf_free(&out_clean);
        facet_err_set(err, FACET_ERR_IO, "cannot inspect --out path '%s': %s",
                   out_dir, strerror(saved_errno));
        return FACET_ERR_IO;
    }

    const char *out_str = (const char *)out_clean.data;
    const char *last_slash = strrchr(out_str, '/');
    char *parent = facet_parent_copy(out_str, last_slash);
    char *out_copy = facet_strdup_heap(out_str);
    facet_buf_free(&out_clean);

    if (parent == NULL || out_copy == NULL) {
        free(parent);
        free(out_copy);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory allocating staging paths");
        return FACET_ERR_NOMEM;
    }

    facet_status_t st = facet_mkdir_p(parent, 0755, err);
    if (st != FACET_OK) {
        free(parent);
        free(out_copy);
        return st;
    }

    facet_buf_t tmpl;
    facet_buf_init(&tmpl);
    bool ok = facet_buf_append_cstr(&tmpl, parent);
    if (ok && (tmpl.len == 0 || tmpl.data[tmpl.len - 1] != (uint8_t)'/')) {
        ok = facet_buf_append_byte(&tmpl, (uint8_t)'/');
    }
    if (ok) {
        ok = facet_buf_append_cstr(&tmpl, ".facet-stage-XXXXXX") && facet_buf_append_nul(&tmpl);
    }
    if (!ok) {
        facet_buf_free(&tmpl);
        free(parent);
        free(out_copy);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory creating staging template");
        return FACET_ERR_NOMEM;
    }

    char *created = mkdtemp((char *)tmpl.data);
    if (created == NULL) {
        int saved_errno = errno;
        facet_err_set(err, FACET_ERR_IO, "mkdtemp in '%s' failed: %s",
                   parent, strerror(saved_errno));
        facet_buf_free(&tmpl);
        free(parent);
        free(out_copy);
        return FACET_ERR_IO;
    }

    char *stage_dir = facet_strdup_heap(created);
    if (stage_dir == NULL) {
        facet_rm_rf_path(created);
        facet_buf_free(&tmpl);
        free(parent);
        free(out_copy);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory storing staging path");
        return FACET_ERR_NOMEM;
    }
    facet_buf_free(&tmpl);

    int stage_fd = open(stage_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (stage_fd < 0) {
        int saved_errno = errno;
        facet_err_set(err, FACET_ERR_IO, "cannot open staging directory '%s': %s",
                   stage_dir, strerror(saved_errno));
        facet_rm_rf_path(stage_dir);
        free(stage_dir);
        free(parent);
        free(out_copy);
        return FACET_ERR_IO;
    }

    stage->stage_dir = stage_dir;
    stage->out_dir = out_copy;
    stage->parent_dir = parent;
    stage->root_mode = tree->input_root_mode;
    stage->stage_root_fd = stage_fd;
    stage->active = true;

    /* Pre-create all discovered directories so workers have zero mkdir races. */
    facet_stage_dir_mode_t *deferred = NULL;
    for (size_t i = 0; i < tree->dir_count; i++) {
        const facet_dir_entry_t *d = &tree->dirs[i];
        int parent_fd = -1;
        const char *base = NULL;
        bool close_parent = false;

        st = facet_fs_open_parent_at(stage->stage_root_fd,
                                  (const char *)d->rel_path.ptr,
                                  &parent_fd, &base, &close_parent, err);
        if (st != FACET_OK) {
            for (size_t k = 0; k < arrlenu(deferred); k++) {
                free(deferred[k].rel_path);
            }
            arrfree(deferred);
            facet_fs_stage_abort(stage);
            return st;
        }

        mode_t work_mode = (mode_t)((d->mode | 0700u) & 07777u);
        int rc = mkdirat(parent_fd, base, work_mode);
        const char *operation = "mkdirat";
        if (rc == 0) {
            operation = "fchmodat";
            rc = fchmodat(parent_fd, base, work_mode, 0);
        }
        int saved_errno = errno;
        if (close_parent) {
            close(parent_fd);
        }
        if (rc != 0) {
            for (size_t k = 0; k < arrlenu(deferred); k++) {
                free(deferred[k].rel_path);
            }
            arrfree(deferred);
            facet_err_set(err, FACET_ERR_IO, "%s('%s') in staging failed: %s", operation,
                       (const char *)d->rel_path.ptr, strerror(saved_errno));
            facet_fs_stage_abort(stage);
            return FACET_ERR_IO;
        }

        if (work_mode != d->mode) {
            char *rel_dup = facet_strdup_heap((const char *)d->rel_path.ptr);
            if (rel_dup == NULL) {
                for (size_t k = 0; k < arrlenu(deferred); k++) {
                    free(deferred[k].rel_path);
                }
                arrfree(deferred);
                facet_err_set(err, FACET_ERR_NOMEM, "out of memory recording deferred dir mode");
                facet_fs_stage_abort(stage);
                return FACET_ERR_NOMEM;
            }
            facet_stage_dir_mode_t dm = {rel_dup, d->mode};
            arrput(deferred, dm);
        }
    }

    size_t def_count = arrlenu(deferred);
    if (def_count > 0) {
        size_t bytes = 0;
        if (!facet_mul_size(def_count, sizeof(facet_stage_dir_mode_t), &bytes)) {
            for (size_t k = 0; k < def_count; k++) {
                free(deferred[k].rel_path);
            }
            arrfree(deferred);
            facet_err_set(err, FACET_ERR_OVERFLOW, "deferred dir mode overflow");
            facet_fs_stage_abort(stage);
            return FACET_ERR_OVERFLOW;
        }
        stage->deferred_dir_modes = malloc(bytes);
        if (stage->deferred_dir_modes == NULL) {
            for (size_t k = 0; k < def_count; k++) {
                free(deferred[k].rel_path);
            }
            arrfree(deferred);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory storing deferred dir modes");
            facet_fs_stage_abort(stage);
            return FACET_ERR_NOMEM;
        }
        memcpy(stage->deferred_dir_modes, deferred, bytes);
        stage->deferred_dir_mode_count = def_count;
    }
    arrfree(deferred);

    return FACET_OK;
}

facet_status_t facet_fs_stage_commit(facet_stage_t *stage, facet_err_t *err) {
    if (stage == NULL || !stage->active || stage->stage_dir == NULL || stage->out_dir == NULL) {
        facet_err_set(err, FACET_ERR_INTERNAL, "facet_fs_stage_commit called on inactive stage");
        return FACET_ERR_INTERNAL;
    }

    /* Apply any restrictive directory permissions bottom-up before rename. */
    for (size_t i = stage->deferred_dir_mode_count; i > 0; i--) {
        const facet_stage_dir_mode_t *dm = &stage->deferred_dir_modes[i - 1];
        int parent_fd = -1;
        const char *base = NULL;
        bool close_parent = false;
        facet_status_t st = facet_fs_open_parent_at(stage->stage_root_fd, dm->rel_path,
                                              &parent_fd, &base, &close_parent, err);
        if (st != FACET_OK) {
            facet_fs_stage_abort(stage);
            return st;
        }
        int rc = fchmodat(parent_fd, base, dm->mode, 0);
        int saved_errno = errno;
        if (close_parent) {
            close(parent_fd);
        }
        if (rc != 0) {
            facet_err_set(err, FACET_ERR_IO, "fchmodat('%s') failed: %s",
                       dm->rel_path, strerror(saved_errno));
            facet_fs_stage_abort(stage);
            return FACET_ERR_IO;
        }
    }

    if (stage->stage_root_fd >= 0) {
        (void)fchmod(stage->stage_root_fd, stage->root_mode);
        close(stage->stage_root_fd);
        stage->stage_root_fd = -1;
    }

    struct stat out_lst;
    bool out_exists = false;
    if (lstat(stage->out_dir, &out_lst) == 0) {
        if (S_ISLNK(out_lst.st_mode)) {
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' must not be a symlink",
                       stage->out_dir);
            facet_fs_stage_abort(stage);
            return FACET_ERR_SAFETY;
        }
        if (!S_ISDIR(out_lst.st_mode)) {
            facet_err_set(err, FACET_ERR_SAFETY, "--out path '%s' exists and is not a directory",
                       stage->out_dir);
            facet_fs_stage_abort(stage);
            return FACET_ERR_SAFETY;
        }
        out_exists = true;
    } else if (errno != ENOENT) {
        facet_err_set(err, FACET_ERR_IO, "cannot inspect --out path '%s': %s",
                   stage->out_dir, strerror(errno));
        facet_fs_stage_abort(stage);
        return FACET_ERR_IO;
    }

    if (!out_exists) {
        if (rename(stage->stage_dir, stage->out_dir) == 0) {
            facet_stage_free_fields(stage);
            return FACET_OK;
        }
        if (errno != EEXIST && errno != ENOTEMPTY) {
            facet_err_set(err, FACET_ERR_IO, "cannot promote staging directory to '%s': %s",
                       stage->out_dir, strerror(errno));
            facet_fs_stage_abort(stage);
            return FACET_ERR_IO;
        }
    }

    /* Existing --out directory: swap via sibling backup directory. */
    facet_buf_t backup_tmpl;
    facet_buf_init(&backup_tmpl);
    bool ok = facet_buf_append_cstr(&backup_tmpl, stage->parent_dir);
    if (ok && (backup_tmpl.len == 0 || backup_tmpl.data[backup_tmpl.len - 1] != (uint8_t)'/')) {
        ok = facet_buf_append_byte(&backup_tmpl, (uint8_t)'/');
    }
    if (ok) {
        ok = facet_buf_append_cstr(&backup_tmpl, ".facet-old-XXXXXX") &&
             facet_buf_append_nul(&backup_tmpl);
    }
    if (!ok) {
        facet_buf_free(&backup_tmpl);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory creating backup directory path");
        facet_fs_stage_abort(stage);
        return FACET_ERR_NOMEM;
    }

    char *backup_dir = mkdtemp((char *)backup_tmpl.data);
    if (backup_dir == NULL) {
        int saved_errno = errno;
        facet_buf_free(&backup_tmpl);
        facet_err_set(err, FACET_ERR_IO, "mkdtemp for backup swap failed: %s",
                   strerror(saved_errno));
        facet_fs_stage_abort(stage);
        return FACET_ERR_IO;
    }

    /* Replace empty backup_dir with existing out_dir. */
#ifdef _WIN32
    /* Windows cannot rename over even an empty directory. MoveFileEx does not
     * replace a competing entry if one appears after we release this name. */
    if (rmdir(backup_dir) != 0 || rename(stage->out_dir, backup_dir) != 0) {
        /* The reserved directory may already be gone; do not remove a
         * competing entry which caused the no-replace move to fail. */
#else
    if (rename(stage->out_dir, backup_dir) != 0) {
#endif
        int saved_errno = errno;
#ifndef _WIN32
        (void)rmdir(backup_dir);
#endif
        facet_buf_free(&backup_tmpl);
        facet_err_set(err, FACET_ERR_IO, "cannot move existing --out '%s' aside: %s",
                   stage->out_dir, strerror(saved_errno));
        facet_fs_stage_abort(stage);
        return FACET_ERR_IO;
    }

    if (rename(stage->stage_dir, stage->out_dir) != 0) {
        int saved_errno = errno;
        /* Restore previous out_dir best-effort. */
        (void)rename(backup_dir, stage->out_dir);
        facet_buf_free(&backup_tmpl);
        facet_err_set(err, FACET_ERR_IO, "cannot promote staging directory to '%s': %s",
                   stage->out_dir, strerror(saved_errno));
        facet_fs_stage_abort(stage);
        return FACET_ERR_IO;
    }

    facet_rm_rf_path(backup_dir);
    facet_buf_free(&backup_tmpl);
    facet_stage_free_fields(stage);
    return FACET_OK;
}

void facet_fs_stage_abort(facet_stage_t *stage) {
    if (stage == NULL) {
        return;
    }
    if (stage->stage_root_fd >= 0) {
        close(stage->stage_root_fd);
        stage->stage_root_fd = -1;
    }
    if (stage->active && stage->stage_dir != NULL) {
        facet_rm_rf_path(stage->stage_dir);
    }
    facet_stage_free_fields(stage);
}

/* -------------------------------------------------------------------------
 * Low-level I/O helpers
 * ------------------------------------------------------------------------- */

static facet_status_t facet_write_all_fd(int fd,
                                   const uint8_t *data,
                                   size_t len,
                                   const char *label,
                                   facet_err_t *err) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            facet_err_set(err, FACET_ERR_IO, "write('%s') failed: %s", label, strerror(errno));
            return FACET_ERR_IO;
        }
        if (n == 0) {
            facet_err_set(err, FACET_ERR_IO, "write('%s') returned 0 bytes", label);
            return FACET_ERR_IO;
        }
        off += (size_t)n;
    }
    return FACET_OK;
}

static facet_status_t facet_copy_fd_contents(int src_fd,
                                       int dst_fd,
                                       const char *label,
                                       facet_err_t *err) {
#if defined(__linux__)
    for (;;) {
        ssize_t n = copy_file_range(src_fd, NULL, dst_fd, NULL, (size_t)(64 * 1024 * 1024), 0);
        if (n == 0) {
            return FACET_OK;
        }
        if (n > 0) {
            continue;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == ENOSYS || errno == EXDEV || errno == EINVAL || errno == EOPNOTSUPP) {
            break; /* Portable read/write fallback below */
        }
        facet_err_set(err, FACET_ERR_IO, "copy_file_range('%s') failed: %s",
                   label, strerror(errno));
        return FACET_ERR_IO;
    }
#endif

    uint8_t buf[FACET_COPY_BUF_SIZE];
    for (;;) {
        ssize_t n = read(src_fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            facet_err_set(err, FACET_ERR_IO, "read('%s') failed: %s", label, strerror(errno));
            return FACET_ERR_IO;
        }
        if (n == 0) {
            return FACET_OK;
        }
        facet_status_t st = facet_write_all_fd(dst_fd, buf, (size_t)n, label, err);
        if (st != FACET_OK) {
            return st;
        }
    }
}

static int facet_open_unique_tmp_at(int dirfd,
                                 char *name_buf,
                                 size_t name_cap,
                                 facet_err_t *err) {
    unsigned long pid = (unsigned long)getpid();
    for (int attempt = 0; attempt < 256; attempt++) {
        uint64_t seq = facet_atomic_fetch_add_explicit(&g_tmp_seq, 1, memory_order_relaxed);
        int n = snprintf(name_buf, name_cap, ".facet-tmp-%lu-%llu",
                         pid, (unsigned long long)seq);
        if (n < 0 || (size_t)n >= name_cap) {
            facet_err_set(err, FACET_ERR_INTERNAL, "temp filename buffer overflow");
            return -1;
        }
        int fd = openat(dirfd, name_buf,
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                        (mode_t)0600);
        if (fd >= 0) {
            return fd;
        }
        if (errno != EEXIST) {
            facet_err_set(err, FACET_ERR_IO, "cannot create temp file '%s': %s",
                       name_buf, strerror(errno));
            return -1;
        }
    }
    facet_err_set(err, FACET_ERR_IO, "exhausted temp filename attempts");
    return -1;
}

/* -------------------------------------------------------------------------
 * Per-file fd-relative operations
 * ------------------------------------------------------------------------- */

facet_status_t facet_fs_read_file_at(int root_fd,
                               const char *rel_path,
                               facet_buf_t *out,
                               facet_err_t *err) {
    if (out == NULL) {
        facet_err_set(err, FACET_ERR_USAGE, "output buffer is NULL");
        return FACET_ERR_USAGE;
    }

    int parent_fd = -1;
    const char *base = NULL;
    bool close_parent = false;
    facet_status_t st = facet_fs_open_parent_at(root_fd, rel_path,
                                          &parent_fd, &base, &close_parent, err);
    if (st != FACET_OK) {
        return st;
    }

    int fd = openat(parent_fd, base, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    int saved_errno = errno;
    if (close_parent) {
        close(parent_fd);
    }
    if (fd < 0) {
        int code = (saved_errno == ELOOP) ? FACET_ERR_SAFETY : FACET_ERR_IO;
        facet_err_set(err, code, "openat('%s') failed: %s",
                   rel_path, strerror(saved_errno));
        return (facet_status_t)code;
    }

    struct stat f_st;
    if (fstat(fd, &f_st) != 0) {
        saved_errno = errno;
        close(fd);
        facet_err_set(err, FACET_ERR_IO, "fstat('%s') failed: %s",
                   rel_path, strerror(saved_errno));
        return FACET_ERR_IO;
    }
    if (!S_ISREG(f_st.st_mode)) {
        close(fd);
        facet_err_set(err, FACET_ERR_SAFETY, "'%s' is not a regular file", rel_path);
        return FACET_ERR_SAFETY;
    }

    facet_buf_reset(out);
    if (f_st.st_size > 0) {
        if ((uintmax_t)f_st.st_size > (uintmax_t)FACET_MAX_FILE_BYTES) {
            close(fd);
            facet_err_set(err, FACET_ERR_OVERFLOW, "file '%s' exceeds maximum size", rel_path);
            return FACET_ERR_OVERFLOW;
        }
        if (!facet_buf_reserve(out, (size_t)f_st.st_size)) {
            close(fd);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory reading '%s'", rel_path);
            return FACET_ERR_NOMEM;
        }
    }

    for (;;) {
        size_t chunk = FACET_COPY_BUF_SIZE;
        if (!facet_buf_reserve(out, chunk)) {
            close(fd);
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory growing buffer for '%s'", rel_path);
            return FACET_ERR_NOMEM;
        }
        ssize_t n = read(fd, out->data + out->len, chunk);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            saved_errno = errno;
            close(fd);
            facet_err_set(err, FACET_ERR_IO, "read('%s') failed: %s",
                       rel_path, strerror(saved_errno));
            return FACET_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        out->len += (size_t)n;
    }

    close(fd);
    return FACET_OK;
}

facet_status_t facet_fs_write_file_at(int root_fd,
                                const char *rel_path,
                                facet_slice_t data,
                                mode_t mode,
                                facet_err_t *err) {
    int parent_fd = -1;
    const char *base = NULL;
    bool close_parent = false;
    facet_status_t st = facet_fs_open_parent_at(root_fd, rel_path,
                                          &parent_fd, &base, &close_parent, err);
    if (st != FACET_OK) {
        return st;
    }

    int fd = openat(parent_fd, base,
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    (mode_t)0600);
    if (fd < 0) {
        int saved_errno = errno;
        if (close_parent) {
            close(parent_fd);
        }
        int code = (saved_errno == ELOOP) ? FACET_ERR_SAFETY : FACET_ERR_IO;
        facet_err_set(err, code, "cannot create '%s': %s", rel_path, strerror(saved_errno));
        return (facet_status_t)code;
    }

    st = facet_write_all_fd(fd, data.ptr, data.len, rel_path, err);
    if (st == FACET_OK) {
        if (fchmod(fd, (mode_t)(mode & 07777u)) != 0) {
            facet_err_set(err, FACET_ERR_IO, "fchmod('%s') failed: %s",
                       rel_path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    if (close(fd) != 0 && st == FACET_OK) {
        facet_err_set(err, FACET_ERR_IO, "close('%s') failed: %s", rel_path, strerror(errno));
        st = FACET_ERR_IO;
    }

    if (st != FACET_OK) {
        (void)unlinkat(parent_fd, base, 0);
    }
    if (close_parent) {
        close(parent_fd);
    }
    return st;
}

facet_status_t facet_fs_mirror_file(int src_root_fd,
                              const char *src_real_root,
                              int dst_root_fd,
                              const char *rel_path,
                              mode_t mode,
                              facet_link_mode_t link_mode,
                              facet_err_t *err) {
    int dst_parent_fd = -1;
    const char *dst_base = NULL;
    bool close_dst_parent = false;
    facet_status_t st = facet_fs_open_parent_at(dst_root_fd, rel_path,
                                          &dst_parent_fd, &dst_base, &close_dst_parent, err);
    if (st != FACET_OK) {
        return st;
    }

    if (link_mode == FACET_LINK_SYMLINK) {
        if (src_real_root == NULL || src_real_root[0] == '\0') {
            if (close_dst_parent) {
                close(dst_parent_fd);
            }
            facet_err_set(err, FACET_ERR_USAGE, "src_real_root required for symlink mode");
            return FACET_ERR_USAGE;
        }
        facet_buf_t target;
        facet_buf_init(&target);
        bool ok = facet_buf_append_cstr(&target, src_real_root);
        if (ok && (target.len == 0 || target.data[target.len - 1] != (uint8_t)'/')) {
            ok = facet_buf_append_byte(&target, (uint8_t)'/');
        }
        if (ok) {
            ok = facet_buf_append_cstr(&target, rel_path) && facet_buf_append_nul(&target);
        }
        if (!ok) {
            facet_buf_free(&target);
            if (close_dst_parent) {
                close(dst_parent_fd);
            }
            facet_err_set(err, FACET_ERR_NOMEM, "out of memory building symlink target");
            return FACET_ERR_NOMEM;
        }
        int rc = symlinkat((const char *)target.data, dst_parent_fd, dst_base);
        int saved_errno = errno;
        facet_buf_free(&target);
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        if (rc != 0) {
            facet_err_set(err, FACET_ERR_IO, "symlinkat('%s') failed: %s",
                       rel_path, strerror(saved_errno));
            return FACET_ERR_IO;
        }
        return FACET_OK;
    }

    int src_parent_fd = -1;
    const char *src_base = NULL;
    bool close_src_parent = false;
    st = facet_fs_open_parent_at(src_root_fd, rel_path,
                              &src_parent_fd, &src_base, &close_src_parent, err);
    if (st != FACET_OK) {
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        return st;
    }

    if (link_mode == FACET_LINK_HARDLINK) {
        int rc = linkat(src_parent_fd, src_base, dst_parent_fd, dst_base, 0);
        int saved_errno = errno;
        if (close_src_parent) {
            close(src_parent_fd);
        }
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        if (rc != 0) {
            facet_err_set(err, FACET_ERR_IO, "linkat('%s') failed: %s",
                       rel_path, strerror(saved_errno));
            return FACET_ERR_IO;
        }
        return FACET_OK;
    }

    /* FACET_LINK_COPY */
    int src_fd = openat(src_parent_fd, src_base, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    int saved_errno = errno;
    if (close_src_parent) {
        close(src_parent_fd);
    }
    if (src_fd < 0) {
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        int code = (saved_errno == ELOOP) ? FACET_ERR_SAFETY : FACET_ERR_IO;
        facet_err_set(err, code, "openat('%s') failed: %s",
                   rel_path, strerror(saved_errno));
        return (facet_status_t)code;
    }

    struct stat src_st;
    if (fstat(src_fd, &src_st) != 0 || !S_ISREG(src_st.st_mode)) {
        close(src_fd);
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        facet_err_set(err, FACET_ERR_SAFETY, "source '%s' is not a regular file", rel_path);
        return FACET_ERR_SAFETY;
    }

    int dst_fd = openat(dst_parent_fd, dst_base,
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                        (mode_t)0600);
    if (dst_fd < 0) {
        saved_errno = errno;
        close(src_fd);
        if (close_dst_parent) {
            close(dst_parent_fd);
        }
        int code = (saved_errno == ELOOP) ? FACET_ERR_SAFETY : FACET_ERR_IO;
        facet_err_set(err, code, "cannot create '%s': %s", rel_path, strerror(saved_errno));
        return (facet_status_t)code;
    }

    st = facet_copy_fd_contents(src_fd, dst_fd, rel_path, err);
    if (st == FACET_OK) {
        if (fchmod(dst_fd, (mode_t)(mode & 07777u)) != 0) {
            facet_err_set(err, FACET_ERR_IO, "fchmod('%s') failed: %s",
                       rel_path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    close(src_fd);
    if (close(dst_fd) != 0 && st == FACET_OK) {
        facet_err_set(err, FACET_ERR_IO, "close('%s') failed: %s", rel_path, strerror(errno));
        st = FACET_ERR_IO;
    }

    if (st != FACET_OK) {
        (void)unlinkat(dst_parent_fd, dst_base, 0);
    }
    if (close_dst_parent) {
        close(dst_parent_fd);
    }
    return st;
}

facet_status_t facet_fs_mirror_symlink(int dst_root_fd,
                                 const char *rel_path,
                                 const char *target,
                                 bool directory_symlink,
                                 facet_err_t *err) {
    if (target == NULL || target[0] == '\0') {
        facet_err_set(err, FACET_ERR_SAFETY, "empty symlink target for '%s'",
                   rel_path != NULL ? rel_path : "");
        return FACET_ERR_SAFETY;
    }

    int dst_parent_fd = -1;
    const char *dst_base = NULL;
    bool close_dst_parent = false;
    facet_status_t st = facet_fs_open_parent_at(dst_root_fd, rel_path,
                                          &dst_parent_fd, &dst_base, &close_dst_parent, err);
    if (st != FACET_OK) {
        return st;
    }

#ifdef _WIN32
    int rc = win_symlinkat(target, dst_parent_fd, dst_base, directory_symlink);
#else
    (void)directory_symlink;
    int rc = symlinkat(target, dst_parent_fd, dst_base);
#endif
    int saved_errno = errno;
    if (close_dst_parent) {
        close(dst_parent_fd);
    }
    if (rc != 0) {
        facet_err_set(err, FACET_ERR_IO, "symlinkat('%s') failed: %s",
                   rel_path, strerror(saved_errno));
        return FACET_ERR_IO;
    }
    return FACET_OK;
}

facet_status_t facet_fs_rewrite_in_place(int root_fd,
                                   const char *rel_path,
                                   facet_slice_t data,
                                   mode_t mode,
                                   facet_err_t *err) {
    int parent_fd = -1;
    const char *base = NULL;
    bool close_parent = false;
    facet_status_t st = facet_fs_open_parent_at(root_fd, rel_path,
                                          &parent_fd, &base, &close_parent, err);
    if (st != FACET_OK) {
        return st;
    }

    /* Verify target is still a regular file, not replaced by a symlink. */
    struct stat cur_st;
    if (fstatat(parent_fd, base, &cur_st, AT_SYMLINK_NOFOLLOW) != 0) {
        int saved_errno = errno;
        if (close_parent) {
            close(parent_fd);
        }
        facet_err_set(err, FACET_ERR_IO, "fstatat('%s') failed: %s",
                   rel_path, strerror(saved_errno));
        return FACET_ERR_IO;
    }
    if (!S_ISREG(cur_st.st_mode)) {
        if (close_parent) {
            close(parent_fd);
        }
        facet_err_set(err, FACET_ERR_SAFETY, "refusing to overwrite non-regular file '%s'", rel_path);
        return FACET_ERR_SAFETY;
    }

    char tmp_name[128];
    int tmp_fd = facet_open_unique_tmp_at(parent_fd, tmp_name, sizeof(tmp_name), err);
    if (tmp_fd < 0) {
        if (close_parent) {
            close(parent_fd);
        }
        return (err != NULL && err->code != FACET_OK) ? (facet_status_t)err->code : FACET_ERR_IO;
    }

    st = facet_write_all_fd(tmp_fd, data.ptr, data.len, rel_path, err);
    if (st == FACET_OK) {
        if (fchmod(tmp_fd, (mode_t)(mode & 07777u)) != 0) {
            facet_err_set(err, FACET_ERR_IO, "fchmod('%s') failed: %s",
                       rel_path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    if (close(tmp_fd) != 0 && st == FACET_OK) {
        facet_err_set(err, FACET_ERR_IO, "close('%s') failed: %s", rel_path, strerror(errno));
        st = FACET_ERR_IO;
    }

    if (st == FACET_OK) {
        if (renameat(parent_fd, tmp_name, parent_fd, base) != 0) {
            facet_err_set(err, FACET_ERR_IO, "renameat('%s') failed: %s",
                       rel_path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    if (st != FACET_OK) {
        (void)unlinkat(parent_fd, tmp_name, 0);
    }
    if (close_parent) {
        close(parent_fd);
    }
    return st;
}

/* -------------------------------------------------------------------------
 * Atomic single-file writer (e.g. --manifest-out)
 * ------------------------------------------------------------------------- */

static facet_status_t facet_write_atomic_path(const char *path,
                                    facet_slice_t data,
                                    mode_t mode,
                                    facet_err_t *err) {
    if (path == NULL || path[0] == '\0') {
        facet_err_set(err, FACET_ERR_USAGE, "output file path must not be empty");
        return FACET_ERR_USAGE;
    }
    size_t plen = strlen(path);
    if (path[plen - 1] == '/') {
        facet_err_set(err, FACET_ERR_SAFETY, "output file path '%s' must not be a directory", path);
        return FACET_ERR_SAFETY;
    }

    struct stat lst;
    if (lstat(path, &lst) == 0) {
        if (S_ISLNK(lst.st_mode)) {
            facet_err_set(err, FACET_ERR_SAFETY, "output file path '%s' must not be a symlink", path);
            return FACET_ERR_SAFETY;
        }
        if (S_ISDIR(lst.st_mode)) {
            facet_err_set(err, FACET_ERR_SAFETY, "output file path '%s' is a directory", path);
            return FACET_ERR_SAFETY;
        }
    } else if (errno != ENOENT) {
        facet_err_set(err, FACET_ERR_IO, "cannot inspect output file '%s': %s",
                   path, strerror(errno));
        return FACET_ERR_IO;
    }

    const char *last_slash = strrchr(path, '/');
    const char *base = (last_slash != NULL) ? (last_slash + 1) : path;
    if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        facet_err_set(err, FACET_ERR_SAFETY, "invalid output filename '%s'", path);
        return FACET_ERR_SAFETY;
    }

    char *parent = facet_parent_copy(path, last_slash);
    if (parent == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory resolving parent directory");
        return FACET_ERR_NOMEM;
    }

    int dir_fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int saved_errno = errno;
    free(parent);
    if (dir_fd < 0) {
        facet_err_set(err, FACET_ERR_IO, "cannot open parent directory for '%s': %s",
                   path, strerror(saved_errno));
        return FACET_ERR_IO;
    }

    char tmp_name[128];
    int tmp_fd = facet_open_unique_tmp_at(dir_fd, tmp_name, sizeof(tmp_name), err);
    if (tmp_fd < 0) {
        close(dir_fd);
        return (err != NULL && err->code != FACET_OK) ? (facet_status_t)err->code : FACET_ERR_IO;
    }

    facet_status_t st = facet_write_all_fd(tmp_fd, data.ptr, data.len, path, err);
    if (st == FACET_OK) {
        if (fchmod(tmp_fd, (mode_t)(mode & 07777u)) != 0) {
            facet_err_set(err, FACET_ERR_IO, "fchmod('%s') failed: %s", path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    if (close(tmp_fd) != 0 && st == FACET_OK) {
        facet_err_set(err, FACET_ERR_IO, "close('%s') failed: %s", path, strerror(errno));
        st = FACET_ERR_IO;
    }

    if (st == FACET_OK) {
        if (renameat(dir_fd, tmp_name, dir_fd, base) != 0) {
            facet_err_set(err, FACET_ERR_IO, "renameat('%s') failed: %s", path, strerror(errno));
            st = FACET_ERR_IO;
        }
    }

    if (st != FACET_OK) {
        (void)unlinkat(dir_fd, tmp_name, 0);
    }
    close(dir_fd);
    return st;
}

facet_status_t facet_fs_write_atomic_file(const char *path, facet_slice_t data,
                                          mode_t mode, facet_err_t *err) {
#ifdef _WIN32
    if (path && *path) {
        char *full = win_fullpath(path);
        if (!full) {
            facet_err_set(err, FACET_ERR_IO, "cannot resolve output filename '%s': %s", path, strerror(errno));
            return FACET_ERR_IO;
        }
        facet_status_t st = facet_write_atomic_path(full, data, mode, err);
        free(full);
        return st;
    }
#endif
    return facet_write_atomic_path(path, data, mode, err);
}
