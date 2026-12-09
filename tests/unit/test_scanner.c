#include "scanner.h"

#include "utest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_expected_right_block(uint8_t c) {
    if (c >= 0x80u) {
        return true;
    }
    if ((c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
        (c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
        (c >= (uint8_t)'0' && c <= (uint8_t)'9')) {
        return true;
    }
    return c == (uint8_t)'.' ||
           c == (uint8_t)'_' ||
           c == (uint8_t)'-' ||
           c == (uint8_t)'/' ||
           c == (uint8_t)'~' ||
           c == (uint8_t)'%';
}

static facet_manifest_entry_t make_entry(const char *source_key,
                                      const char *revved_path,
                                      const char *target_url,
                                      bool is_external) {
    facet_manifest_entry_t e;
    e.source_key = facet_slice_from_cstr(source_key);
    e.revved_path = facet_slice_from_cstr(revved_path);
    e.target_url = facet_slice_from_cstr(target_url);
    e.is_external = is_external;
    return e;
}

/* -------------------------------------------------------------------------
 * 1. Exhaustive O(1) boundary classification table verification
 * ------------------------------------------------------------------------- */

UTEST(scanner, boundary_tables_exhaustive) {
    for (int i = 0; i < 256; i++) {
        uint8_t b = (uint8_t)i;
        uint8_t exp_right = is_expected_right_block(b) ? 1u : 0u;
        uint8_t exp_left = (exp_right || b == (uint8_t)':') ? 1u : 0u;
        ASSERT_EQ(FACET_RIGHT_BLOCK[b], exp_right);
        ASSERT_EQ(FACET_LEFT_BLOCK[b], exp_left);
    }

    /* Spot-check key boundary delimiters */
    ASSERT_EQ(FACET_LEFT_BLOCK[(uint8_t)':'], (uint8_t)1u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[(uint8_t)':'], (uint8_t)0u);
    ASSERT_EQ(FACET_LEFT_BLOCK[(uint8_t)'"'], (uint8_t)0u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[(uint8_t)'?'], (uint8_t)0u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[(uint8_t)'#'], (uint8_t)0u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[(uint8_t)','], (uint8_t)0u);
    ASSERT_EQ(FACET_LEFT_BLOCK[(uint8_t)'\0'], (uint8_t)0u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[(uint8_t)'\0'], (uint8_t)0u);
    ASSERT_EQ(FACET_LEFT_BLOCK[0xC3u], (uint8_t)1u);
    ASSERT_EQ(FACET_RIGHT_BLOCK[0xC3u], (uint8_t)1u);
}

/* -------------------------------------------------------------------------
 * 2. Positive boundary-guard matrix
 * ------------------------------------------------------------------------- */

UTEST(scanner, boundary_guard_matrix) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("/assets/app.js"),
         facet_slice_from_cstr("https://cdn.example.com/prod/app.1111.js"), 0},
        {facet_slice_from_cstr("./hero.e15d28a4.webp"),
         facet_slice_from_cstr("https://media.example.com/prod/hero.e15d28a4.webp"), 1},
        {facet_slice_from_cstr("/assets/a.webp"),
         facet_slice_from_cstr("https://media.example.com/prod/a.2222.webp"), 2},
        {facet_slice_from_cstr("/assets/b.webp"),
         facet_slice_from_cstr("https://media.example.com/prod/b.3333.webp"), 3},
        {facet_slice_from_cstr("/assets/\xC3\xA9 100%+#.svg"),
         facet_slice_from_cstr("https://cdn.example.com/prod/%C3%A9%20100%25%2B%23.svg"), 4},
        {facet_slice_from_cstr("/assets/%C3%A9%20100%25%2B%23.svg"),
         facet_slice_from_cstr("https://cdn.example.com/prod/%C3%A9%20100%25%2B%23.svg"), 4},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, sizeof(rules) / sizeof(rules[0]), &arena, &sc, &err), FACET_OK);

    struct {
        const char *input;
        const char *expected;
    } cases[] = {
        /* Double quotes */
        {"<script src=\"/assets/app.js\"></script>",
         "<script src=\"https://cdn.example.com/prod/app.1111.js\"></script>"},
        /* Single quotes */
        {"const u = '/assets/app.js';",
         "const u = 'https://cdn.example.com/prod/app.1111.js';"},
        /* Backticks */
        {"const u = `/assets/app.js`;",
         "const u = `https://cdn.example.com/prod/app.1111.js`;"},
        /* Unquoted CSS url(...) */
        {"background:url(/assets/a.webp);",
         "background:url(https://media.example.com/prod/a.2222.webp);"},
        /* Single-quoted relative CSS url('./hero.e15d28a4.webp') */
        {"background: url('./hero.e15d28a4.webp') no-repeat;",
         "background: url('https://media.example.com/prod/hero.e15d28a4.webp') no-repeat;"},
        /* srcset comma & whitespace lists */
        {"<img srcset=\"/assets/a.webp 1x, /assets/b.webp 2x\">",
         "<img srcset=\"https://media.example.com/prod/a.2222.webp 1x, https://media.example.com/prod/b.3333.webp 2x\">"},
        /* Query string preserved */
        {"href=\"/assets/app.js?v=42&mode=1\"",
         "href=\"https://cdn.example.com/prod/app.1111.js?v=42&mode=1\""},
        /* Fragment preserved */
        {"href=\"/assets/app.js#top\"",
         "href=\"https://cdn.example.com/prod/app.1111.js#top\""},
        /* Query + fragment preserved */
        {"href=\"/assets/app.js?v=1#sec\"",
         "href=\"https://cdn.example.com/prod/app.1111.js?v=1#sec\""},
        /* BOF and EOF */
        {"/assets/app.js",
         "https://cdn.example.com/prod/app.1111.js"},
        /* Space after colon in CSS/JSON */
        {"url: /assets/app.js;",
         "url: https://cdn.example.com/prod/app.1111.js;"},
        /* Literal UTF-8 + special chars */
        {"<img src=\"/assets/\xC3\xA9 100%+#.svg\">",
         "<img src=\"https://cdn.example.com/prod/%C3%A9%20100%25%2B%23.svg\">"},
        /* Percent-encoded UTF-8 + special chars */
        {"<img src=\"/assets/%C3%A9%20100%25%2B%23.svg?q=1\">",
         "<img src=\"https://cdn.example.com/prod/%C3%A9%20100%25%2B%23.svg?q=1\">"},
        /* Delimiters >, }, ], = */
        {"a=/assets/app.js>{/assets/a.webp}[/assets/b.webp]",
         "a=https://cdn.example.com/prod/app.1111.js>{https://media.example.com/prod/a.2222.webp}[https://media.example.com/prod/b.3333.webp]"},
    };

    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool changed = false;
        ASSERT_EQ(facet_scanner_rewrite(sc,
                                     facet_slice_from_cstr(cases[i].input),
                                     &out,
                                     &scratch,
                                     NULL,
                                     0,
                                     &changed,
                                     &err),
                  FACET_OK);
        ASSERT_TRUE_MSG(changed, cases[i].input);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ(cases[i].expected, (const char *)out.data);
    }

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 3. Negative / preserve cases & untouched output fast path
 * ------------------------------------------------------------------------- */

