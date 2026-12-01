#include "url.h"

#include "utest.h"

#include <string.h>

/* -------------------------------------------------------------------------
 * base_url validation tests
 * ------------------------------------------------------------------------- */

UTEST(base_url, valid_matrix) {
    static const char *const valid_https[] = {
        "https://cdn.example.com/",
        "https://cdn.example.com/assets-rev/",
        "https://cdn.example.com/site/prod/assets-rev/",
        "https://cdn-dev.example.com:8443/site/dev/",
        "https://localhost/",
        "https://localhost:443/v1/",
        "https://127.0.0.1:8443/assets/",
        "https://cdn.example.com./assets/",
        "https://my_cdn.internal/assets/",
        "https://[::1]/",
        "https://[::1]:8443/assets/",
        "https://[2001:db8::1]/site/prod/",
        "https://[2001:0db8:85a3:0000:0000:8a2e:0370:7334]/a/b/",
        "https://[::ffff:127.0.0.1]/assets/",
        "https://[fe80::]/assets/",
        "https://cdn.example.com/a.b/..hidden/.well-known/",
        "https://cdn.example.com/%C3%A9/assets/",
    };

    facet_err_t err;
    for (size_t i = 0; i < sizeof(valid_https) / sizeof(valid_https[0]); i++) {
        ASSERT_TRUE_MSG(facet_validate_base_url(facet_slice_from_cstr(valid_https[i]), false, &err),
                        valid_https[i]);
        ASSERT_EQ(err.code, FACET_OK);
        ASSERT_TRUE(facet_validate_base_url(facet_slice_from_cstr(valid_https[i]), true, &err));
        ASSERT_EQ(err.code, FACET_OK);
    }

    static const char *const valid_http[] = {
        "http://localhost/",
        "http://localhost:8080/assets/",
        "http://127.0.0.1:3000/site/dev/",
        "http://[::1]:8000/",
    };

    for (size_t i = 0; i < sizeof(valid_http) / sizeof(valid_http[0]); i++) {
        ASSERT_FALSE_MSG(facet_validate_base_url(facet_slice_from_cstr(valid_http[i]), false, &err),
                         valid_http[i]);
        ASSERT_EQ(err.code, FACET_ERR_URL);

        ASSERT_TRUE_MSG(facet_validate_base_url(facet_slice_from_cstr(valid_http[i]), true, &err),
                        valid_http[i]);
        ASSERT_EQ(err.code, FACET_OK);
    }
}

