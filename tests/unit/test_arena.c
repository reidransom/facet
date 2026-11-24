#include "arena.h"

#include "utest.h"

#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Checked arithmetic tests
 * ------------------------------------------------------------------------- */

UTEST(checked_math, add_size_normal_and_overflow) {
    size_t out = 0;
    ASSERT_TRUE(pm_add_size(0, 0, &out));
    ASSERT_EQ(out, (size_t)0);

    ASSERT_TRUE(pm_add_size(123, 456, &out));
    ASSERT_EQ(out, (size_t)579);

    ASSERT_TRUE(pm_add_size(SIZE_MAX - 10, 10, &out));
    ASSERT_EQ(out, SIZE_MAX);

    out = 42;
    ASSERT_FALSE(pm_add_size(SIZE_MAX, 1, &out));
    ASSERT_EQ(out, (size_t)42); /* unchanged on overflow */

    ASSERT_FALSE(pm_add_size(SIZE_MAX - 5, 6, &out));
    ASSERT_FALSE(pm_add_size(SIZE_MAX, SIZE_MAX, NULL));
    ASSERT_TRUE(pm_add_size(1, 2, NULL));
}

UTEST(checked_math, mul_size_normal_and_overflow) {
    size_t out = 0;
    ASSERT_TRUE(pm_mul_size(0, SIZE_MAX, &out));
    ASSERT_EQ(out, (size_t)0);

    ASSERT_TRUE(pm_mul_size(1024, 64, &out));
    ASSERT_EQ(out, (size_t)65536);

    out = 99;
    ASSERT_FALSE(pm_mul_size(SIZE_MAX, 2, &out));
    ASSERT_EQ(out, (size_t)99); /* unchanged on overflow */

    ASSERT_FALSE(pm_mul_size((SIZE_MAX / 2) + 1, 2, &out));
    ASSERT_FALSE(pm_mul_size(SIZE_MAX, SIZE_MAX, NULL));
    ASSERT_TRUE(pm_mul_size(7, 8, NULL));
}

/* -------------------------------------------------------------------------
 * pm_slice_t tests
 * ------------------------------------------------------------------------- */

UTEST(slice, eq_cmp_and_empty) {
    pm_slice_t empty_null = pm_slice_from_cstr(NULL);
    pm_slice_t empty_str = pm_slice_from_cstr("");
    ASSERT_EQ(empty_null.len, (size_t)0);
    ASSERT_EQ(empty_str.len, (size_t)0);
    ASSERT_TRUE(pm_slice_eq(empty_null, empty_str));
    ASSERT_EQ(pm_slice_cmp(empty_null, empty_str), 0);

    pm_slice_t a = pm_slice_from_cstr("abc");
    pm_slice_t b = pm_slice_from_cstr("abc");
    pm_slice_t c = pm_slice_from_cstr("abcd");
    pm_slice_t d = pm_slice_from_cstr("abd");

    ASSERT_TRUE(pm_slice_eq(a, b));
    ASSERT_FALSE(pm_slice_eq(a, c));
    ASSERT_EQ(pm_slice_cmp(a, b), 0);
    ASSERT_TRUE(pm_slice_cmp(a, c) < 0);
    ASSERT_TRUE(pm_slice_cmp(c, a) > 0);
    ASSERT_TRUE(pm_slice_cmp(c, d) < 0);
    ASSERT_TRUE(pm_slice_cmp(d, c) > 0);
}

UTEST(slice, binary_with_embedded_nuls) {
    const uint8_t raw1[] = {'a', 0x00, 'b', 0xFF};
    const uint8_t raw2[] = {'a', 0x00, 'c', 0x01};
    const uint8_t raw3[] = {'a', 0x00, 'b', 0xFF};

    pm_slice_t s1 = pm_slice_from_bytes(raw1, sizeof(raw1));
    pm_slice_t s2 = pm_slice_from_bytes(raw2, sizeof(raw2));
    pm_slice_t s3 = pm_slice_from_bytes(raw3, sizeof(raw3));

    ASSERT_TRUE(pm_slice_eq(s1, s3));
    ASSERT_FALSE(pm_slice_eq(s1, s2));
    ASSERT_TRUE(pm_slice_cmp(s1, s2) < 0);
    ASSERT_TRUE(pm_slice_cmp(s2, s1) > 0);

    /* Unsigned byte ordering: 0xFF > 0x7F */
    const uint8_t hi[] = {0xFF};
    const uint8_t lo[] = {0x7F};
    ASSERT_TRUE(pm_slice_cmp(pm_slice_from_bytes(hi, 1), pm_slice_from_bytes(lo, 1)) > 0);
}