UTEST(scanner, negative_preserve_cases) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("/assets/app.js"),
         facet_slice_from_cstr("https://cdn.example.com/prod/app.1111.js"), 0},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, 1, &arena, &sc, &err), FACET_OK);

    static const char *const untouched_inputs[] = {
        "<script src=\"https://other.com/assets/app.js\"></script>",
        "<script src=\"http://other.com/assets/app.js\"></script>",
        "scheme:/assets/app.js",
        "href=\"/prefix/assets/app.js\"",
        "href=\"/assets/app.js.map\"",
        "href=\"/assets/app.js2\"",
        "href=\"/assets/app.js/extra\"",
        "href=\"/assets/app.js_old\"",
        "href=\"/assets/app.js-v2\"",
        "href=\"/assets/app.js~\"",
        "href=\"/assets/app.js%20\"",
        "href=\"/assets/app.js\xC3\xA9\"",
        "href=\"\xC3\xA9/assets/app.js\"",
        "href=\"x/assets/app.js\"",
        "plain text with no asset paths at all",
        "",
    };

    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);
    FACET_ATOMIC(uint_least8_t) used[1];
    facet_atomic_init(&used[0], 0);

    for (size_t i = 0; i < sizeof(untouched_inputs) / sizeof(untouched_inputs[0]); i++) {
        /* Sentinel bytes in output buffer must remain completely untouched on no-match. */
        facet_buf_reset(&out);
        ASSERT_TRUE(facet_buf_append_cstr(&out, "SENTINEL"));

        bool changed = true;
        ASSERT_EQ(facet_scanner_rewrite(sc,
                                     facet_slice_from_cstr(untouched_inputs[i]),
                                     &out,
                                     &scratch,
                                     used,
                                     1,
                                     &changed,
                                     &err),
                  FACET_OK);
        ASSERT_FALSE_MSG(changed, untouched_inputs[i]);
        ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&out), facet_slice_from_cstr("SENTINEL")));
        ASSERT_EQ(facet_atomic_load(&used[0]), (uint_least8_t)0u);
    }

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 4. Prefix collisions, overlapping matches & leftmost-longest resolution
 * ------------------------------------------------------------------------- */

