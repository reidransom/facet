#include "arena.h"

#include "utest.h"

#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Checked arithmetic tests
 * ------------------------------------------------------------------------- */

UTEST(checked_math, add_size_normal_and_overflow) {
    size_t out = 0;
    ASSERT_TRUE(facet_add_size(0, 0, &out));
    ASSERT_EQ(out, (size_t)0);

    ASSERT_TRUE(facet_add_size(123, 456, &out));
    ASSERT_EQ(out, (size_t)579);

    ASSERT_TRUE(facet_add_size(SIZE_MAX - 10, 10, &out));
    ASSERT_EQ(out, SIZE_MAX);

    out = 42;
    ASSERT_FALSE(facet_add_size(SIZE_MAX, 1, &out));
    ASSERT_EQ(out, (size_t)42); /* unchanged on overflow */

    ASSERT_FALSE(facet_add_size(SIZE_MAX - 5, 6, &out));
    ASSERT_FALSE(facet_add_size(SIZE_MAX, SIZE_MAX, NULL));
    ASSERT_TRUE(facet_add_size(1, 2, NULL));
}

UTEST(checked_math, mul_size_normal_and_overflow) {
    size_t out = 0;
    ASSERT_TRUE(facet_mul_size(0, SIZE_MAX, &out));
    ASSERT_EQ(out, (size_t)0);

    ASSERT_TRUE(facet_mul_size(1024, 64, &out));
    ASSERT_EQ(out, (size_t)65536);

    out = 99;
    ASSERT_FALSE(facet_mul_size(SIZE_MAX, 2, &out));
    ASSERT_EQ(out, (size_t)99); /* unchanged on overflow */

    ASSERT_FALSE(facet_mul_size((SIZE_MAX / 2) + 1, 2, &out));
    ASSERT_FALSE(facet_mul_size(SIZE_MAX, SIZE_MAX, NULL));
    ASSERT_TRUE(facet_mul_size(7, 8, NULL));
}

/* -------------------------------------------------------------------------
 * facet_slice_t tests
 * ------------------------------------------------------------------------- */

UTEST(slice, eq_cmp_and_empty) {
    facet_slice_t empty_null = facet_slice_from_cstr(NULL);
    facet_slice_t empty_str = facet_slice_from_cstr("");
    ASSERT_EQ(empty_null.len, (size_t)0);
    ASSERT_EQ(empty_str.len, (size_t)0);
    ASSERT_TRUE(facet_slice_eq(empty_null, empty_str));
    ASSERT_EQ(facet_slice_cmp(empty_null, empty_str), 0);

    facet_slice_t a = facet_slice_from_cstr("abc");
    facet_slice_t b = facet_slice_from_cstr("abc");
    facet_slice_t c = facet_slice_from_cstr("abcd");
    facet_slice_t d = facet_slice_from_cstr("abd");

    ASSERT_TRUE(facet_slice_eq(a, b));
    ASSERT_FALSE(facet_slice_eq(a, c));
    ASSERT_EQ(facet_slice_cmp(a, b), 0);
    ASSERT_TRUE(facet_slice_cmp(a, c) < 0);
    ASSERT_TRUE(facet_slice_cmp(c, a) > 0);
    ASSERT_TRUE(facet_slice_cmp(c, d) < 0);
    ASSERT_TRUE(facet_slice_cmp(d, c) > 0);
}

UTEST(slice, binary_with_embedded_nuls) {
    const uint8_t raw1[] = {'a', 0x00, 'b', 0xFF};
    const uint8_t raw2[] = {'a', 0x00, 'c', 0x01};
    const uint8_t raw3[] = {'a', 0x00, 'b', 0xFF};

    facet_slice_t s1 = facet_slice_from_bytes(raw1, sizeof(raw1));
    facet_slice_t s2 = facet_slice_from_bytes(raw2, sizeof(raw2));
    facet_slice_t s3 = facet_slice_from_bytes(raw3, sizeof(raw3));

    ASSERT_TRUE(facet_slice_eq(s1, s3));
    ASSERT_FALSE(facet_slice_eq(s1, s2));
    ASSERT_TRUE(facet_slice_cmp(s1, s2) < 0);
    ASSERT_TRUE(facet_slice_cmp(s2, s1) > 0);

    /* Unsigned byte ordering: 0xFF > 0x7F */
    const uint8_t hi[] = {0xFF};
    const uint8_t lo[] = {0x7F};
    ASSERT_TRUE(facet_slice_cmp(facet_slice_from_bytes(hi, 1), facet_slice_from_bytes(lo, 1)) > 0);
}