UTEST(slice, prefix_and_suffix) {
    pm_slice_t path = pm_slice_from_cstr("/assets-rev/app.css");
    ASSERT_TRUE(pm_slice_starts_with(path, pm_slice_from_cstr("")));
    ASSERT_TRUE(pm_slice_starts_with(path, pm_slice_from_cstr("/assets-rev/")));
    ASSERT_TRUE(pm_slice_starts_with(path, path));
    ASSERT_FALSE(pm_slice_starts_with(path, pm_slice_from_cstr("/assets/")));
    ASSERT_FALSE(pm_slice_starts_with(path, pm_slice_from_cstr("/assets-rev/app.css.map")));

    ASSERT_TRUE(pm_slice_ends_with(path, pm_slice_from_cstr("")));
    ASSERT_TRUE(pm_slice_ends_with(path, pm_slice_from_cstr(".css")));
    ASSERT_TRUE(pm_slice_ends_with(path, path));
    ASSERT_FALSE(pm_slice_ends_with(path, pm_slice_from_cstr(".js")));
    ASSERT_FALSE(pm_slice_ends_with(path, pm_slice_from_cstr("x/assets-rev/app.css")));
}

UTEST(slice, ascii_case_insensitive) {
    pm_slice_t a = pm_slice_from_cstr("Assets/Hero-IMG_01.WebP");
    pm_slice_t b = pm_slice_from_cstr("assets/hero-img_01.webp");
    pm_slice_t c = pm_slice_from_cstr("ASSETS/HERO-IMG_02.WEBP");

    ASSERT_TRUE(pm_slice_ieq_ascii(a, b));
    ASSERT_FALSE(pm_slice_ieq_ascii(a, c));
    ASSERT_EQ(pm_slice_icmp_ascii(a, b), 0);
    ASSERT_TRUE(pm_slice_icmp_ascii(a, c) < 0);
    ASSERT_TRUE(pm_slice_icmp_ascii(c, a) > 0);

    /* Non-ASCII bytes remain untouched (ASCII-only folding). */
    const uint8_t u1[] = {'a', 0xC3, 0x89}; /* a + UTF-8 U+00C9 */
    const uint8_t u2[] = {'A', 0xC3, 0xA9}; /* A + UTF-8 U+00E9 */
    ASSERT_FALSE(pm_slice_ieq_ascii(pm_slice_from_bytes(u1, sizeof(u1)),
                                    pm_slice_from_bytes(u2, sizeof(u2))));

    /* Embedded NULs with case-insensitive comparison. */
    const uint8_t n1[] = {'A', 0x00, 'Z'};
    const uint8_t n2[] = {'a', 0x00, 'z'};
    ASSERT_TRUE(pm_slice_ieq_ascii(pm_slice_from_bytes(n1, sizeof(n1)),
                                   pm_slice_from_bytes(n2, sizeof(n2))));
}

/* -------------------------------------------------------------------------
 * pm_buf_t tests
 * ------------------------------------------------------------------------- */

UTEST(buf, growth_and_embedded_nuls) {
    pm_buf_t buf;
    pm_buf_init(&buf);
    ASSERT_TRUE(buf.data == NULL);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);

    const uint8_t payload[] = {'h', 'i', 0x00, 'b', 'y', 'e', 0x00, 0xFF};
    ASSERT_TRUE(pm_buf_append(&buf, payload, sizeof(payload)));
    ASSERT_EQ(buf.len, sizeof(payload));
    ASSERT_TRUE(buf.cap >= sizeof(payload));
    ASSERT_TRUE(pm_slice_eq(pm_buf_as_slice(&buf),
                            pm_slice_from_bytes(payload, sizeof(payload))));

    ASSERT_TRUE(pm_buf_append_byte(&buf, 0x00));
    ASSERT_TRUE(pm_buf_append_cstr(&buf, "tail"));
    ASSERT_EQ(buf.len, sizeof(payload) + 1 + 4);

    /* Grow across multiple doublings. */
    for (int i = 0; i < 200; i++) {
        ASSERT_TRUE(pm_buf_append_slice(&buf, pm_slice_from_cstr("0123456789abcdef")));
    }
    ASSERT_EQ(buf.len, sizeof(payload) + 1 + 4 + (size_t)(200 * 16));

    /* pm_buf_append_nul writes trailing '\0' without changing buf.len. */
    size_t len_before_nul = buf.len;
    ASSERT_TRUE(pm_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, len_before_nul);
    ASSERT_EQ(buf.data[buf.len], (uint8_t)'\0');

    pm_buf_free(&buf);
    ASSERT_TRUE(buf.data == NULL);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);
    pm_buf_free(&buf); /* double-free safe */
}

