#include "glob.h"

#include "utest.h"

#include <string.h>
#include <time.h>

static bool match_cstr(const char *pattern, const char *subject) {
    return facet_glob_match(facet_slice_from_cstr(pattern), facet_slice_from_cstr(subject));
}

/* -------------------------------------------------------------------------
 * Core doublestar & wildcard matching
 * ------------------------------------------------------------------------- */

UTEST(glob, doublestar_webp) {
    ASSERT_TRUE(match_cstr("**/*.webp", "hero.webp"));
    ASSERT_TRUE(match_cstr("**/*.webp", "images/hero.webp"));
    ASSERT_TRUE(match_cstr("**/*.webp", "assets/images/hero.webp"));
    ASSERT_TRUE(match_cstr("**/*.webp", "a/b/c/d/hero.webp"));
    ASSERT_TRUE(match_cstr("**/*.webp", ".webp"));

    ASSERT_FALSE(match_cstr("**/*.webp", "hero.png"));
    ASSERT_FALSE(match_cstr("**/*.webp", "assets/images/hero.webp.bak"));
    ASSERT_FALSE(match_cstr("**/*.webp", "assets/hero.webp/file"));
    ASSERT_FALSE(match_cstr("**/*.webp", ""));
}

UTEST(glob, doublestar_middle_segments) {
    /* 0, 1, and 2+ middle segments */
    ASSERT_TRUE(match_cstr("a/**/b", "a/b"));
    ASSERT_TRUE(match_cstr("a/**/b", "a/x/b"));
    ASSERT_TRUE(match_cstr("a/**/b", "a/x/y/b"));
    ASSERT_TRUE(match_cstr("a/**/b", "a/x/y/z/b"));
    ASSERT_TRUE(match_cstr("a/**/b", "a/b/b"));
    ASSERT_TRUE(match_cstr("a/**/b/**/c", "a/b/c"));
    ASSERT_TRUE(match_cstr("a/**/b/**/c", "a/1/b/2/3/c"));
    ASSERT_TRUE(match_cstr("a/**/b/**/c", "a/b/x/b/c"));

    ASSERT_FALSE(match_cstr("a/**/b", "ab"));
    ASSERT_FALSE(match_cstr("a/**/b", "a/xb"));
    ASSERT_FALSE(match_cstr("a/**/b", "ax/b"));
    ASSERT_FALSE(match_cstr("a/**/b", "a/b/c"));
    ASSERT_FALSE(match_cstr("a/**/b", "x/a/b"));
    ASSERT_FALSE(match_cstr("a/**/b", "a/x/yb"));
}

UTEST(glob, doublestar_trailing_and_bare) {
    ASSERT_TRUE(match_cstr("assets/**", "assets/a"));
    ASSERT_TRUE(match_cstr("assets/**", "assets/a/b"));
    ASSERT_TRUE(match_cstr("assets/**", "assets/a/b/c.png"));
    ASSERT_TRUE(match_cstr("assets/**", "assets/"));
    ASSERT_FALSE(match_cstr("assets/**", "assets"));
    ASSERT_FALSE(match_cstr("assets/**", "assets-rev/a"));

    ASSERT_TRUE(match_cstr("**", ""));
    ASSERT_TRUE(match_cstr("**", "hero.webp"));
    ASSERT_TRUE(match_cstr("**", "assets/images/hero.webp"));
    ASSERT_TRUE(match_cstr("**", "https://fonts.googleapis.com/css2?family=Inter"));

    ASSERT_TRUE(match_cstr("a/**/", "a/"));
    ASSERT_TRUE(match_cstr("a/**/", "a/b/"));
    ASSERT_TRUE(match_cstr("a/**/", "a/b/c/"));
    ASSERT_FALSE(match_cstr("a/**/", "a"));
    ASSERT_FALSE(match_cstr("a/**/", "a/b"));
}

