#ifndef FACET_ARENA_H
#define FACET_ARENA_H

#include "facet.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define FACET_PRINTF_LIKE(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define FACET_PRINTF_LIKE(fmt_idx, arg_idx)
#endif

#define FACET_ARENA_DEFAULT_BLOCK_SIZE ((size_t)65536)
#define FACET_ERR_MSG_CAP              ((size_t)512)

/* -------------------------------------------------------------------------
 * Overflow-checked size arithmetic
 * ------------------------------------------------------------------------- */

static inline bool facet_add_size(size_t a, size_t b, size_t *out) {
    size_t tmp = 0;
    if (__builtin_add_overflow(a, b, &tmp)) {
        return false;
    }
    if (out != NULL) {
        *out = tmp;
    }
    return true;
}

static inline bool facet_mul_size(size_t a, size_t b, size_t *out) {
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
} facet_slice_t;

facet_slice_t facet_slice_from_cstr(const char *s);
facet_slice_t facet_slice_from_bytes(const void *ptr, size_t len);
bool facet_slice_eq(facet_slice_t a, facet_slice_t b);
int facet_slice_cmp(facet_slice_t a, facet_slice_t b);
bool facet_slice_starts_with(facet_slice_t s, facet_slice_t prefix);
bool facet_slice_ends_with(facet_slice_t s, facet_slice_t suffix);
bool facet_slice_ieq_ascii(facet_slice_t a, facet_slice_t b);
int facet_slice_icmp_ascii(facet_slice_t a, facet_slice_t b);

/* -------------------------------------------------------------------------
 * Owning growable binary-safe byte buffer
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} facet_buf_t;

void facet_buf_init(facet_buf_t *buf);

/*
 * Ensures capacity for at least `additional` bytes beyond `buf->len`.
 * Returns false on overflow or allocation failure, leaving `buf` unchanged.
 */
bool facet_buf_reserve(facet_buf_t *buf, size_t additional);

bool facet_buf_append(facet_buf_t *buf, const void *data, size_t len);
bool facet_buf_append_byte(facet_buf_t *buf, uint8_t byte);
bool facet_buf_append_cstr(facet_buf_t *buf, const char *s);
bool facet_buf_append_slice(facet_buf_t *buf, facet_slice_t s);

/*
 * Reserves at least 1 spare byte past `buf->len` and writes a trailing '\0'
 * without incrementing `buf->len`, keeping `buf->len` binary-safe while
 * allowing `(const char *)buf->data` to be passed to C APIs.
 */
bool facet_buf_append_nul(facet_buf_t *buf);

static inline facet_slice_t facet_buf_as_slice(const facet_buf_t *buf) {
    if (buf == NULL) {
        facet_slice_t empty = {NULL, 0};
        return empty;
    }
    facet_slice_t s = {buf->data, buf->len};
    return s;
}

void facet_buf_reset(facet_buf_t *buf);
void facet_buf_free(facet_buf_t *buf);

/* -------------------------------------------------------------------------
 * Chained-block arena allocator
 * ------------------------------------------------------------------------- */

typedef struct facet_arena_block {
    struct facet_arena_block *next;
    size_t used;
    size_t cap;
    _Alignas(max_align_t) uint8_t data[];
} facet_arena_block_t;

typedef struct {
    facet_arena_block_t *head;
    size_t default_block_size;
} facet_arena_t;

void facet_arena_init(facet_arena_t *arena, size_t default_block_size);
void *facet_arena_alloc(facet_arena_t *arena, size_t size);
void *facet_arena_calloc(facet_arena_t *arena, size_t count, size_t size);
char *facet_arena_strdup(facet_arena_t *arena, const char *s);
char *facet_arena_strndup(facet_arena_t *arena, facet_slice_t s);
void *facet_arena_memdup(facet_arena_t *arena, const void *src, size_t len);
void facet_arena_destroy(facet_arena_t *arena);

/* -------------------------------------------------------------------------
 * Bounded error container
 * ------------------------------------------------------------------------- */

typedef struct {
    int code;
    char msg[FACET_ERR_MSG_CAP];
} facet_err_t;

void facet_err_clear(facet_err_t *err);
void facet_err_set(facet_err_t *err, int code, const char *fmt, ...) FACET_PRINTF_LIKE(3, 4);

#endif /* FACET_ARENA_H */