UTEST(buf, reset_and_reuse) {
    pm_buf_t buf;
    pm_buf_init(&buf);

    ASSERT_TRUE(pm_buf_append_cstr(&buf, "first payload with some length"));
    size_t cap_after_first = buf.cap;
    ASSERT_TRUE(cap_after_first >= buf.len);

    pm_buf_reset(&buf);
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, cap_after_first);

    ASSERT_TRUE(pm_buf_append_cstr(&buf, "second"));
    ASSERT_TRUE(pm_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, (size_t)6);
    ASSERT_STREQ((const char *)buf.data, "second");
    ASSERT_EQ(buf.cap, cap_after_first);

    /* NUL-terminating an empty buffer yields valid empty C string. */
    pm_buf_free(&buf);
    ASSERT_TRUE(pm_buf_append_nul(&buf));
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_TRUE(buf.data != NULL);
    ASSERT_STREQ((const char *)buf.data, "");

    pm_buf_free(&buf);
}

UTEST(buf, overflow_and_invalid_args) {
    pm_buf_t buf;
    pm_buf_init(&buf);

    ASSERT_FALSE(pm_buf_reserve(&buf, SIZE_MAX));
    ASSERT_EQ(buf.len, (size_t)0);
    ASSERT_EQ(buf.cap, (size_t)0);

    ASSERT_TRUE(pm_buf_append_cstr(&buf, "abc"));
    size_t old_len = buf.len;
    size_t old_cap = buf.cap;

    ASSERT_FALSE(pm_buf_reserve(&buf, SIZE_MAX));
    ASSERT_FALSE(pm_buf_reserve(&buf, SIZE_MAX - 1));
    ASSERT_FALSE(pm_buf_append(&buf, "x", SIZE_MAX));
    ASSERT_FALSE(pm_buf_append(&buf, NULL, 5));
    ASSERT_FALSE(pm_buf_append_cstr(&buf, NULL));
    ASSERT_TRUE(pm_buf_append(&buf, NULL, 0)); /* zero-length append is a no-op */

    /* Buffer state must remain intact after rejected calls. */
    ASSERT_EQ(buf.len, old_len);
    ASSERT_EQ(buf.cap, old_cap);
    ASSERT_TRUE(pm_slice_eq(pm_buf_as_slice(&buf), pm_slice_from_cstr("abc")));

    pm_buf_free(&buf);
}

/* -------------------------------------------------------------------------
 * pm_arena_t tests
 * ------------------------------------------------------------------------- */

UTEST(arena, alignment_and_zero_byte_allocs) {
    pm_arena_t arena;
    pm_arena_init(&arena, 256);

    const size_t align = _Alignof(max_align_t);
    size_t sizes[] = {1, 3, 7, 0, 13, 0, 1, 31, 64, 5};
    void *ptrs[sizeof(sizes) / sizeof(sizes[0])];

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        ptrs[i] = pm_arena_alloc(&arena, sizes[i]);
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

    pm_arena_destroy(&arena);
    pm_arena_destroy(&arena); /* double-destroy safe */
}

UTEST(arena, multi_block_and_oversized_allocs) {
    pm_arena_t arena;
    pm_arena_init(&arena, 128);

    /* Allocate enough small objects to force multiple blocks. */
    char *items[32];
    for (size_t i = 0; i < 32; i++) {
        items[i] = pm_arena_alloc(&arena, 40);
        ASSERT_TRUE(items[i] != NULL);
        memset(items[i], (int)('A' + (i % 26)), 40);
    }

    /* Oversized allocation (> default_block_size) must succeed and be aligned. */
    uint8_t *big = pm_arena_alloc(&arena, 4096);
    ASSERT_TRUE(big != NULL);
    ASSERT_EQ(((uintptr_t)big) % _Alignof(max_align_t), (uintptr_t)0);
    memset(big, 0x5A, 4096);

    /* Subsequent small allocations keep working. */
    char *after = pm_arena_strdup(&arena, "after-oversized");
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
    for (pm_arena_block_t *b = arena.head; b != NULL; b = b->next) {
        block_count++;
    }
    ASSERT_TRUE(block_count > 2);

    pm_arena_destroy(&arena);
}