UTEST(glob, single_star_and_question_mark) {
    ASSERT_TRUE(match_cstr("assets/img/*.svg", "assets/img/logo.svg"));
    ASSERT_TRUE(match_cstr("assets/img/*.svg", "assets/img/.svg"));
    ASSERT_FALSE(match_cstr("assets/img/*.svg", "assets/img/sub/logo.svg"));
    ASSERT_FALSE(match_cstr("assets/img/*.svg", "assets/img/logo.png"));
    ASSERT_FALSE(match_cstr("assets/img/*.svg", "other/assets/img/logo.svg"));

    ASSERT_TRUE(match_cstr("a?c", "abc"));
    ASSERT_TRUE(match_cstr("a?c", "a1c"));
    ASSERT_FALSE(match_cstr("a?c", "ac"));
    ASSERT_FALSE(match_cstr("a?c", "abbc"));
    ASSERT_FALSE(match_cstr("a?c", "a/c"));

    ASSERT_TRUE(match_cstr("*", ""));
    ASSERT_TRUE(match_cstr("*", "hello"));
    ASSERT_FALSE(match_cstr("*", "a/b"));

    /* Multiple single stars in same segment */
    ASSERT_TRUE(match_cstr("a*b*c", "abc"));
    ASSERT_TRUE(match_cstr("a*b*c", "axxbxxc"));
    ASSERT_TRUE(match_cstr("a*b*c", "abxbxc"));
    ASSERT_FALSE(match_cstr("a*b*c", "abxb/c"));
    ASSERT_TRUE(match_cstr("a*b/c*d", "ab1b/c2d"));
    ASSERT_FALSE(match_cstr("a*b/c*d", "ab1b/x/c2d"));
}

/* -------------------------------------------------------------------------
 * Character classes & negation
 * ------------------------------------------------------------------------- */

UTEST(glob, character_classes) {
    ASSERT_TRUE(match_cstr("**/fonts/[a-z]*.woff2", "fonts/inter.woff2"));
    ASSERT_TRUE(match_cstr("**/fonts/[a-z]*.woff2", "assets/fonts/roboto-bold.woff2"));
    ASSERT_TRUE(match_cstr("**/fonts/[a-z]*.woff2", "assets/fonts/Inter.WOFF2"));
    ASSERT_FALSE(match_cstr("**/fonts/[a-z]*.woff2", "assets/fonts/123.woff2"));
    ASSERT_FALSE(match_cstr("**/fonts/[a-z]*.woff2", "assets/fonts/sub/inter.woff2"));
    ASSERT_FALSE(match_cstr("**/fonts/[a-z]*.woff2", "myfonts/inter.woff2"));

    /* Negated classes [!...] and [^...] */
    ASSERT_TRUE(match_cstr("file[!0-9].txt", "filea.txt"));
    ASSERT_TRUE(match_cstr("file[^0-9].txt", "file_.txt"));
    ASSERT_FALSE(match_cstr("file[!0-9].txt", "file5.txt"));
    ASSERT_FALSE(match_cstr("file[^0-9].txt", "file0.txt"));

    /* Character classes NEVER match '/' even when negated or in range .-0 */
    ASSERT_FALSE(match_cstr("a[!0-9]b", "a/b"));
    ASSERT_FALSE(match_cstr("a[^0-9]b", "a/b"));
    ASSERT_FALSE(match_cstr("a[.-0]b", "a/b"));
    ASSERT_TRUE(match_cstr("a[.-0]b", "a.b"));
    ASSERT_TRUE(match_cstr("a[.-0]b", "a0b"));

    /* Leading ']', negated leading ']', escaped '\]', leading/trailing '-' */
    ASSERT_TRUE(match_cstr("[]a]", "]"));
    ASSERT_TRUE(match_cstr("[]a]", "a"));
    ASSERT_FALSE(match_cstr("[]a]", "b"));
    ASSERT_FALSE(match_cstr("[!]a]", "]"));
    ASSERT_TRUE(match_cstr("[!]a]", "b"));
    ASSERT_TRUE(match_cstr("[\\]]", "]"));
    ASSERT_TRUE(match_cstr("[-a]", "-"));
    ASSERT_TRUE(match_cstr("[-a]", "a"));
    ASSERT_TRUE(match_cstr("[a-]", "-"));
    ASSERT_TRUE(match_cstr("[a-]", "a"));
    ASSERT_TRUE(match_cstr("[a\\-z]", "-"));
    ASSERT_FALSE(match_cstr("[a\\-z]", "m"));
    ASSERT_TRUE(match_cstr("[\\\\]", "\\"));
}