UTEST(slice, prefix_and_suffix) {
    facet_slice_t path = facet_slice_from_cstr("/assets-rev/app.css");
    ASSERT_TRUE(facet_slice_starts_with(path, facet_slice_from_cstr("")));
    ASSERT_TRUE(facet_slice_starts_with(path, facet_slice_from_cstr("/assets-rev/")));
    ASSERT_TRUE(facet_slice_starts_with(path, path));
    ASSERT_FALSE(facet_slice_starts_with(path, facet_slice_from_cstr("/assets/")));
    ASSERT_FALSE(facet_slice_starts_with(path, facet_slice_from_cstr("/assets-rev/app.css.map")));

    ASSERT_TRUE(facet_slice_ends_with(path, facet_slice_from_cstr("")));
    ASSERT_TRUE(facet_slice_ends_with(path, facet_slice_from_cstr(".css")));
    ASSERT_TRUE(facet_slice_ends_with(path, path));
    ASSERT_FALSE(facet_slice_ends_with(path, facet_slice_from_cstr(".js")));
    ASSERT_FALSE(facet_slice_ends_with(path, facet_slice_from_cstr("x/assets-rev/app.css")));
}

UTEST(slice, ascii_case_insensitive) {
    facet_slice_t a = facet_slice_from_cstr("Assets/Hero-IMG_01.WebP");
    facet_slice_t b = facet_slice_from_cstr("assets/hero-img_01.webp");
    facet_slice_t c = facet_slice_from_cstr("ASSETS/HERO-IMG_02.WEBP");

    ASSERT_TRUE(facet_slice_ieq_ascii(a, b));
    ASSERT_FALSE(facet_slice_ieq_ascii(a, c));
    ASSERT_EQ(facet_slice_icmp_ascii(a, b), 0);
    ASSERT_TRUE(facet_slice_icmp_ascii(a, c) < 0);
    ASSERT_TRUE(facet_slice_icmp_ascii(c, a) > 0);

    /* Non-ASCII bytes remain untouched (ASCII-only folding). */
    const uint8_t u1[] = {'a', 0xC3, 0x89}; /* a + UTF-8 U+00C9 */
    const uint8_t u2[] = {'A', 0xC3, 0xA9}; /* A + UTF-8 U+00E9 */
    ASSERT_FALSE(facet_slice_ieq_ascii(facet_slice_from_bytes(u1, sizeof(u1)),
                                    facet_slice_from_bytes(u2, sizeof(u2))));

    /* Embedded NULs with case-insensitive comparison. */
    const uint8_t n1[] = {'A', 0x00, 'Z'};
    const uint8_t n2[] = {'a', 0x00, 'z'};
    ASSERT_TRUE(facet_slice_ieq_ascii(facet_slice_from_bytes(n1, sizeof(n1)),
                                   facet_slice_from_bytes(n2, sizeof(n2))));
}

/* -------------------------------------------------------------------------
 * facet_buf_t tests
 * ------------------------------------------------------------------------- */

UTEST(buf, growth_and_embedded_nuls) {
    facet_buf_t buf;
    facet_buf_init(&buf);
    ASSERT_TRUE(buf.data == NULL);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);

    const uint8_t payload[] = {'h', 'i', 0x00, 'b', 'y', 'e', 0x00, 0xFF};
    ASSERT_TRUE(facet_buf_append(&buf, payload, sizeof(payload)));
    ASSERT_EQ(buf.len, sizeof(payload));
    ASSERT_TRUE(buf.cap >= sizeof(payload));
    ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&buf),
                            facet_slice_from_bytes(payload, sizeof(payload))));

    ASSERT_TRUE(facet_buf_append_byte(&buf, 0x00));
    ASSERT_TRUE(facet_buf_append_cstr(&buf, "tail"));
    ASSERT_EQ(buf.len, sizeof(payload) + 1 + 4);

    /* Grow across multiple doublings. */
    for (int i = 0; i < 200; i++) {
        ASSERT_TRUE(facet_buf_append_slice(&buf, facet_slice_from_cstr("0123456789abcdef")));
    }
    ASSERT_EQ(buf.len, sizeof(payload) + 1 + 4 + (size_t)(200 * 16));

    /* facet_buf_append_nul writes trailing '\0' without changing buf.len. */
    size_t len_before_nul = buf.len;
    ASSERT_TRUE(facet_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, len_before_nul);
    ASSERT_EQ(buf.data[buf.len], (uint8_t)'\0');

    facet_buf_free(&buf);
    ASSERT_TRUE(buf.data == NULL);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);
    facet_buf_free(&buf); /* double-free safe */
}