UTEST(base_url, invalid_matrix) {
    static const char *const invalid_urls[] = {
        "",
        "/",
        "cdn.example.com/",
        "//cdn.example.com/",
        "ftp://cdn.example.com/",
        "file:///etc/passwd/",
        "HTTPS://cdn.example.com/",
        "HTTP://cdn.example.com/",
        "https://",
        "https:///",
        "https:///assets/",
        "https://:443/assets/",
        "https://cdn.example.com",
        "https://cdn.example.com/assets",
        "https://cdn.example.com/a/b",
        "https://user@cdn.example.com/",
        "https://user:pass@cdn.example.com/assets/",
        "https://@cdn.example.com/",
        "https://cdn.example.com/?",
        "https://cdn.example.com/assets/?v=1",
        "https://cdn.example.com/assets/?foo=bar/",
        "https://cdn.example.com/#",
        "https://cdn.example.com/assets/#frag",
        "https://cdn.example.com/assets/#frag/",
        "https://cdn.example.com//",
        "https://cdn.example.com/a//b/",
        "https://cdn.example.com/a/b//",
        "https://cdn.example.com/./",
        "https://cdn.example.com/../",
        "https://cdn.example.com/a/./b/",
        "https://cdn.example.com/a/../b/",
        "https://cdn.example.com/a/.",
        "https://cdn.example.com/a/..",
        "https://cdn.example.com/a/%2f/b/",
        "https://cdn.example.com/a/%2F/b/",
        "https://cdn.example.com/a/%5c/b/",
        "https://cdn.example.com/a/%5C/b/",
        "https://cdn.example.com/a%2Fb/",
        "https://cdn.example.com/a%5cb/",
        "https://cdn.example.com/a\\b/",
        "https://cdn.example.com\\",
        " https://cdn.example.com/",
        "https://cdn.example.com/ ",
        "https://cdn.example.com/a b/",
        "https://cdn.example.com/\t/",
        "https://cdn.example.com/\n/",
        "https://cdn.example.com/\r/",
        "https://cdn.example.com/\x01/",
        "https://cdn.example.com/\x1f/",
        "https://cdn.example.com/\x7f/",
        "https://cdn.example.com:/",
        "https://cdn.example.com:0/",
        "https://cdn.example.com:65536/",
        "https://cdn.example.com:99999/",
        "https://cdn.example.com:abc/",
        "https://cdn.example.com:80:80/",
        "https://[]/",
        "https://[:]/",
        "https://[:::]/" ,
        "https://[:1]/",
        "https://[1:]/",
        "https://[1::2::3]/",
        "https://[12345::1]/",
        "https://[2001:db8:1:2:3:4:5:6:7]/",
        "https://[2001:db8:1:2:3:4:5:6::7]/",
        "https://[127.0.0.1]/",
        "https://[::ffff:999.0.0.1]/",
        "https://[::ffff:01.0.0.1]/",
        "https://[::1/",
        "https://::1]/",
        "https://[::1]extra/",
        "https://[::1]:/",
        "https://[::1]:0/",
        "https://[::1]:70000/",
        "https://./",
        "https://../",
        "https://.example.com/",
        "https://a..b/",
        "https://-bad.example.com/",
        "https://bad-.example.com/",
        "https://bad host.com/",
        "https://bad[host]/",
    };

    facet_err_t err;
    for (size_t i = 0; i < sizeof(invalid_urls) / sizeof(invalid_urls[0]); i++) {
        ASSERT_FALSE_MSG(facet_validate_base_url(facet_slice_from_cstr(invalid_urls[i]), true, &err),
                         invalid_urls[i]);
        ASSERT_EQ(err.code, FACET_ERR_URL);
        ASSERT_TRUE(err.msg[0] != '\0');
    }

    /* NULL slice and embedded NUL byte. */
    facet_slice_t null_slice = {NULL, 0};
    ASSERT_FALSE(facet_validate_base_url(null_slice, true, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    const uint8_t nul_url[] = "https://cdn.example.com/a\0b/";
    facet_slice_t nul_slice = facet_slice_from_bytes(nul_url, sizeof(nul_url) - 1);
    ASSERT_FALSE(facet_validate_base_url(nul_slice, true, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    /* NULL err pointer must not crash. */
    ASSERT_FALSE(facet_validate_base_url(facet_slice_from_cstr("http://cdn.example.com/"), false, NULL));
    ASSERT_TRUE(facet_validate_base_url(facet_slice_from_cstr("https://cdn.example.com/"), false, NULL));
}

UTEST(base_url, secret_redaction_canary) {
    static const char *const canary_urls[] = {
        "http://SECRET_CANARY_XYZ.example.com/",
        "ftp://SECRET_CANARY_XYZ.example.com/",
        "https://user:SECRET_CANARY_XYZ@cdn.example.com/",
        "https://SECRET_CANARY_XYZ@cdn.example.com/assets/",
        "https://cdn.example.com/SECRET_CANARY_XYZ",
        "https://cdn.example.com/assets/?token=SECRET_CANARY_XYZ",
        "https://cdn.example.com/assets/#SECRET_CANARY_XYZ",
        "https://cdn.example.com/SECRET_CANARY_XYZ//a/",
        "https://cdn.example.com/SECRET_CANARY_XYZ/../",
        "https://cdn.example.com/SECRET_CANARY_XYZ/./",
        "https://cdn.example.com/SECRET_CANARY_XYZ/%2f/",
        "https://cdn.example.com/SECRET_CANARY_XYZ/%2F/",
        "https://cdn.example.com/SECRET_CANARY_XYZ/%5c/",
        "https://cdn.example.com/SECRET_CANARY_XYZ/%5C/",
        "https://cdn.example.com/SECRET_CANARY_XYZ\\a/",
        "https://cdn.example.com/SECRET_CANARY_XYZ a/",
        "https://cdn.example.com/SECRET_CANARY_XYZ\n/",
        "https://[SECRET_CANARY_XYZ]/",
        "https://cdn.example.com:SECRET_CANARY_XYZ/",
        "https://..SECRET_CANARY_XYZ/",
    };

    facet_err_t err;
    for (size_t i = 0; i < sizeof(canary_urls) / sizeof(canary_urls[0]); i++) {
        ASSERT_FALSE_MSG(facet_validate_base_url(facet_slice_from_cstr(canary_urls[i]), false, &err),
                         canary_urls[i]);
        ASSERT_EQ(err.code, FACET_ERR_URL);
        ASSERT_TRUE(err.msg[0] != '\0');
        ASSERT_TRUE_MSG(strstr(err.msg, "SECRET_CANARY_XYZ") == NULL, err.msg);
    }
}

/* -------------------------------------------------------------------------
 * RFC 3986 path encoding tests
 * ------------------------------------------------------------------------- */

UTEST(encode_rfc3986, special_and_utf8) {
    facet_buf_t out;
    facet_buf_init(&out);

    /* PRD vector: UTF-8 + spaces + % + + + # */
    const char *input1 = "\xC3\xA9 100%+#.svg"; /* é 100%+#.svg */
    ASSERT_TRUE(facet_encode_rfc3986_path(facet_slice_from_cstr(input1), &out));
    ASSERT_STREQ("%C3%A9%20100%25%2B%23.svg", (const char *)out.data);
    ASSERT_EQ(out.len, strlen("%C3%A9%20100%25%2B%23.svg"));

    /* Forward slashes preserved across nested path. */
    const char *input2 = "assets-rev/dir/\xC3\xA9 100%+#.svg";
    ASSERT_TRUE(facet_encode_rfc3986_path(facet_slice_from_cstr(input2), &out));
    ASSERT_STREQ("assets-rev/dir/%C3%A9%20100%25%2B%23.svg", (const char *)out.data);

    /* All unreserved RFC 3986 characters plus '/' stay literal. */
    const char *unreserved =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~/";
    ASSERT_TRUE(facet_encode_rfc3986_path(facet_slice_from_cstr(unreserved), &out));
    ASSERT_STREQ(unreserved, (const char *)out.data);

    /* Empty slice. */
    ASSERT_TRUE(facet_encode_rfc3986_path(facet_slice_from_cstr(""), &out));
    ASSERT_EQ(out.len, (size_t)0);
    ASSERT_STREQ("", (const char *)out.data);

    /* Binary safety: embedded NUL and high bytes encode as uppercase %HH. */
    const uint8_t bin[] = {'a', 0x00, 0x0A, 0x7F, 0xFF};
    ASSERT_TRUE(facet_encode_rfc3986_path(facet_slice_from_bytes(bin, sizeof(bin)), &out));
    ASSERT_STREQ("a%00%0A%7F%FF", (const char *)out.data);

    ASSERT_FALSE(facet_encode_rfc3986_path(facet_slice_from_cstr("a"), NULL));

    facet_buf_free(&out);
}

/* -------------------------------------------------------------------------
 * Path normalization tests
 * ------------------------------------------------------------------------- */

UTEST(normalize_rel_path, valid_and_invalid) {
    facet_buf_t out;
    facet_buf_init(&out);
    facet_err_t err;

    ASSERT_TRUE(facet_normalize_rel_path(facet_slice_from_cstr("/assets-rev/app.css"), &out, &err));
    ASSERT_STREQ("assets-rev/app.css", (const char *)out.data);

    ASSERT_TRUE(facet_normalize_rel_path(facet_slice_from_cstr("assets-rev/app.css"), &out, &err));
    ASSERT_STREQ("assets-rev/app.css", (const char *)out.data);

    ASSERT_TRUE(facet_normalize_rel_path(facet_slice_from_cstr("/assets-rev//css/./app.css"), &out, &err));
    ASSERT_STREQ("assets-rev/css/app.css", (const char *)out.data);

    ASSERT_TRUE(facet_normalize_rel_path(facet_slice_from_cstr("/assets-rev/..hidden/file..css"),
                                      &out, &err));
    ASSERT_STREQ("assets-rev/..hidden/file..css", (const char *)out.data);

    /* Invalid paths */
    static const char *const bad_paths[] = {
        "",
        "/",
        "//",
        ".",
        "./",
        "/.",
        "/./",
        "..",
        "/..",
        "../app.css",
        "/assets-rev/../secret.css",
        "assets-rev/a/../../secret.css",
        "assets-rev/..",
        "assets-rev\\app.css",
        "assets-rev/app\n.css",
        "assets-rev/app\x7f.css",
    };

    for (size_t i = 0; i < sizeof(bad_paths) / sizeof(bad_paths[0]); i++) {
        ASSERT_FALSE_MSG(facet_normalize_rel_path(facet_slice_from_cstr(bad_paths[i]), &out, &err),
                         bad_paths[i]);
        ASSERT_EQ(err.code, FACET_ERR_URL);
    }

    const uint8_t nul_path[] = "assets-rev/a\0b.css";
    ASSERT_FALSE(facet_normalize_rel_path(facet_slice_from_bytes(nul_path, sizeof(nul_path) - 1),
                                       &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    facet_buf_free(&out);
}

/* -------------------------------------------------------------------------
 * Destination URL construction & path layout tests
 * ------------------------------------------------------------------------- */

UTEST(build_dest_url, layouts_and_encoding) {
    facet_buf_t out;
    facet_buf_init(&out);
    facet_err_t err;

    facet_slice_t base = facet_slice_from_cstr("https://cdn.example.com/site/prod/");
    facet_slice_t empty = facet_slice_from_cstr("");

    /* 1. preserve */
    ASSERT_TRUE(facet_build_dest_url(base, FACET_LAYOUT_PRESERVE, empty, true,
                                  facet_slice_from_cstr("/assets-rev/css/app.1f81c53a.css"),
                                  &out, &err));
    ASSERT_STREQ("https://cdn.example.com/site/prod/assets-rev/css/app.1f81c53a.css",
                 (const char *)out.data);

    /* 2. flatten */
    ASSERT_TRUE(facet_build_dest_url(base, FACET_LAYOUT_FLATTEN, empty, true,
                                  facet_slice_from_cstr("/assets-rev/css/app.1f81c53a.css"),
                                  &out, &err));
    ASSERT_STREQ("https://cdn.example.com/site/prod/app.1f81c53a.css",
                 (const char *)out.data);

    /* flatten with UTF-8/special chars: encode_paths = true vs false */
    facet_slice_t special_rev = facet_slice_from_cstr("/assets-rev/img/\xC3\xA9 100%+#.svg");
    ASSERT_TRUE(facet_build_dest_url(base, FACET_LAYOUT_FLATTEN, empty, true,
                                  special_rev, &out, &err));
    ASSERT_STREQ("https://cdn.example.com/site/prod/%C3%A9%20100%25%2B%23.svg",
                 (const char *)out.data);

    ASSERT_TRUE(facet_build_dest_url(base, FACET_LAYOUT_FLATTEN, empty, false,
                                  special_rev, &out, &err));
    ASSERT_STREQ("https://cdn.example.com/site/prod/\xC3\xA9 100%+#.svg",
                 (const char *)out.data);

    /* 3. strip_prefix with various leading/trailing slash forms */
    static const char *const prefix_forms[] = {
        "/assets-rev/",
        "assets-rev/",
        "/assets-rev",
        "assets-rev",
    };
    for (size_t i = 0; i < sizeof(prefix_forms) / sizeof(prefix_forms[0]); i++) {
        ASSERT_TRUE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                      facet_slice_from_cstr(prefix_forms[i]), true,
                                      facet_slice_from_cstr("/assets-rev/img/hero.e15d28a4.webp"),
                                      &out, &err));
        ASSERT_STREQ("https://cdn.example.com/site/prod/img/hero.e15d28a4.webp",
                     (const char *)out.data);
    }

    /* strip_prefix mismatch fails */
    ASSERT_FALSE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                   facet_slice_from_cstr("/assets-rev/"), true,
                                   facet_slice_from_cstr("/other/hero.webp"),
                                   &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    /* Partial directory name must NOT falsely match strip_prefix */
    ASSERT_FALSE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                   facet_slice_from_cstr("/assets-rev"), true,
                                   facet_slice_from_cstr("/assets-rev2/hero.webp"),
                                   &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    /* Exact match leaving empty remainder fails */
    ASSERT_FALSE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                   facet_slice_from_cstr("/assets-rev/"), true,
                                   facet_slice_from_cstr("/assets-rev"),
                                   &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    /* Empty / invalid strip_prefix fails without leaking canary */
    ASSERT_FALSE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                   facet_slice_from_cstr(""), true,
                                   facet_slice_from_cstr("/assets-rev/app.css"),
                                   &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);

    ASSERT_FALSE(facet_build_dest_url(base, FACET_LAYOUT_STRIP_PREFIX,
                                   facet_slice_from_cstr("../SECRET_CANARY_XYZ"), true,
                                   facet_slice_from_cstr("/assets-rev/app.css"),
                                   &out, &err));
    ASSERT_EQ(err.code, FACET_ERR_URL);
    ASSERT_TRUE(strstr(err.msg, "SECRET_CANARY_XYZ") == NULL);

    /* Layout name parsing helper */
    facet_path_layout_t parsed = FACET_LAYOUT_PRESERVE;
    ASSERT_TRUE(facet_path_layout_parse(facet_slice_from_cstr("preserve"), &parsed));
    ASSERT_EQ(parsed, FACET_LAYOUT_PRESERVE);
    ASSERT_TRUE(facet_path_layout_parse(facet_slice_from_cstr("flatten"), &parsed));
    ASSERT_EQ(parsed, FACET_LAYOUT_FLATTEN);
    ASSERT_TRUE(facet_path_layout_parse(facet_slice_from_cstr("strip_prefix"), &parsed));
    ASSERT_EQ(parsed, FACET_LAYOUT_STRIP_PREFIX);
    ASSERT_FALSE(facet_path_layout_parse(facet_slice_from_cstr("invalid"), &parsed));

    facet_buf_free(&out);
}

/* -------------------------------------------------------------------------
 * Flatten collision tracker tests
 * ------------------------------------------------------------------------- */

UTEST(flatten_tracker, collision_vs_deduplication) {
    facet_flatten_tracker_t tracker;
    facet_flatten_tracker_init(&tracker);
    facet_err_t err;

    /* First path on destination 0 succeeds. */
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 0, facet_slice_from_cstr("/assets-rev/a/logo.1234abcd.png"), &err));
    ASSERT_EQ(err.code, FACET_OK);

    /* Same canonical revved path (different spelling / deduplicated entry) succeeds. */
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 0, facet_slice_from_cstr("assets-rev/a/logo.1234abcd.png"), &err));
    ASSERT_EQ(err.code, FACET_OK);

    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 0, facet_slice_from_cstr("/assets-rev/./a//logo.1234abcd.png"), &err));
    ASSERT_EQ(err.code, FACET_OK);

    /* Distinct canonical revved path flattening to same basename on dest 0 FAILS. */
    ASSERT_FALSE(facet_flatten_collision_check(
        &tracker, 0, facet_slice_from_cstr("/assets-rev/b/logo.1234abcd.png"), &err));
    ASSERT_EQ(err.code, FACET_ERR_COLLISION);

    /* Distinct canonical revved path with same basename on DIFFERENT destination succeeds. */
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 1, facet_slice_from_cstr("/assets-rev/b/logo.1234abcd.png"), &err));
    ASSERT_EQ(err.code, FACET_OK);

    /* Different basename on destination 0 succeeds. */
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 0, facet_slice_from_cstr("/assets-rev/b/hero.e15d28a4.webp"), &err));
    ASSERT_EQ(err.code, FACET_OK);

    /* Multi-digit destination indices stay isolated. */
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 12, facet_slice_from_cstr("/assets-rev/x/app.css"), &err));
    ASSERT_TRUE(facet_flatten_collision_check(
        &tracker, 123, facet_slice_from_cstr("/assets-rev/y/app.css"), &err));
    ASSERT_FALSE(facet_flatten_collision_check(
        &tracker, 12, facet_slice_from_cstr("/assets-rev/z/app.css"), &err));
    ASSERT_EQ(err.code, FACET_ERR_COLLISION);

    facet_flatten_tracker_free(&tracker);

    /* Freeing an empty tracker is safe. */
    facet_flatten_tracker_t empty;
    facet_flatten_tracker_init(&empty);
    facet_flatten_tracker_free(&empty);
}

UTEST_MAIN()