/* -------------------------------------------------------------------------
 * Brace alternation (flat, nested, empty alternatives)
 * ------------------------------------------------------------------------- */

UTEST(glob, brace_alternation) {
    ASSERT_TRUE(match_cstr("**/*.{png,jpg,jpeg}", "hero.png"));
    ASSERT_TRUE(match_cstr("**/*.{png,jpg,jpeg}", "assets/img/hero.jpg"));
    ASSERT_TRUE(match_cstr("**/*.{png,jpg,jpeg}", "a/b/c/hero.jpeg"));
    ASSERT_FALSE(match_cstr("**/*.{png,jpg,jpeg}", "assets/img/hero.webp"));

    /* Nested braces with empty alternative */
    ASSERT_TRUE(match_cstr("**/*.{jp{,e}g,webp}", "hero.jpg"));
    ASSERT_TRUE(match_cstr("**/*.{jp{,e}g,webp}", "assets/hero.jpeg"));
    ASSERT_TRUE(match_cstr("**/*.{jp{,e}g,webp}", "a/b/hero.webp"));
    ASSERT_FALSE(match_cstr("**/*.{jp{,e}g,webp}", "assets/hero.png"));
    ASSERT_FALSE(match_cstr("**/*.{jp{,e}g,webp}", "assets/hero.jpeeg"));

    /* Multiple sequential brace groups */
    ASSERT_TRUE(match_cstr("{assets,static}/{img,media}/*.{webp,avif}",
                           "assets/img/hero.webp"));
    ASSERT_TRUE(match_cstr("{assets,static}/{img,media}/*.{webp,avif}",
                           "static/media/banner.avif"));
    ASSERT_FALSE(match_cstr("{assets,static}/{img,media}/*.{webp,avif}",
                            "public/img/hero.webp"));

    /* Escaped commas/braces and character classes inside braces */
    ASSERT_TRUE(match_cstr("a/{b\\,c,d}", "a/b,c"));
    ASSERT_TRUE(match_cstr("a/{b\\,c,d}", "a/d"));
    ASSERT_FALSE(match_cstr("a/{b\\,c,d}", "a/b"));
    ASSERT_TRUE(match_cstr("a/{b\\}c,d}", "a/b}c"));
    ASSERT_TRUE(match_cstr("a/{[}],d}", "a/}"));
    ASSERT_TRUE(match_cstr("a/{[a,b],d}", "a/,"));

    /* Exact maximum nesting depth (8) is allowed */
    ASSERT_TRUE(match_cstr("{{{{{{{{ok}}}}}}}}", "ok"));
}

/* -------------------------------------------------------------------------
 * Backslash escaping & case-insensitivity
 * ------------------------------------------------------------------------- */