UTEST(buf, reset_and_reuse) {
    facet_buf_t buf;
    facet_buf_init(&buf);

    ASSERT_TRUE(facet_buf_append_cstr(&buf, "first payload with some length"));
    size_t cap_after_first = buf.cap;
    ASSERT_TRUE(cap_after_first >= buf.len);

    facet_buf_reset(&buf);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, cap_after_first);

    ASSERT_TRUE(facet_buf_append_cstr(&buf, "second"));
    ASSERT_TRUE(facet_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, (size_t)6);
    ASSERT_STREQ((const char *)buf.data, "second");
    ASSERT_EQ(buf.cap, cap_after_first);

    /* NUL-terminating an empty buffer yields valid empty C string. */
    facet_buf_free(&buf);
    ASSERT_TRUE(facet_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_TRUE(buf.data != NULL);
    ASSERT_STREQ((const char *)buf.data, "");

    facet_buf_free(&buf);
}

UTEST(buf, overflow_and_invalid_args) {
    facet_buf_t buf;
    facet_buf_init(&buf);

    ASSERT_FALSE(facet_buf_reserve(&buf, SIZE_MAX));
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);

    ASSERT_TRUE(facet_buf_append_cstr(&buf, "abc"));
    size_t old_len = buf.len;
    size_t old_cap = buf.cap;

    ASSERT_FALSE(facet_buf_reserve(&buf, SIZE_MAX));
    ASSERT_FALSE(facet_buf_reserve(&buf, SIZE_MAX - 1));
    ASSERT_FALSE(facet_buf_append(&buf, "x", SIZE_MAX));
    ASSERT_FALSE(facet_buf_append(&buf, NULL, 5));
    ASSERT_FALSE(facet_buf_append_cstr(&buf, NULL));
    ASSERT_TRUE(facet_buf_append(&buf, NULL, 0)); /* zero-length append is a no-op */

    /* Buffer state must remain intact after rejected calls. */
    ASSERT_EQ(buf.len, old_len);
    ASSERT_EQ(buf.cap, old_cap);
    ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&buf), facet_slice_from_cstr("abc")));

    facet_buf_free(&buf);
}

/* -------------------------------------------------------------------------
 * facet_arena_t tests
 * ------------------------------------------------------------------------- */

UTEST(arena, alignment_and_zero_byte_allocs) {
    facet_arena_t arena;
    facet_arena_init(&arena, 256);

    const size_t align = _Alignof(max_align_t);
    size_t sizes[] = {1, 3, 7, 0, 13, 0, 1, 31, 64, 5};
    void *ptrs[sizeof(sizes) / sizeof(sizes[0])];

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        ptrs[i] = facet_arena_alloc(&arena, sizes[i]);
        ASSERT_TRUE(ptrs[i] != NULL);
        ASSERT_EQ(((uintptr_t)ptrs[i]) % align, (uintptr_t)0);
        if (sizes[i] > 0) {
            memset(ptrs[i], (int)(0xA0 + i), sizes[i]);
        }
    }

    /* Zero-byte allocations yield distinct non-NULL pointers. */
    ASSERT_TRUE(ptrs[3] != ptrs[5]);

    /* Verify earlier writes were not clobbered. */
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        if (sizes[i] > 0) {
            const uint8_t *bytes = (const uint8_t *)ptrs[i];
            for (size_t j = 0; j < sizes[i]; j++) {
                ASSERT_EQ(bytes[j], (uint8_t)(0xA0 + i));
            }
        }
    }

    facet_arena_destroy(&arena);
    facet_arena_destroy(&arena); /* double-destroy safe */
}

UTEST(arena, multi_block_and_oversized_allocs) {
    facet_arena_t arena;
    facet_arena_init(&arena, 128);

    /* Allocate enough small objects to force multiple blocks. */
    char *items[32];
    for (size_t i = 0; i < 32; i++) {
        items[i] = facet_arena_alloc(&arena, 40);
        ASSERT_TRUE(items[i] != NULL);
        memset(items[i], (int)('A' + (i % 26)), 40);
    }

    /* Oversized allocation (> default_block_size) must succeed and be aligned. */
    uint8_t *big = facet_arena_alloc(&arena, 4096);
    ASSERT_TRUE(big != NULL);
    ASSERT_EQ(((uintptr_t)big) % _Alignof(max_align_t), (uintptr_t)0);
    memset(big, 0x5A, 4096);

    /* Subsequent small allocations keep working. */
    char *after = facet_arena_strdup(&arena, "after-oversized");
    ASSERT_TRUE(after != NULL);
    ASSERT_STREQ(after, "after-oversized");

    /* Verify all blocks retained their contents. */
    for (size_t i = 0; i < 32; i++) {
        for (size_t j = 0; j < 40; j++) {
            ASSERT_EQ(items[i][j], (char)('A' + (i % 26)));
        }
    }
    for (size_t j = 0; j < 4096; j++) {
        ASSERT_EQ(big[j], (uint8_t)0x5A);
    }

    /* Count chained blocks: must be > 2. */
    size_t block_count = 0;
    for (facet_arena_block_t *b = arena.head; b != NULL; b = b->next) {
        block_count++;
    }
    ASSERT_TRUE(block_count > 2);

    facet_arena_destroy(&arena);
}

