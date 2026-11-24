#include "arena.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PM_BUF_INITIAL_CAP ((size_t)64)
#define PM_MAX_ALLOC_SIZE  ((size_t)PTRDIFF_MAX)

static inline uint8_t pm_ascii_lower(uint8_t c) {
    if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
        return (uint8_t)(c + ((uint8_t)'a' - (uint8_t)'A'));
    }
    return c;
}

static bool pm_align_up(size_t value, size_t align, size_t *out) {
    size_t mask = align - 1;
    size_t tmp = 0;
    if (!pm_add_size(value, mask, &tmp)) {
        return false;
    }
    *out = tmp & ~mask;
    return true;
}

/* -------------------------------------------------------------------------
 * pm_slice_t
 * ------------------------------------------------------------------------- */

pm_slice_t pm_slice_from_cstr(const char *s) {
    if (s == NULL) {
        pm_slice_t empty = {NULL, 0};
        return empty;
    }
    pm_slice_t slice = {(const uint8_t *)s, strlen(s)};
    return slice;
}

pm_slice_t pm_slice_from_bytes(const void *ptr, size_t len) {
    pm_slice_t slice = {(const uint8_t *)ptr, len};
    return slice;
}

bool pm_slice_eq(pm_slice_t a, pm_slice_t b) {
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0) {
        return true;
    }
    if (a.ptr == NULL || b.ptr == NULL) {
        return false;
    }
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

int pm_slice_cmp(pm_slice_t a, pm_slice_t b) {
    size_t min_len = (a.len < b.len) ? a.len : b.len;
    if (min_len > 0) {
        int cmp = memcmp(a.ptr, b.ptr, min_len);
        if (cmp != 0) {
            return (cmp < 0) ? -1 : 1;
        }
    }
    if (a.len < b.len) {
        return -1;
    }
    if (a.len > b.len) {
        return 1;
    }
    return 0;
}

bool pm_slice_starts_with(pm_slice_t s, pm_slice_t prefix) {
    if (prefix.len > s.len) {
        return false;
    }
    if (prefix.len == 0) {
        return true;
    }
    if (s.ptr == NULL || prefix.ptr == NULL) {
        return false;
    }
    return memcmp(s.ptr, prefix.ptr, prefix.len) == 0;
}

bool pm_slice_ends_with(pm_slice_t s, pm_slice_t suffix) {
    if (suffix.len > s.len) {
        return false;
    }
    if (suffix.len == 0) {
        return true;
    }
    if (s.ptr == NULL || suffix.ptr == NULL) {
        return false;
    }
    return memcmp(s.ptr + (s.len - suffix.len), suffix.ptr, suffix.len) == 0;
}

bool pm_slice_ieq_ascii(pm_slice_t a, pm_slice_t b) {
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0) {
        return true;
    }
    if (a.ptr == NULL || b.ptr == NULL) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        if (pm_ascii_lower(a.ptr[i]) != pm_ascii_lower(b.ptr[i])) {
            return false;
        }
    }
    return true;
}