UTEST(glob, escaping_and_case_insensitivity) {
    /* Escaped metacharacters */
    ASSERT_TRUE(match_cstr("a\\*b", "a*b"));
    ASSERT_FALSE(match_cstr("a\\*b", "axb"));
    ASSERT_TRUE(match_cstr("a\\?b", "a?b"));
    ASSERT_FALSE(match_cstr("a\\?b", "axb"));
    ASSERT_TRUE(match_cstr("a\\[b\\]", "a[b]"));
    ASSERT_FALSE(match_cstr("a\\[b\\]", "ab"));
    ASSERT_TRUE(match_cstr("a\\{b,c\\}", "a{b,c}"));
    ASSERT_FALSE(match_cstr("a\\{b,c\\}", "ab"));
    ASSERT_TRUE(match_cstr("a\\\\b", "a\\b"));
    ASSERT_FALSE(match_cstr("a\\\\b", "ab"));

    /* ASCII case-insensitivity */
    ASSERT_TRUE(match_cstr("**/*.webp", "HERO.WEBP"));
    ASSERT_TRUE(match_cstr("**/*.WEBP", "assets/Images/Hero.webp"));
    ASSERT_TRUE(match_cstr("ASSETS/IMG/*.SVG", "assets/img/Logo.Svg"));
    ASSERT_TRUE(match_cstr("[A-Z]", "a"));
    ASSERT_TRUE(match_cstr("[A-Z]", "Z"));
    ASSERT_TRUE(match_cstr("[a-z]", "A"));
    ASSERT_TRUE(match_cstr("[a-z]", "m"));
    ASSERT_TRUE(match_cstr("[A-F]", "c"));
    ASSERT_FALSE(match_cstr("[A-F]", "g"));
    ASSERT_FALSE(match_cstr("[!A-Z]", "a"));
    ASSERT_TRUE(match_cstr("[!A-Z]", "9"));
    ASSERT_TRUE(match_cstr("\\A", "a"));
}

/* -------------------------------------------------------------------------
 * Key normalization & external URL keys
 * ------------------------------------------------------------------------- */