UTEST(arena, calloc_strdup_strndup_memdup_and_overflow) {
    pm_arena_t arena;
    pm_arena_init(&arena, 0); /* default block size */
    ASSERT_EQ(arena.default_block_size, PM_ARENA_DEFAULT_BLOCK_SIZE);

    uint64_t *zeros = pm_arena_calloc(&arena, 16, sizeof(uint64_t));
    ASSERT_TRUE(zeros != NULL);
    for (size_t i = 0; i < 16; i++) {
        ASSERT_EQ(zeros[i], (uint64_t)0);
    }

    char *s = pm_arena_strdup(&arena, "/assets/app.js");
    ASSERT_TRUE(s != NULL);
    ASSERT_STREQ(s, "/assets/app.js");

    const uint8_t bin[] = {'a', 0x00, 'b', 'c'};
    char *sn = pm_arena_strndup(&arena, pm_slice_from_bytes(bin, sizeof(bin)));
    ASSERT_TRUE(sn != NULL);
    ASSERT_EQ(memcmp(sn, bin, sizeof(bin)), 0);
    ASSERT_EQ(sn[sizeof(bin)], '\0');

    uint8_t *md = pm_arena_memdup(&arena, bin, sizeof(bin));
    ASSERT_TRUE(md != NULL);
    ASSERT_EQ(memcmp(md, bin, sizeof(bin)), 0);

    void *md_empty = pm_arena_memdup(&arena, NULL, 0);
    ASSERT_TRUE(md_empty != NULL);

    /* Overflow and NULL argument rejections. */
    ASSERT_TRUE(pm_arena_alloc(&arena, SIZE_MAX) == NULL);
    ASSERT_TRUE(pm_arena_calloc(&arena, SIZE_MAX, 2) == NULL);
    ASSERT_TRUE(pm_arena_strdup(&arena, NULL) == NULL);
    ASSERT_TRUE(pm_arena_strndup(&arena, pm_slice_from_bytes(NULL, 5)) == NULL);
    ASSERT_TRUE(pm_arena_memdup(&arena, NULL, 5) == NULL);
    ASSERT_TRUE(pm_arena_alloc(NULL, 16) == NULL);

    pm_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * pm_err_t tests
 * ------------------------------------------------------------------------- */

UTEST(err, set_clear_null_safety_and_truncation) {
    pm_err_t err;
    pm_err_set(&err, PM_ERR_CONFIG, "premap.toml:%d:%d: key '%s': unknown key", 12, 4, "foo.bar");
    ASSERT_EQ(err.code, PM_ERR_CONFIG);
    ASSERT_STREQ(err.msg, "premap.toml:12:4: key 'foo.bar': unknown key");

    pm_err_clear(&err);
    ASSERT_EQ(err.code, PM_OK);
    ASSERT_STREQ(err.msg, "");

    /* NULL error pointer and NULL format string must not crash. */
    pm_err_clear(NULL);
    pm_err_set(NULL, PM_ERR_IO, "ignored %d", 1);
    pm_err_set(&err, PM_ERR_IO, NULL);
    ASSERT_EQ(err.code, PM_ERR_IO);
    ASSERT_STREQ(err.msg, "");

    /* Truncation safety for messages > 512 bytes. */
    char long_str[1024];
    memset(long_str, 'X', sizeof(long_str) - 1);
    long_str[sizeof(long_str) - 1] = '\0';

    pm_err_set(&err, PM_ERR_URL, "prefix:%s:suffix", long_str);
    ASSERT_EQ(err.code, PM_ERR_URL);
    ASSERT_EQ(err.msg[PM_ERR_MSG_CAP - 1], '\0');
    ASSERT_EQ(strlen(err.msg), PM_ERR_MSG_CAP - 1);
    ASSERT_TRUE(strncmp(err.msg, "prefix:XXXX", 11) == 0);
}

UTEST_MAIN()
