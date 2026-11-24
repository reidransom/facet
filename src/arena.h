#ifndef PREMAP_ARENA_H
#define PREMAP_ARENA_H

#include "premap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define PM_PRINTF_LIKE(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define PM_PRINTF_LIKE(fmt_idx, arg_idx)
#endif

#define PM_ARENA_DEFAULT_BLOCK_SIZE ((size_t)65536)
#define PM_ERR_MSG_CAP              ((size_t)512)

/* -------------------------------------------------------------------------
 * Overflow-checked size arithmetic
 * ------------------------------------------------------------------------- */

static inline bool pm_add_size(size_t a, size_t b, size_t *out) {
    size_t tmp = 0;
    if (__builtin_add_overflow(a, b, &tmp)) {
        return false;
    }
    if (out != NULL) {
        *out = tmp;
    }
    return true;
}

static inline bool pm_mul_size(size_t a, size_t b, size_t *out) {
    size_t tmp = 0;
    if (__builtin_mul_overflow(a, b, &tmp)) {
        return false;
    }
    if (out != NULL) {
        *out = tmp;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Non-owning binary-safe byte slice
 * ------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *ptr;
    size_t len;
} pm_slice_t;

pm_slice_t pm_slice_from_cstr(const char *s);
pm_slice_t pm_slice_from_bytes(const void *ptr, size_t len);
bool pm_slice_eq(pm_slice_t a, pm_slice_t b);
int pm_slice_cmp(pm_slice_t a, pm_slice_t b);
bool pm_slice_starts_with(pm_slice_t s, pm_slice_t prefix);
bool pm_slice_ends_with(pm_slice_t s, pm_slice_t suffix);
bool pm_slice_ieq_ascii(pm_slice_t a, pm_slice_t b);
int pm_slice_icmp_ascii(pm_slice_t a, pm_slice_t b);

/* -------------------------------------------------------------------------
 * Owning growable binary-safe byte buffer
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} pm_buf_t;

void pm_buf_init(pm_buf_t *buf);

/*
 * Ensures capacity for at least `additional` bytes beyond `buf->len`.
 * Returns false on overflow or allocation failure, leaving `buf` unchanged.
 */
bool pm_buf_reserve(pm_buf_t *buf, size_t additional);

bool pm_buf_append(pm_buf_t *buf, const void *data, size_t len);
bool pm_buf_append_byte(pm_buf_t *buf, uint8_t byte);
bool pm_buf_append_cstr(pm_buf_t *buf, const char *s);
bool pm_buf_append_slice(pm_buf_t *buf, pm_slice_t s);

/*
 * Reserves at least 1 spare byte past `buf->len` and writes a trailing '\0'
 * without incrementing `buf->len`, keeping `buf->len` binary-safe while
 * allowing `(const char *)buf->data` to be passed to C APIs.
 */
bool pm_buf_append_nul(pm_buf_t *buf);

static inline pm_slice_t pm_buf_as_slice(const pm_buf_t *buf) {
    if (buf == NULL) {
        pm_slice_t empty = {NULL, 0};
        return empty;
    }
    pm_slice_t s = {buf->data, buf->len};
    return s;
}

void pm_buf_reset(pm_buf_t *buf);
void pm_buf_free(pm_buf_t *buf);

/* -------------------------------------------------------------------------
 * Chained-block arena allocator
 * ------------------------------------------------------------------------- */

typedef struct pm_arena_block {
    struct pm_arena_block *next;
    size_t used;
    size_t cap;
    _Alignas(max_align_t) uint8_t data[];
} pm_arena_block_t;

typedef struct {
    pm_arena_block_t *head;
    size_t default_block_size;
} pm_arena_t;

void pm_arena_init(pm_arena_t *arena, size_t default_block_size);
void *pm_arena_alloc(pm_arena_t *arena, size_t size);
void *pm_arena_calloc(pm_arena_t *arena, size_t count, size_t size);
char *pm_arena_strdup(pm_arena_t *arena, const char *s);
char *pm_arena_strndup(pm_arena_t *arena, pm_slice_t s);
void *pm_arena_memdup(pm_arena_t *arena, const void *src, size_t len);
void pm_arena_destroy(pm_arena_t *arena);

/* -------------------------------------------------------------------------
 * Bounded error container
 * ------------------------------------------------------------------------- */

typedef struct {
    int code;
    char msg[PM_ERR_MSG_CAP];
} pm_err_t;

void pm_err_clear(pm_err_t *err);
void pm_err_set(pm_err_t *err, int code, const char *fmt, ...) PM_PRINTF_LIKE(3, 4);

#endif /* PREMAP_ARENA_H */