UTEST(scanner, prefix_collision_and_leftmost_longest) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("/assets/app.css"),
         facet_slice_from_cstr("https://cdn.example.com/app.1111.css"), 0},
        {facet_slice_from_cstr("/assets/app.css.map"),
         facet_slice_from_cstr("https://cdn.example.com/app.1111.css.map"), 1},
        {facet_slice_from_cstr("https://fonts.googleapis.com/css2"),
         facet_slice_from_cstr("https://cdn.example.com/base.css"), 2},
        {facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter"),
         facet_slice_from_cstr("https://cdn.example.com/inter.css"), 3},
        {facet_slice_from_cstr("alpha beta"),
         facet_slice_from_cstr("ALPHA_BETA"), 4},
        {facet_slice_from_cstr("beta gamma"),
         facet_slice_from_cstr("BETA_GAMMA"), 5},
        {facet_slice_from_cstr("alpha"),
         facet_slice_from_cstr("ALPHA"), 6},
        {facet_slice_from_cstr("bar"),
         facet_slice_from_cstr("BAR"), 7},
        {facet_slice_from_cstr("foo bar"),
         facet_slice_from_cstr("FOO_BAR"), 8},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, sizeof(rules) / sizeof(rules[0]), &arena, &sc, &err), FACET_OK);

    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);
    bool changed = false;

    /* Prefix collision: /assets/app.css.map vs /assets/app.css */
    {
        FACET_ATOMIC(uint_least8_t) used[9];
        for (size_t i = 0; i < 9; i++) {
            facet_atomic_init(&used[i], 0);
        }
        const char *in = "a=\"/assets/app.css.map\" b=\"/assets/app.css\"";
        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(in), &out, &scratch,
                                     used, 9, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ("a=\"https://cdn.example.com/app.1111.css.map\" b=\"https://cdn.example.com/app.1111.css\"",
                     (const char *)out.data);
        ASSERT_EQ(facet_atomic_load(&used[0]), (uint_least8_t)1u);
        ASSERT_EQ(facet_atomic_load(&used[1]), (uint_least8_t)1u);
    }

    /* Same-start longest wins when both pass boundaries ('?' is right-delimiter). */
    {
        FACET_ATOMIC(uint_least8_t) used[9];
        for (size_t i = 0; i < 9; i++) {
            facet_atomic_init(&used[i], 0);
        }
        const char *in = "<link href=\"https://fonts.googleapis.com/css2?family=Inter\">";
        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(in), &out, &scratch,
                                     used, 9, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ("<link href=\"https://cdn.example.com/inter.css\">", (const char *)out.data);
        /* Only entry 3 (the emitted longest match) is marked used, NOT shadowed entry 2! */
        ASSERT_EQ(facet_atomic_load(&used[2]), (uint_least8_t)0u);
        ASSERT_EQ(facet_atomic_load(&used[3]), (uint_least8_t)1u);
    }

    /* Overlapping matches at different starts: leftmost wins. */
    {
        const char *in = "\"alpha beta gamma\"";
        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(in), &out, &scratch,
                                     NULL, 0, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ("\"ALPHA_BETA gamma\"", (const char *)out.data);
    }

    /* Longer match fails right boundary ("alpha betax"), shorter prefix ("alpha") succeeds! */
    {
        const char *in = "\"alpha betax\"";
        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(in), &out, &scratch,
                                     NULL, 0, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ("\"ALPHA betax\"", (const char *)out.data);
    }

    /* Longer match fails left boundary ("xfoo bar"), shorter nested suffix ("bar") succeeds! */
    {
        const char *in = "\"xfoo bar\"";
        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(in), &out, &scratch,
                                     NULL, 0, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ("\"xfoo BAR\"", (const char *)out.data);
    }

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 5. Single-pass immunity
 * ------------------------------------------------------------------------- */