UTEST(arena, calloc_strdup_strndup_memdup_and_overflow) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0); /* default block size */
    ASSERT_EQ(arena.default_block_size, FACET_ARENA_DEFAULT_BLOCK_SIZE);

    uint64_t *zeros = facet_arena_calloc(&arena, 16, sizeof(uint64_t));
    ASSERT_TRUE(zeros != NULL);
    for (size_t i = 0; i < 16; i++) {
        ASSERT_EQ(zeros[i], (uint64_t)0);
    }

    char *s = facet_arena_strdup(&arena, "/assets/app.js");
    ASSERT_TRUE(s != NULL);
    ASSERT_STREQ(s, "/assets/app.js");

    const uint8_t bin[] = {'a', 0x00, 'b', 'c'};
    char *sn = facet_arena_strndup(&arena, facet_slice_from_bytes(bin, sizeof(bin)));
    ASSERT_TRUE(sn != NULL);
    ASSERT_EQ(memcmp(sn, bin, sizeof(bin)), 0);
    ASSERT_EQ(sn[sizeof(bin)], '\0');

    uint8_t *md = facet_arena_memdup(&arena, bin, sizeof(bin));
    ASSERT_TRUE(md != NULL);
    ASSERT_EQ(memcmp(md, bin, sizeof(bin)), 0);

    void *md_empty = facet_arena_memdup(&arena, NULL, 0);
    ASSERT_TRUE(md_empty != NULL);

    /* Overflow and NULL argument rejections. */
    ASSERT_TRUE(facet_arena_alloc(&arena, SIZE_MAX) == NULL);
    ASSERT_TRUE(facet_arena_calloc(&arena, SIZE_MAX, 2) == NULL);
    ASSERT_TRUE(facet_arena_strdup(&arena, NULL) == NULL);
    ASSERT_TRUE(facet_arena_strndup(&arena, facet_slice_from_bytes(NULL, 5)) == NULL);
    ASSERT_TRUE(facet_arena_memdup(&arena, NULL, 5) == NULL);
    ASSERT_TRUE(facet_arena_alloc(NULL, 16) == NULL);

    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * facet_err_t tests
 * ------------------------------------------------------------------------- */

UTEST(err, set_clear_null_safety_and_truncation) {
    facet_err_t err;
    facet_err_set(&err, FACET_ERR_CONFIG, "facet.toml:%d:%d: key '%s': unknown key", 12, 4, "foo.bar");
    ASSERT_EQ(err.code, FACET_ERR_CONFIG);
    ASSERT_STREQ(err.msg, "facet.toml:12:4: key 'foo.bar': unknown key");

    facet_err_clear(&err);
    ASSERT_EQ(err.code, FACET_OK);
    ASSERT_STREQ(err.msg, "");

    /* NULL error pointer and NULL format string must not crash. */
    facet_err_clear(NULL);
    facet_err_set(NULL, FACET_ERR_IO, "ignored %d", 1);
    facet_err_set(&err, FACET_ERR_IO, NULL);
    ASSERT_EQ(err.code, FACET_ERR_IO);
    ASSERT_STREQ(err.msg, "");

    /* Truncation safety for messages > 512 bytes. */
    char long_str[1024];
    memset(long_str, 'X', sizeof(long_str) - 1);
    long_str[sizeof(long_str) - 1] = '\0';

    facet_err_set(&err, FACET_ERR_URL, "prefix:%s:suffix", long_str);
    ASSERT_EQ(err.code, FACET_ERR_URL);
    ASSERT_EQ(err.msg[FACET_ERR_MSG_CAP - 1], '\0');
    ASSERT_EQ(strlen(err.msg), FACET_ERR_MSG_CAP - 1);
    ASSERT_TRUE(strncmp(err.msg, "prefix:XXXX", 11) == 0);
}

UTEST_MAIN()