UTEST(glob, normalize_key_and_external_urls) {
    facet_slice_t local = facet_glob_normalize_key(facet_slice_from_cstr("/assets/images/hero.webp"));
    ASSERT_TRUE(facet_slice_eq(local, facet_slice_from_cstr("assets/images/hero.webp")));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("**/*.webp"), local));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("assets/images/*.webp"), local));

    facet_slice_t already_rel = facet_glob_normalize_key(facet_slice_from_cstr("assets/app.css"));
    ASSERT_TRUE(facet_slice_eq(already_rel, facet_slice_from_cstr("assets/app.css")));

    facet_slice_t slash_only = facet_glob_normalize_key(facet_slice_from_cstr("/"));
    ASSERT_EQ(slash_only.len, (size_t)0);

    facet_slice_t empty = facet_glob_normalize_key(facet_slice_from_bytes(NULL, 0));
    ASSERT_EQ(empty.len, (size_t)0);
    ASSERT_TRUE(empty.ptr == NULL);

    facet_slice_t ext = facet_glob_normalize_key(
        facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter:wght@400,700"));
    ASSERT_TRUE(facet_slice_eq(
        ext,
        facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter:wght@400,700")));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("https://fonts.googleapis.com/**"), ext));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("HTTPS://FONTS.GOOGLEAPIS.COM/**"), ext));
    ASSERT_FALSE(facet_glob_match(facet_slice_from_cstr("https://cdn.example.com/**"), ext));
}

/* -------------------------------------------------------------------------
 * Validation & secret-redacted error messages
 * ------------------------------------------------------------------------- */

UTEST(glob, validation_and_redaction) {
    facet_err_t err;

    /* Valid patterns */
    static const char *const valid[] = {
        "**/*.webp",
        "**/*.{webp,avif,png,jpg,jpeg}",
        "**/*.{jp{,e}g,png}",
        "**/fonts/[a-z]*.woff2",
        "https://fonts.googleapis.com/**",
        "a,b,c.css",
        "[]a]",
        "[!0-9]",
        "[^0-9]",
        "{{{{{{{{a}}}}}}}}",
        "\\*",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        ASSERT_EQ_MSG(facet_glob_validate(facet_slice_from_cstr(valid[i]), &err),
                      FACET_OK, valid[i]);
        ASSERT_EQ(err.code, FACET_OK);
    }

    /* Invalid patterns containing distinctive secret sentinels */
    static const char *const invalid[] = {
        "",
        "SECRET_TOKEN_XYZ[abc",
        "SECRET_TOKEN_XYZ[",
        "SECRET_TOKEN_XYZ[]",
        "SECRET_TOKEN_XYZ[!]",
        "SECRET_TOKEN_XYZ[^]",
        "SECRET_TOKEN_XYZ[z-a]",
        "SECRET_TOKEN_XYZ[Z-A]",
        "SECRET_TOKEN_XYZ[9-0]",
        "SECRET_TOKEN_XYZ[a-\\",
        "SECRET_TOKEN_XYZ{a,b",
        "SECRET_TOKEN_XYZ{a,{b,c}",
        "SECRET_TOKEN_XYZ}b",
        "SECRET_TOKEN_XYZ{a,b}}",
        "SECRET_TOKEN_XYZ\\",
        "SECRET_TOKEN_XYZ\nfoo",
        "SECRET_TOKEN_XYZ\tfoo",
        "SECRET_TOKEN_XYZ\x1f",
        "SECRET_TOKEN_XYZ\x7f",
        "{{{{{{{{{SECRET_TOKEN_XYZ}}}}}}}}}", /* nesting depth 9 > 8 */
        "{SECRET_TOKEN_XYZ,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}", /* 2^11 = 2048 > 1024 */
    };

    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        facet_slice_t pat = facet_slice_from_cstr(invalid[i]);
        ASSERT_EQ_MSG(facet_glob_validate(pat, &err), FACET_ERR_ROUTE, invalid[i]);
        ASSERT_EQ(err.code, FACET_ERR_ROUTE);
        ASSERT_TRUE(err.msg[0] != '\0');
        ASSERT_TRUE_MSG(strstr(err.msg, "SECRET_TOKEN_XYZ") == NULL, err.msg);
        ASSERT_FALSE(facet_glob_match(pat, facet_slice_from_cstr("SECRET_TOKEN_XYZ")));
    }

    /* Embedded NUL byte must be rejected without leaking pattern */
    const uint8_t with_nul[] = {'S', 'E', 'C', 'R', 'E', 'T', '\0', 'a'};
    facet_slice_t nul_pat = facet_slice_from_bytes(with_nul, sizeof(with_nul));
    ASSERT_EQ(facet_glob_validate(nul_pat, &err), FACET_ERR_ROUTE);
    ASSERT_TRUE(strstr(err.msg, "SECRET") == NULL);
    ASSERT_FALSE(facet_glob_match(nul_pat, facet_slice_from_cstr("SECRET")));

    /* Excessive length (> FACET_GLOB_MAX_PATTERN_LEN) */
    uint8_t huge[FACET_GLOB_MAX_PATTERN_LEN + 1];
    memset(huge, 'a', sizeof(huge));
    memcpy(huge, "SECRET_HUGE", 11);
    facet_slice_t huge_pat = facet_slice_from_bytes(huge, sizeof(huge));
    ASSERT_EQ(facet_glob_validate(huge_pat, &err), FACET_ERR_ROUTE);
    ASSERT_TRUE(strstr(err.msg, "SECRET_HUGE") == NULL);
    ASSERT_FALSE(facet_glob_match(huge_pat, huge_pat));

    /* NULL err pointer is safe */
    ASSERT_EQ(facet_glob_validate(facet_slice_from_cstr(""), NULL), FACET_ERR_ROUTE);
}

/* -------------------------------------------------------------------------
 * Binary-safe subject handling (embedded NUL bytes)
 * ------------------------------------------------------------------------- */

UTEST(glob, binary_safe_subject) {
    const uint8_t subj_bytes[] = {'a', 'b', '\0', 'c', '.', 'w', 'e', 'b', 'p'};
    facet_slice_t subj = facet_slice_from_bytes(subj_bytes, sizeof(subj_bytes));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("*.webp"), subj));
    ASSERT_TRUE(facet_glob_match(facet_slice_from_cstr("**/*.webp"), subj));
    ASSERT_FALSE(facet_glob_match(facet_slice_from_cstr("ab"), subj));
}