UTEST(scanner, single_pass_immunity) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("/assets/app.js"),
         facet_slice_from_cstr("https://cdn.example.com/assets/app.js"), 0},
        {facet_slice_from_cstr("tok_a"),
         facet_slice_from_cstr("tok_b tok_a"), 1},
        {facet_slice_from_cstr("tok_b"),
         facet_slice_from_cstr("tok_c"), 2},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, sizeof(rules) / sizeof(rules[0]), &arena, &sc, &err), FACET_OK);

    facet_buf_t out;
    facet_buf_init(&out);
    bool changed = false;

    /* Replacement contains source token substring: never double-rewritten. */
    ASSERT_EQ(facet_scanner_rewrite(sc,
                                 facet_slice_from_cstr("src=\"/assets/app.js\" tok_a tok_b"),
                                 &out,
                                 NULL, /* also exercises NULL scratch fallback */
                                 NULL,
                                 0,
                                 &changed,
                                 &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_TRUE(facet_buf_append_nul(&out));
    ASSERT_STREQ("src=\"https://cdn.example.com/assets/app.js\" tok_b tok_a tok_c",
                 (const char *)out.data);

    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 6. Binary safety (embedded 0x00 bytes)
 * ------------------------------------------------------------------------- */

UTEST(scanner, binary_safety_embedded_nul) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("/assets/a.js"),
         facet_slice_from_cstr("https://cdn.example.com/a.js"), 0},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, 1, &arena, &sc, &err), FACET_OK);

    const uint8_t input[] = {
        0x00, 0x01, 0x00, '"',
        '/', 'a', 's', 's', 'e', 't', 's', '/', 'a', '.', 'j', 's',
        '"', 0x00, 0x00,
        '/', 'a', 's', 's', 'e', 't', 's', '/', 'a', '.', 'j', 's',
        0x00, 0xFF, 0x00
    };
    const uint8_t expected[] = {
        0x00, 0x01, 0x00, '"',
        'h', 't', 't', 'p', 's', ':', '/', '/', 'c', 'd', 'n', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'c', 'o', 'm', '/', 'a', '.', 'j', 's',
        '"', 0x00, 0x00,
        'h', 't', 't', 'p', 's', ':', '/', '/', 'c', 'd', 'n', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'c', 'o', 'm', '/', 'a', '.', 'j', 's',
        0x00, 0xFF, 0x00
    };

    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);
    bool changed = false;

    ASSERT_EQ(facet_scanner_rewrite(sc,
                                 facet_slice_from_bytes(input, sizeof(input)),
                                 &out,
                                 &scratch,
                                 NULL,
                                 0,
                                 &changed,
                                 &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_EQ(out.len, sizeof(expected));
    ASSERT_EQ(memcmp(out.data, expected, sizeof(expected)), 0);

    /* Zero-match binary buffer with embedded NULs returns changed = false */
    const uint8_t no_match[] = {0x00, 'h', 'i', 0x00, 0x00, 0x7F};
    changed = true;
    ASSERT_EQ(facet_scanner_rewrite(sc,
                                 facet_slice_from_bytes(no_match, sizeof(no_match)),
                                 &out,
                                 &scratch,
                                 NULL,
                                 0,
                                 &changed,
                                 &err),
              FACET_OK);
    ASSERT_FALSE(changed);

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 7. Deduplication, shared manifest owners & empty rules
 * ------------------------------------------------------------------------- */

UTEST(scanner, deduplication_and_empty_rules) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    /* Empty rule set */
    facet_scanner_t *empty_sc = NULL;
    ASSERT_EQ(facet_scanner_compile(NULL, 0, &arena, &empty_sc, &err), FACET_OK);
    ASSERT_TRUE(empty_sc != NULL);

    facet_buf_t out;
    facet_buf_init(&out);
    bool changed = true;
    ASSERT_EQ(facet_scanner_rewrite(empty_sc, facet_slice_from_cstr("/assets/a.js"),
                                 &out, NULL, NULL, 0, &changed, &err),
              FACET_OK);
    ASSERT_FALSE(changed);

    /* Duplicate rules: same replacement merges owners; conflicting keeps first */
    const facet_scan_rule_t rules[] = {
        {facet_slice_from_cstr("./shared.1234.png"),
         facet_slice_from_cstr("https://cdn.example.com/shared.1234.png"), 0},
        {facet_slice_from_cstr("./shared.1234.png"),
         facet_slice_from_cstr("https://cdn.example.com/shared.1234.png"), 1},
        {facet_slice_from_cstr("./conflict.png"),
         facet_slice_from_cstr("https://cdn-a.example.com/conflict.png"), 2},
        {facet_slice_from_cstr("./conflict.png"),
         facet_slice_from_cstr("https://cdn-b.example.com/conflict.png"), 3},
    };

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, 4, &arena, &sc, &err), FACET_OK);

    FACET_ATOMIC(uint_least8_t) used[4];
    for (size_t i = 0; i < 4; i++) {
        facet_atomic_init(&used[i], 0);
    }

    ASSERT_EQ(facet_scanner_rewrite(sc,
                                 facet_slice_from_cstr("url('./shared.1234.png') url('./conflict.png')"),
                                 &out,
                                 NULL,
                                 used,
                                 4,
                                 &changed,
                                 &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_TRUE(facet_buf_append_nul(&out));
    ASSERT_STREQ("url('https://cdn.example.com/shared.1234.png') url('https://cdn-a.example.com/conflict.png')",
                 (const char *)out.data);
    ASSERT_EQ(facet_atomic_load(&used[0]), (uint_least8_t)1u);
    ASSERT_EQ(facet_atomic_load(&used[1]), (uint_least8_t)1u);
    ASSERT_EQ(facet_atomic_load(&used[2]), (uint_least8_t)1u);
    ASSERT_EQ(facet_atomic_load(&used[3]), (uint_least8_t)0u);

    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 8. Site token builder (facet_scanner_compile_site)
 * ------------------------------------------------------------------------- */

UTEST(scanner, compile_site_builder) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    facet_manifest_entry_t entries[4] = {
        make_entry("/assets/css/app.css",
                   "/assets-rev/app.1f81c53a.css",
                   "https://cdn.example.com/prod/app.1f81c53a.css",
                   false),
        make_entry("/assets/img/\xC3\xA9 100%+#.svg",
                   "assets-rev/\xC3\xA9 100%+#.abcd.svg",
                   "https://media.example.com/prod/%C3%A9%20100%25%2B%23.abcd.svg",
                   false),
        make_entry("https://fonts.googleapis.com/css2?family=Inter",
                   "/assets-rev/inter.9999.css",
                   "https://cdn.example.com/prod/inter.9999.css",
                   true),
        make_entry("https://ext.example.net/img/caf\xC3\xA9 logo.png?w=200",
                   "/assets-rev/cafe.7777.png",
                   "https://media.example.com/prod/cafe.7777.png",
                   true),
    };
    facet_manifest_t manifest = {entries, 4};

    facet_scanner_t *sc_no_rev = NULL;
    facet_scanner_t *sc_with_rev = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &sc_no_rev, &err), FACET_OK);
    ASSERT_EQ(facet_scanner_compile_site(&manifest, true, &arena, &sc_with_rev, &err), FACET_OK);

    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);
    bool changed = false;

    /* Without --match-revved: source keys + encoded variants rewrite; revved path untouched */
    const char *html =
        "<link href=\"/assets/css/app.css\">"
        "<img src=\"/assets/%C3%A9%20100%25%2B%23.svg\">"
        "<img src=\"/assets/img/%C3%A9%20100%25%2B%23.svg\">"
        "<link href=\"https://fonts.googleapis.com/css2?family=Inter\">"
        "<img src=\"https://ext.example.net/img/caf%C3%A9%20logo.png?w=200\">"
        "<link href=\"/assets-rev/app.1f81c53a.css\">";

    ASSERT_EQ(facet_scanner_rewrite(sc_no_rev, facet_slice_from_cstr(html), &out, &scratch,
                                 NULL, 0, &changed, &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_TRUE(facet_buf_append_nul(&out));
    ASSERT_STREQ(
        "<link href=\"https://cdn.example.com/prod/app.1f81c53a.css\">"
        "<img src=\"/assets/%C3%A9%20100%25%2B%23.svg\">"
        "<img src=\"https://media.example.com/prod/%C3%A9%20100%25%2B%23.abcd.svg\">"
        "<link href=\"https://cdn.example.com/prod/inter.9999.css\">"
        "<img src=\"https://media.example.com/prod/cafe.7777.png\">"
        "<link href=\"/assets-rev/app.1f81c53a.css\">",
        (const char *)out.data);

    /* With --match-revved: canonical root-relative revved path (literal & encoded) rewrites */
    const char *rev_html =
        "<link href=\"/assets-rev/app.1f81c53a.css\">"
        "<img src=\"/assets-rev/%C3%A9%20100%25%2B%23.abcd.svg\">";
    ASSERT_EQ(facet_scanner_rewrite(sc_with_rev, facet_slice_from_cstr(rev_html), &out, &scratch,
                                 NULL, 0, &changed, &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_TRUE(facet_buf_append_nul(&out));
    ASSERT_STREQ(
        "<link href=\"https://cdn.example.com/prod/app.1f81c53a.css\">"
        "<img src=\"https://media.example.com/prod/%C3%A9%20100%25%2B%23.abcd.svg\">",
        (const char *)out.data);

    /* Empty manifest compiles cleanly */
    facet_manifest_t empty_manifest = {NULL, 0};
    facet_scanner_t *sc_empty = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&empty_manifest, true, &arena, &sc_empty, &err), FACET_OK);
    ASSERT_TRUE(sc_empty != NULL);

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 9. Revved textual asset token builder (flat & nested layouts)
 * ------------------------------------------------------------------------- */

UTEST(scanner, compile_revved_builder_flat_and_nested) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    /* Flat layout: assets-rev/app.1f81c53a.css referencing ./hero.e15d28a4.webp */
    {
        facet_manifest_entry_t entries[3] = {
            make_entry("/assets/css/app.css",
                       "/assets-rev/app.1f81c53a.css",
                       "https://cdn.example.com/prod/app.1f81c53a.css",
                       false),
            make_entry("/assets/images/hero.webp",
                       "/assets-rev/hero.e15d28a4.webp",
                       "https://media.example.com/prod/hero.e15d28a4.webp",
                       false),
            make_entry("/assets/img/\xC3\xA9 100%+#.svg",
                       "/assets-rev/\xC3\xA9 100%+#.abcd.svg",
                       "https://media.example.com/prod/%C3%A9%20100%25%2B%23.abcd.svg",
                       false),
        };
        facet_manifest_t manifest = {entries, 3};

        facet_scanner_t *sc = NULL;
        ASSERT_EQ(facet_scanner_compile_revved(&manifest,
                                            facet_slice_from_cstr("assets-rev"),
                                            facet_slice_from_cstr(""),
                                            &arena,
                                            &sc,
                                            &err),
                  FACET_OK);

        facet_buf_t out;
        facet_buf_init(&out);
        bool changed = false;
        const char *css =
            ".a{background:url(\"./hero.e15d28a4.webp\")}"
            ".b{background:url(\"./%C3%A9%20100%25%2B%23.abcd.svg\")}"
            ".c{background:url(\"/assets-rev/hero.e15d28a4.webp\")}"
            ".d{background:url(\"/assets/images/hero.webp\")}"
            ".e{content:\"hero.e15d28a4.webp\"}"; /* bare filename NOT over-matched */

        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(css), &out, NULL,
                                     NULL, 0, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ(
            ".a{background:url(\"https://media.example.com/prod/hero.e15d28a4.webp\")}"
            ".b{background:url(\"https://media.example.com/prod/%C3%A9%20100%25%2B%23.abcd.svg\")}"
            ".c{background:url(\"https://media.example.com/prod/hero.e15d28a4.webp\")}"
            ".d{background:url(\"https://media.example.com/prod/hero.e15d28a4.webp\")}"
            ".e{content:\"hero.e15d28a4.webp\"}",
            (const char *)out.data);
        facet_buf_free(&out);
    }

    /* Nested layout: assets-rev/css/ referencing sibling img/, same dir, and subdir themes/ */
    {
        facet_manifest_entry_t entries[3] = {
            make_entry("/assets/img/hero.webp",
                       "/assets-rev/img/hero.e15d28a4.webp",
                       "https://media.example.com/prod/img/hero.e15d28a4.webp",
                       false),
            make_entry("/assets/css/font.woff2",
                       "/assets-rev/css/font.1234.woff2",
                       "https://www.example.com/assets-rev/css/font.1234.woff2",
                       false),
            make_entry("/assets/css/themes/dark.css",
                       "/assets-rev/css/themes/dark.5678.css",
                       "https://cdn.example.com/prod/css/themes/dark.5678.css",
                       false),
        };
        facet_manifest_t manifest = {entries, 3};

        facet_scanner_t *sc = NULL;
        ASSERT_EQ(facet_scanner_compile_revved(&manifest,
                                            facet_slice_from_cstr("/assets-rev/"),
                                            facet_slice_from_cstr("css"),
                                            &arena,
                                            &sc,
                                            &err),
                  FACET_OK);

        facet_buf_t out;
        facet_buf_init(&out);
        bool changed = false;
        const char *css =
            "@import \"themes/dark.5678.css\";"
            "@import \"./themes/dark.5678.css\";"
            "src:url('./font.1234.woff2');"
            "background:url('../img/hero.e15d28a4.webp');";

        ASSERT_EQ(facet_scanner_rewrite(sc, facet_slice_from_cstr(css), &out, NULL,
                                     NULL, 0, &changed, &err),
                  FACET_OK);
        ASSERT_TRUE(changed);
        ASSERT_TRUE(facet_buf_append_nul(&out));
        ASSERT_STREQ(
            "@import \"https://cdn.example.com/prod/css/themes/dark.5678.css\";"
            "@import \"https://cdn.example.com/prod/css/themes/dark.5678.css\";"
            "src:url('https://www.example.com/assets-rev/css/font.1234.woff2');"
            "background:url('https://media.example.com/prod/img/hero.e15d28a4.webp');",
            (const char *)out.data);
        facet_buf_free(&out);
    }

    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * 10. Scale sanity test: 5,000 patterns + multi-KB buffer
 * ------------------------------------------------------------------------- */

UTEST(scanner, scale_5000_patterns) {
    const size_t N = 5000u;
    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;

    facet_scan_rule_t *rules = calloc(N, sizeof(*rules));
    ASSERT_TRUE(rules != NULL);

    char tok_buf[64];
    char repl_buf[96];
    for (size_t i = 0; i < N; i++) {
        const char *dir = (i % 3u == 0u) ? "img" : ((i % 3u == 1u) ? "js" : "css");
        const char *ext = (i % 3u == 0u) ? "webp" : ((i % 3u == 1u) ? "js" : "css");
        int tn = snprintf(tok_buf, sizeof(tok_buf), "/assets/%s/item-%04zu.%s", dir, i, ext);
        int rn = snprintf(repl_buf, sizeof(repl_buf),
                          "https://cdn.example.com/prod/item-%04zu.%08zx.%s",
                          i, (size_t)(i * 2654435761u), ext);
        ASSERT_TRUE(tn > 0 && rn > 0);
        char *tcopy = facet_arena_strdup(&arena, tok_buf);
        char *rcopy = facet_arena_strdup(&arena, repl_buf);
        ASSERT_TRUE(tcopy != NULL && rcopy != NULL);

        rules[i].token = facet_slice_from_bytes(tcopy, (size_t)tn);
        rules[i].replacement = facet_slice_from_bytes(rcopy, (size_t)rn);
        rules[i].manifest_entry_idx = i;
    }

    facet_scanner_t *sc = NULL;
    ASSERT_EQ(facet_scanner_compile(rules, N, &arena, &sc, &err), FACET_OK);

    /* Build a ~64 KiB HTML buffer containing 100 valid references + 50 blocked traps. */
    facet_buf_t input;
    facet_buf_t expected;
    facet_buf_t output;
    facet_buf_init(&input);
    facet_buf_init(&expected);
    facet_buf_init(&output);

    for (size_t k = 0; k < 100u; k++) {
        size_t idx = k * 50u;
        ASSERT_TRUE(facet_buf_append_cstr(&input, "<div class=\"card\"><a href=\""));
        ASSERT_TRUE(facet_buf_append_slice(&input, rules[idx].token));
        ASSERT_TRUE(facet_buf_append_cstr(&input, "\">link</a><span data-other=\"https://other.com"));
        ASSERT_TRUE(facet_buf_append_slice(&input, rules[idx].token));
        ASSERT_TRUE(facet_buf_append_cstr(&input, "\">ignored</span>"));

        ASSERT_TRUE(facet_buf_append_cstr(&expected, "<div class=\"card\"><a href=\""));
        ASSERT_TRUE(facet_buf_append_slice(&expected, rules[idx].replacement));
        ASSERT_TRUE(facet_buf_append_cstr(&expected, "\">link</a><span data-other=\"https://other.com"));
        ASSERT_TRUE(facet_buf_append_slice(&expected, rules[idx].token));
        ASSERT_TRUE(facet_buf_append_cstr(&expected, "\">ignored</span>"));

        /* Pad with realistic HTML text to exceed 64 KiB total. */
        for (int p = 0; p < 10; p++) {
            const char *pad = "<p>Lorem ipsum dolor sit amet, consectetur adipiscing elit.</p>";
            ASSERT_TRUE(facet_buf_append_cstr(&input, pad));
            ASSERT_TRUE(facet_buf_append_cstr(&expected, pad));
        }
    }
    ASSERT_TRUE(input.len > 65536u);

    FACET_ATOMIC(uint_least8_t) *used = calloc(N, sizeof(*used));
    ASSERT_TRUE(used != NULL);
    for (size_t i = 0; i < N; i++) {
        facet_atomic_init(&used[i], 0);
    }

    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);
    bool changed = false;

    ASSERT_EQ(facet_scanner_rewrite(sc,
                                 facet_buf_as_slice(&input),
                                 &output,
                                 &scratch,
                                 used,
                                 N,
                                 &changed,
                                 &err),
              FACET_OK);
    ASSERT_TRUE(changed);
    ASSERT_EQ(output.len, expected.len);
    ASSERT_EQ(memcmp(output.data, expected.data, expected.len), 0);

    size_t used_total = 0;
    for (size_t i = 0; i < N; i++) {
        uint_least8_t v = facet_atomic_load(&used[i]);
        if (i % 50u == 0u) {
            ASSERT_EQ(v, (uint_least8_t)1u);
            used_total++;
        } else {
            ASSERT_EQ(v, (uint_least8_t)0u);
        }
    }
    ASSERT_EQ(used_total, (size_t)100u);

    facet_scan_scratch_free(&scratch);
    free(used);
    facet_buf_free(&input);
    facet_buf_free(&expected);
    facet_buf_free(&output);
    free(rules);
    facet_arena_destroy(&arena);
}

UTEST_MAIN()