int pm_slice_icmp_ascii(pm_slice_t a, pm_slice_t b) {
    size_t min_len = (a.len < b.len) ? a.len : b.len;
    for (size_t i = 0; i < min_len; i++) {
        uint8_t ca = pm_ascii_lower(a.ptr[i]);
        uint8_t cb = pm_ascii_lower(b.ptr[i]);
        if (ca != cb) {
            return (ca < cb) ? -1 : 1;
        }
    }
    if (a.len < b.len) {
        return -1;
    }
    if (a.len > b.len) {
        return 1;
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * pm_buf_t
 * ------------------------------------------------------------------------- */

void pm_buf_init(pm_buf_t *buf) {
    if (buf == NULL) {
        return;
    }
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

bool pm_buf_reserve(pm_buf_t *buf, size_t additional) {
    if (buf == NULL) {
        return false;
    }
    size_t needed = 0;
    if (!pm_add_size(buf->len, additional, &needed)) {
        return false;
    }
    if (needed <= buf->cap) {
        return true;
    }
    if (needed > PM_MAX_ALLOC_SIZE) {
        return false;
    }

    size_t new_cap = (buf->cap > 0) ? buf->cap : PM_BUF_INITIAL_CAP;
    while (new_cap < needed) {
        size_t doubled = 0;
        if (!pm_mul_size(new_cap, 2, &doubled) || doubled > PM_MAX_ALLOC_SIZE) {
            new_cap = needed;
            break;
        }
        new_cap = doubled;
    }

    uint8_t *new_data = realloc(buf->data, new_cap);
    if (new_data == NULL) {
        return false;
    }
    buf->data = new_data;
    buf->cap = new_cap;
    return true;
}

bool pm_buf_append(pm_buf_t *buf, const void *data, size_t len) {
    if (buf == NULL) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    if (data == NULL) {
        return false;
    }
    if (!pm_buf_reserve(buf, len)) {
        return false;
    }
    memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    return true;
}

bool pm_buf_append_byte(pm_buf_t *buf, uint8_t byte) {
    if (buf == NULL) {
        return false;
    }
    if (!pm_buf_reserve(buf, 1)) {
        return false;
    }
    buf->data[buf->len] = byte;
    buf->len += 1;
    return true;
}

bool pm_buf_append_cstr(pm_buf_t *buf, const char *s) {
    if (buf == NULL || s == NULL) {
        return false;
    }
    return pm_buf_append(buf, s, strlen(s));
}

bool pm_buf_append_slice(pm_buf_t *buf, pm_slice_t s) {
    return pm_buf_append(buf, s.ptr, s.len);
}

bool pm_buf_append_nul(pm_buf_t *buf) {
    if (buf == NULL) {
        return false;
    }
    if (!pm_buf_reserve(buf, 1)) {
        return false;
    }
    buf->data[buf->len] = '\0';
    return true;
}

void pm_buf_reset(pm_buf_t *buf) {
    if (buf == NULL) {
        return;
    }
    buf->len = 0;
}

void pm_buf_free(pm_buf_t *buf) {
    if (buf == NULL) {
        return;
    }
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

/* -------------------------------------------------------------------------
 * pm_arena_t
 * ------------------------------------------------------------------------- */

static pm_arena_block_t *pm_arena_block_new(size_t cap) {
    size_t total = 0;
    if (!pm_add_size(sizeof(pm_arena_block_t), cap, &total) || total > PM_MAX_ALLOC_SIZE) {
        return NULL;
    }
    pm_arena_block_t *blk = malloc(total);
    if (blk == NULL) {
        return NULL;
    }
    blk->next = NULL;
    blk->used = 0;
    blk->cap = cap;
    return blk;
}

void pm_arena_init(pm_arena_t *arena, size_t default_block_size) {
    if (arena == NULL) {
        return;
    }
    arena->head = NULL;
    arena->default_block_size = (default_block_size > 0)
                                    ? default_block_size
                                    : PM_ARENA_DEFAULT_BLOCK_SIZE;
}

void *pm_arena_alloc(pm_arena_t *arena, size_t size) {
    if (arena == NULL) {
        return NULL;
    }

    const size_t align = _Alignof(max_align_t);
    size_t req = (size == 0) ? 1 : size;
    size_t aligned_req = 0;
    if (!pm_align_up(req, align, &aligned_req) || aligned_req > PM_MAX_ALLOC_SIZE) {
        return NULL;
    }

    if (arena->head != NULL) {
        size_t avail = arena->head->cap - arena->head->used;
        if (aligned_req <= avail) {
            void *ptr = arena->head->data + arena->head->used;
            arena->head->used += aligned_req;
            return ptr;
        }
    }

    size_t default_cap = (arena->default_block_size > 0)
                             ? arena->default_block_size
                             : PM_ARENA_DEFAULT_BLOCK_SIZE;
    bool oversized = (aligned_req > default_cap);
    size_t block_cap = oversized ? aligned_req : default_cap;

    pm_arena_block_t *blk = pm_arena_block_new(block_cap);
    if (blk == NULL) {
        return NULL;
    }

    blk->used = aligned_req;
    if (oversized && arena->head != NULL) {
        /* Preserve remaining space in the active head block. */
        blk->next = arena->head->next;
        arena->head->next = blk;
    } else {
        blk->next = arena->head;
        arena->head = blk;
    }
    return blk->data;
}

void *pm_arena_calloc(pm_arena_t *arena, size_t count, size_t size) {
    size_t total = 0;
    if (!pm_mul_size(count, size, &total)) {
        return NULL;
    }
    void *ptr = pm_arena_alloc(arena, total);
    if (ptr == NULL) {
        return NULL;
    }
    if (total > 0) {
        memset(ptr, 0, total);
    }
    return ptr;
}

char *pm_arena_strdup(pm_arena_t *arena, const char *s) {
    if (arena == NULL || s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    size_t total = 0;
    if (!pm_add_size(len, 1, &total)) {
        return NULL;
    }
    char *copy = pm_arena_alloc(arena, total);
    if (copy == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(copy, s, len);
    }
    copy[len] = '\0';
    return copy;
}

char *pm_arena_strndup(pm_arena_t *arena, pm_slice_t s) {
    if (arena == NULL) {
        return NULL;
    }
    if (s.len > 0 && s.ptr == NULL) {
        return NULL;
    }
    size_t total = 0;
    if (!pm_add_size(s.len, 1, &total)) {
        return NULL;
    }
    char *copy = pm_arena_alloc(arena, total);
    if (copy == NULL) {
        return NULL;
    }
    if (s.len > 0) {
        memcpy(copy, s.ptr, s.len);
    }
    copy[s.len] = '\0';
    return copy;
}

void *pm_arena_memdup(pm_arena_t *arena, const void *src, size_t len) {
    if (arena == NULL) {
        return NULL;
    }
    if (len > 0 && src == NULL) {
        return NULL;
    }
    void *copy = pm_arena_alloc(arena, len);
    if (copy == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(copy, src, len);
    }
    return copy;
}

void pm_arena_destroy(pm_arena_t *arena) {
    if (arena == NULL) {
        return;
    }
    pm_arena_block_t *blk = arena->head;
    while (blk != NULL) {
        pm_arena_block_t *next = blk->next;
        free(blk);
        blk = next;
    }
    arena->head = NULL;
}

/* -------------------------------------------------------------------------
 * pm_err_t
 * ------------------------------------------------------------------------- */

void pm_err_clear(pm_err_t *err) {
    if (err == NULL) {
        return;
    }
    err->code = PM_OK;
    err->msg[0] = '\0';
}

void pm_err_set(pm_err_t *err, int code, const char *fmt, ...) {
    if (err == NULL) {
        return;
    }
    err->code = code;
    if (fmt == NULL) {
        err->msg[0] = '\0';
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(err->msg, sizeof(err->msg), fmt, ap);
    va_end(ap);
    if (n < 0) {
        err->msg[0] = '\0';
    } else {
        err->msg[sizeof(err->msg) - 1] = '\0';
    }
}