/* -------------------------------------------------------------------------
 * Pathological ReDoS patterns finish instantaneously
 * ------------------------------------------------------------------------- */

static double elapsed_ms(struct timespec start, struct timespec end) {
    double sec = (double)(end.tv_sec - start.tv_sec);
    double nsec = (double)(end.tv_nsec - start.tv_nsec);
    return sec * 1000.0 + nsec / 1000000.0;
}

UTEST(glob, redos_immunity) {
    /* 1. Classic exponential single-star trap: a*a*a*...*a*b vs aaaa...a */
    char star_pat[256];
    size_t sp = 0;
    for (size_t i = 0; i < 60; i++) {
        star_pat[sp++] = 'a';
        star_pat[sp++] = '*';
    }
    star_pat[sp++] = 'b';
    star_pat[sp] = '\0';

    char star_subj[512];
    memset(star_subj, 'a', sizeof(star_subj) - 1);
    star_subj[sizeof(star_subj) - 1] = '\0';

    /* 2. Classic doublestar trap: repeated doublestar segments vs a/a/a/.../a */
    char dstar_pat[256];
    size_t dp = 0;
    for (size_t i = 0; i < 60; i++) {
        dstar_pat[dp++] = '*';
        dstar_pat[dp++] = '*';
        dstar_pat[dp++] = '/';
    }
    dstar_pat[dp++] = 'b';
    dstar_pat[dp] = '\0';

    char dstar_subj[512];
    size_t ds = 0;
    for (size_t i = 0; i < 200; i++) {
        dstar_subj[ds++] = 'a';
        dstar_subj[ds++] = '/';
    }
    dstar_subj[ds++] = 'c';
    dstar_subj[ds] = '\0';

    /* 3. Mixed ** and * trap: **a*a*a*...*b */
    char mixed_pat[256];
    size_t mp = 0;
    mixed_pat[mp++] = '*';
    mixed_pat[mp++] = '*';
    for (size_t i = 0; i < 40; i++) {
        mixed_pat[mp++] = 'a';
        mixed_pat[mp++] = '*';
    }
    mixed_pat[mp++] = 'b';
    mixed_pat[mp] = '\0';

    facet_err_t err;
    ASSERT_EQ(facet_glob_validate(facet_slice_from_cstr(star_pat), &err), FACET_OK);
    ASSERT_EQ(facet_glob_validate(facet_slice_from_cstr(dstar_pat), &err), FACET_OK);
    ASSERT_EQ(facet_glob_validate(facet_slice_from_cstr(mixed_pat), &err), FACET_OK);

    struct timespec t0;
    struct timespec t1;
    ASSERT_EQ(clock_gettime(CLOCK_MONOTONIC, &t0), 0);

    ASSERT_FALSE(match_cstr(star_pat, star_subj));
    ASSERT_FALSE(match_cstr(dstar_pat, dstar_subj));
    ASSERT_FALSE(match_cstr(mixed_pat, star_subj));

    /* Verify matching variants still return true! */
    star_subj[sizeof(star_subj) - 2] = 'b';
    dstar_subj[ds - 1] = 'b';
    ASSERT_TRUE(match_cstr(star_pat, star_subj));
    ASSERT_TRUE(match_cstr(dstar_pat, dstar_subj));
    ASSERT_TRUE(match_cstr(mixed_pat, star_subj));

    ASSERT_EQ(clock_gettime(CLOCK_MONOTONIC, &t1), 0);
    ASSERT_LT(elapsed_ms(t0, t1), 100.0);
}

UTEST_MAIN()
