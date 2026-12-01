#include "manifest.h"

#include "utest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* -------------------------------------------------------------------------
 * Valid manifest parsing tests
 * ------------------------------------------------------------------------- */

UTEST(manifest_parse, valid_local_and_external) {
    const char *json =
        "{\n"
        "  \"/assets/css/app.css\": \"/assets-rev/app.1f81c53a.css\",\n"
        "  \"/assets/images/hero.webp\": \"assets-rev/hero.e15d28a4.webp\",\n"
        "  \"/assets/a.b/..hidden.css\": \"./assets-rev/hidden.11223344.css\",\n"
        "  \"/assets/caf\xC3\xA9 100%.svg\": \"/assets-rev/caf\xC3\xA9 100%.aabbccdd.svg\",\n"
        "  \"https://fonts.googleapis.com/css2?family=Inter\": \"/assets-rev/7b9c.a2b3c4d5.css\",\n"
        "  \"https://fonts.googleapis.com/css2?family=Inter:wght@400;700&display=swap\": \"/assets-rev/fonts.deadbeef.css\",\n"
        "  \"https://cdn.example.com:8443/v1/lib.js#top\": \"/assets-rev/lib.12345678.js\",\n"
        "  \"https://[::1]:8443/ipv6.js\": \"/assets-rev/ipv6.87654321.js\"\n"
        "}\n";

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_manifest_t manifest;
    facet_err_t err;

    facet_status_t st = facet_manifest_parse(facet_slice_from_cstr(json), &arena, &manifest, &err);
    ASSERT_EQ(st, FACET_OK);
    ASSERT_EQ(err.code, FACET_OK);
    ASSERT_EQ(manifest.count, (size_t)8);
    ASSERT_TRUE(manifest.entries != NULL);

    /* Entry 0: local */
    ASSERT_TRUE(facet_slice_eq(manifest.entries[0].source_key,
                            facet_slice_from_cstr("/assets/css/app.css")));
    ASSERT_TRUE(facet_slice_eq(manifest.entries[0].revved_path,
                            facet_slice_from_cstr("/assets-rev/app.1f81c53a.css")));
    ASSERT_FALSE(manifest.entries[0].is_external);
    ASSERT_EQ(manifest.entries[0].target_url.len, (size_t)0);
    ASSERT_EQ(manifest.entries[0].source_key.ptr[manifest.entries[0].source_key.len], (uint8_t)'\0');
    ASSERT_EQ(manifest.entries[0].revved_path.ptr[manifest.entries[0].revved_path.len], (uint8_t)'\0');

    /* Entry 1: relative revved value */
    ASSERT_TRUE(facet_slice_eq(manifest.entries[1].revved_path,
                            facet_slice_from_cstr("assets-rev/hero.e15d28a4.webp")));
    ASSERT_FALSE(manifest.entries[1].is_external);

    /* Entry 2: ..hidden segment is allowed (not "..") */
    ASSERT_FALSE(manifest.entries[2].is_external);

    /* Entry 3: UTF-8 and spaces */
    ASSERT_FALSE(manifest.entries[3].is_external);

    /* Entries 4..7: external https:// keys */
    ASSERT_TRUE(manifest.entries[4].is_external);
    ASSERT_TRUE(facet_slice_eq(manifest.entries[4].source_key,
                            facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter")));
    ASSERT_TRUE(manifest.entries[5].is_external);
    ASSERT_TRUE(manifest.entries[6].is_external);
    ASSERT_TRUE(manifest.entries[7].is_external);

    facet_arena_destroy(&arena);
}

UTEST(manifest_parse, valid_deduplicated_shared_revved_values) {
    const char *json =
        "{"
        "\"/assets/a.css\": \"/assets-rev/shared.11223344.css\","
        "\"/assets/b.css\": \"/assets-rev/shared.11223344.css\","
        "\"https://fonts.googleapis.com/css2?family=Inter\": \"/assets-rev/shared.11223344.css\""
        "}";

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_manifest_t manifest;
    facet_err_t err;

    ASSERT_EQ(facet_manifest_parse(facet_slice_from_cstr(json), &arena, &manifest, &err), FACET_OK);
    ASSERT_EQ(manifest.count, (size_t)3);
    ASSERT_TRUE(facet_slice_eq(manifest.entries[0].revved_path, manifest.entries[1].revved_path));
    ASSERT_TRUE(facet_slice_eq(manifest.entries[1].revved_path, manifest.entries[2].revved_path));

    facet_arena_destroy(&arena);
}

UTEST(manifest_parse, valid_empty_manifest) {
    static const char *const empties[] = {"{}", "  { \n\t }  "};

    for (size_t i = 0; i < sizeof(empties) / sizeof(empties[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ(facet_manifest_parse(facet_slice_from_cstr(empties[i]), &arena, &manifest, &err),
                  FACET_OK);
        ASSERT_EQ(err.code, FACET_OK);
        ASSERT_EQ(manifest.count, (size_t)0);
        ASSERT_TRUE(manifest.entries == NULL);

        facet_arena_destroy(&arena);
    }
}

/* -------------------------------------------------------------------------
 * Strict JSON & type rejection tests
 * ------------------------------------------------------------------------- */

UTEST(manifest_parse, reject_malformed_json_and_non_object_roots) {
    static const char *const bad_inputs[] = {
        "",
        "   ",
        "{",
        "{\"a\":",
        "{\"/assets/a.css\": \"/assets-rev/a.css\",}",
        "{} trailing",
        "{} {}",
        "[]",
        "[\"/assets/a.css\"]",
        "\"/assets/a.css\"",
        "123",
        "true",
        "false",
        "null",
        "/* comment */ {}",
        "// comment\n{}",
    };

    for (size_t i = 0; i < sizeof(bad_inputs) / sizeof(bad_inputs[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        facet_status_t st = facet_manifest_parse(facet_slice_from_cstr(bad_inputs[i]),
                                           &arena, &manifest, &err);
        ASSERT_EQ_MSG(st, FACET_ERR_MANIFEST, bad_inputs[i]);
        ASSERT_EQ(err.code, FACET_ERR_MANIFEST);
        ASSERT_EQ(manifest.count, (size_t)0);
        ASSERT_TRUE(manifest.entries == NULL);

        facet_arena_destroy(&arena);
    }
}

UTEST(manifest_parse, reject_non_string_values) {
    static const char *const bad_values[] = {
        "{\"/assets/a.css\": {}}",
        "{\"/assets/a.css\": {\"nested\": \"/assets-rev/a.css\"}}",
        "{\"/assets/a.css\": []}",
        "{\"/assets/a.css\": [\"/assets-rev/a.css\"]}",
        "{\"/assets/a.css\": 42}",
        "{\"/assets/a.css\": 3.14}",
        "{\"/assets/a.css\": true}",
        "{\"/assets/a.css\": false}",
        "{\"/assets/a.css\": null}",
    };

    for (size_t i = 0; i < sizeof(bad_values) / sizeof(bad_values[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ_MSG(facet_manifest_parse(facet_slice_from_cstr(bad_values[i]),
                                        &arena, &manifest, &err),
                      FACET_ERR_MANIFEST,
                      bad_values[i]);
        ASSERT_EQ(manifest.count, (size_t)0);

        facet_arena_destroy(&arena);
    }
}

UTEST(manifest_parse, reject_duplicate_keys) {
    static const char *const dup_cases[] = {
        "{\"/assets/a.css\": \"/assets-rev/1.css\", \"/assets/a.css\": \"/assets-rev/2.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/1.css\", \"/assets/a.css\": \"/assets-rev/1.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/1.css\", \"\\/assets\\/a.css\": \"/assets-rev/2.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/1.css\", \"/assets/\\u0061.css\": \"/assets-rev/2.css\"}",
    };

    for (size_t i = 0; i < sizeof(dup_cases) / sizeof(dup_cases[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ_MSG(facet_manifest_parse(facet_slice_from_cstr(dup_cases[i]),
                                        &arena, &manifest, &err),
                      FACET_ERR_MANIFEST,
                      dup_cases[i]);
        ASSERT_EQ(manifest.count, (size_t)0);

        facet_arena_destroy(&arena);
    }
}

UTEST(manifest_parse, reject_embedded_nul_and_invalid_utf8) {
    static const char *const escaped_cases[] = {
        "{\"/assets/a\\u0000b.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/a\\u0000b.css\"}",
        "{\"/assets/\\uD800.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/\\uDC00.css\"}",
    };

    for (size_t i = 0; i < sizeof(escaped_cases) / sizeof(escaped_cases[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ_MSG(facet_manifest_parse(facet_slice_from_cstr(escaped_cases[i]),
                                        &arena, &manifest, &err),
                      FACET_ERR_MANIFEST,
                      escaped_cases[i]);
        facet_arena_destroy(&arena);
    }

    /* Raw invalid UTF-8 bytes and raw NUL bytes. */
    const uint8_t raw_invalid_utf8_key[] = {
        '{', '"', '/', 'a', '/', 0xFFu, '.', 'c', 's', 's', '"', ':',
        '"', '/', 'r', '/', 'a', '.', 'c', 's', 's', '"', '}'
    };
    const uint8_t raw_invalid_utf8_val[] = {
        '{', '"', '/', 'a', '/', 'b', '.', 'c', 's', 's', '"', ':',
        '"', '/', 'r', '/', 0xC0u, 0xAFu, '.', 'c', 's', 's', '"', '}'
    };
    const uint8_t raw_truncated_utf8[] = {
        '{', '"', '/', 'a', '/', 0xE2u, 0x82u, '"', ':',
        '"', '/', 'r', '/', 'a', '"', '}'
    };
    const uint8_t raw_nul_byte[] = {
        '{', '"', '/', 'a', 0x00u, 'b', '"', ':', '"', '/', 'r', '/', 'a', '"', '}'
    };

    const facet_slice_t raw_cases[] = {
        facet_slice_from_bytes(raw_invalid_utf8_key, sizeof(raw_invalid_utf8_key)),
        facet_slice_from_bytes(raw_invalid_utf8_val, sizeof(raw_invalid_utf8_val)),
        facet_slice_from_bytes(raw_truncated_utf8, sizeof(raw_truncated_utf8)),
        facet_slice_from_bytes(raw_nul_byte, sizeof(raw_nul_byte)),
    };

    for (size_t i = 0; i < sizeof(raw_cases) / sizeof(raw_cases[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ(facet_manifest_parse(raw_cases[i], &arena, &manifest, &err), FACET_ERR_MANIFEST);
        facet_arena_destroy(&arena);
    }
}

/* -------------------------------------------------------------------------
 * Source key and revved value validation tests
 * ------------------------------------------------------------------------- */

UTEST(manifest_parse, reject_invalid_source_keys) {
    static const char *const bad_keys[] = {
        "{\"\": \"/assets-rev/a.css\"}",
        "{\"/\": \"/assets-rev/a.css\"}",
        "{\"//\": \"/assets-rev/a.css\"}",
        "{\"//cdn.example.com/a.css\": \"/assets-rev/a.css\"}",
        "{\"assets/app.css\": \"/assets-rev/a.css\"}",
        "{\"./assets/app.css\": \"/assets-rev/a.css\"}",
        "{\"http://fonts.googleapis.com/css2?family=Inter\": \"/assets-rev/a.css\"}",
        "{\"HTTPS://fonts.googleapis.com/css2\": \"/assets-rev/a.css\"}",
        "{\"ftp://example.com/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://\": \"/assets-rev/a.css\"}",
        "{\"https:///a.css\": \"/assets-rev/a.css\"}",
        "{\"https://?q=1\": \"/assets-rev/a.css\"}",
        "{\"https://#frag\": \"/assets-rev/a.css\"}",
        "{\"https://:443/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://example.com:/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://example.com:abc/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://bad host/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://bad\\\\host/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://user@example.com/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://[]/a.css\": \"/assets-rev/a.css\"}",
        "{\"https://[::1/a.css\": \"/assets-rev/a.css\"}",
        "{\"/../app.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/../app.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/..\": \"/assets-rev/a.css\"}",
        "{\"/assets/app.css?v=1\": \"/assets-rev/a.css\"}",
        "{\"/assets/app.css#hash\": \"/assets-rev/a.css\"}",
        "{\"/assets\\\\app.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a\\tb.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a\\nb.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a\\u001fb.css\": \"/assets-rev/a.css\"}",
        "{\"/assets/a\\u007fb.css\": \"/assets-rev/a.css\"}",
        "{\"https://example.com/a\\u0001b\": \"/assets-rev/a.css\"}",
        "{\"https://example.com/a\\u007fb\": \"/assets-rev/a.css\"}",
    };

    for (size_t i = 0; i < sizeof(bad_keys) / sizeof(bad_keys[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ_MSG(facet_manifest_parse(facet_slice_from_cstr(bad_keys[i]),
                                        &arena, &manifest, &err),
                      FACET_ERR_MANIFEST,
                      bad_keys[i]);
        facet_arena_destroy(&arena);
    }
}

UTEST(manifest_parse, reject_invalid_revved_values) {
    static const char *const bad_vals[] = {
        "{\"/assets/a.css\": \"\"}",
        "{\"/assets/a.css\": \"/\"}",
        "{\"/assets/a.css\": \".\"}",
        "{\"/assets/a.css\": \"./\"}",
        "{\"/assets/a.css\": \"//cdn.example.com/a.css\"}",
        "{\"/assets/a.css\": \"https://cdn.example.com/a.css\"}",
        "{\"/assets/a.css\": \"http://cdn.example.com/a.css\"}",
        "{\"/assets/a.css\": \"file:///etc/passwd\"}",
        "{\"/assets/a.css\": \"../a.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/../a.css\"}",
        "{\"/assets/a.css\": \"assets-rev/..\"}",
        "{\"/assets/a.css\": \"/assets-rev/a.css?v=1\"}",
        "{\"/assets/a.css\": \"assets-rev/a.css#frag\"}",
        "{\"/assets/a.css\": \"/assets-rev\\\\a.css\"}",
        "{\"/assets/a.css\": \"assets-rev\\\\a.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/a\\tb.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/a\\nb.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/a\\u0001b.css\"}",
        "{\"/assets/a.css\": \"/assets-rev/a\\u007fb.css\"}",
    };

    for (size_t i = 0; i < sizeof(bad_vals) / sizeof(bad_vals[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_manifest_t manifest;
        facet_err_t err;

        ASSERT_EQ_MSG(facet_manifest_parse(facet_slice_from_cstr(bad_vals[i]),
                                        &arena, &manifest, &err),
                      FACET_ERR_MANIFEST,
                      bad_vals[i]);
        facet_arena_destroy(&arena);
    }
}

/* -------------------------------------------------------------------------
 * File loading tests
 * ------------------------------------------------------------------------- */

UTEST(manifest_load_file, temp_file_and_errors) {
    char tmp_path[] = "/tmp/facet_test_manifest_XXXXXX";
    int fd = mkstemp(tmp_path);
    ASSERT_TRUE(fd >= 0);

    const char *content =
        "{\n"
        "  \"/assets/app.css\": \"/assets-rev/app.1f81c53a.css\",\n"
        "  \"https://fonts.googleapis.com/css2?family=Inter\": \"/assets-rev/inter.aabbccdd.css\"\n"
        "}\n";
    size_t content_len = strlen(content);
    ssize_t written = write(fd, content, content_len);
    ASSERT_EQ((size_t)written, content_len);
    ASSERT_EQ(close(fd), 0);

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_manifest_t manifest;
    facet_err_t err;

    ASSERT_EQ(facet_manifest_load_file(tmp_path, &arena, &manifest, &err), FACET_OK);
    ASSERT_EQ(manifest.count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(manifest.entries[0].source_key,
                            facet_slice_from_cstr("/assets/app.css")));
    ASSERT_TRUE(manifest.entries[1].is_external);

    ASSERT_EQ(unlink(tmp_path), 0);

    /* Nonexistent file -> FACET_ERR_IO. */
    ASSERT_EQ(facet_manifest_load_file("/tmp/facet_definitely_does_not_exist_987654321.json",
                                    &arena, &manifest, &err),
              FACET_ERR_IO);
    ASSERT_EQ(err.code, FACET_ERR_IO);

    /* Directory path -> FACET_ERR_IO. */
    ASSERT_EQ(facet_manifest_load_file("/tmp", &arena, &manifest, &err), FACET_ERR_IO);
    ASSERT_EQ(err.code, FACET_ERR_IO);

    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * Deterministic sorted pretty-printed JSON emitter tests
 * ------------------------------------------------------------------------- */

UTEST(manifest_emit, empty_manifest_emits_empty_object_with_newline) {
    facet_buf_t out;
    facet_buf_init(&out);
    facet_err_t err;

    ASSERT_EQ(facet_manifest_emit(NULL, 0, &out, &err), FACET_OK);
    ASSERT_EQ(err.code, FACET_OK);
    ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&out), facet_slice_from_cstr("{}\n")));
    ASSERT_EQ(out.data[out.len], (uint8_t)'\0');

    facet_buf_free(&out);
}

UTEST(manifest_emit, deterministic_byte_sorted_pretty_json_unescaped_slashes) {
    /* Deliberately unsorted input exercising byte-order tie-breaking, case, and UTF-8. */
    const facet_manifest_entry_t entries[] = {
        {
            facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter"),
            facet_slice_from_cstr("/assets-rev/inter.11111111.css"),
            facet_slice_from_cstr("https://cdn.example.com/prod/inter.11111111.css"),
            true
        },
        {
            facet_slice_from_cstr("/assets/app.css.map"),
            facet_slice_from_cstr("/assets-rev/app.1f81c53a.css.map"),
            facet_slice_from_cstr("https://cdn.example.com/prod/app.1f81c53a.css.map"),
            false
        },
        {
            facet_slice_from_cstr("/assets/app.css"),
            facet_slice_from_cstr("/assets-rev/app.1f81c53a.css"),
            facet_slice_from_cstr("https://cdn.example.com/prod/app.1f81c53a.css"),
            false
        },
        {
            facet_slice_from_cstr("/assets/Zebra.webp"),
            facet_slice_from_cstr("/assets-rev/Zebra.e15d28a4.webp"),
            facet_slice_from_cstr("https://media.example.com/prod/Zebra.e15d28a4.webp"),
            false
        },
        {
            facet_slice_from_cstr("/assets/\xC3\xA9.svg"),
            facet_slice_from_cstr("/assets-rev/e.deadbeef.svg"),
            facet_slice_from_cstr("https://media.example.com/prod/%C3%A9.deadbeef.svg"),
            false
        },
    };

    facet_buf_t out;
    facet_buf_init(&out);
    facet_err_t err;

    ASSERT_EQ(facet_manifest_emit(entries, sizeof(entries) / sizeof(entries[0]), &out, &err),
              FACET_OK);
    ASSERT_EQ(err.code, FACET_OK);

    /*
     * Expected raw UTF-8 byte order:
     *   "/assets/Zebra.webp" (0x5A 'Z')
     *   "/assets/app.css" (0x61 'a', shorter prefix)
     *   "/assets/app.css.map" (0x61 'a', longer)
     *   "/assets/\xC3\xA9.svg" (0xC3 > 0x7F)
     *   "https://fonts.googleapis.com/css2?family=Inter" (0x68 'h' > 0x2F '/')
     */
    const char *expected =
        "{\n"
        "    \"/assets/Zebra.webp\": \"https://media.example.com/prod/Zebra.e15d28a4.webp\",\n"
        "    \"/assets/app.css\": \"https://cdn.example.com/prod/app.1f81c53a.css\",\n"
        "    \"/assets/app.css.map\": \"https://cdn.example.com/prod/app.1f81c53a.css.map\",\n"
        "    \"/assets/\xC3\xA9.svg\": \"https://media.example.com/prod/%C3%A9.deadbeef.svg\",\n"
        "    \"https://fonts.googleapis.com/css2?family=Inter\": \"https://cdn.example.com/prod/inter.11111111.css\"\n"
        "}\n";

    ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&out), facet_slice_from_cstr(expected)));
    /* Verify '/' is not escaped anywhere in output. */
    ASSERT_TRUE(strstr((const char *)out.data, "\\/") == NULL);
    /* Verify caller's const input array order was not mutated. */
    ASSERT_TRUE(facet_slice_eq(entries[0].source_key,
                            facet_slice_from_cstr("https://fonts.googleapis.com/css2?family=Inter")));

    facet_buf_free(&out);
}

UTEST(manifest_emit, roundtrip_fallback_to_revved_path) {
    const char *json =
        "{\"/assets/b.js\": \"/assets-rev/b.222.js\", \"/assets/a.js\": \"/assets-rev/a.111.js\"}";

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_manifest_t parsed;
    facet_err_t err;

    ASSERT_EQ(facet_manifest_parse(facet_slice_from_cstr(json), &arena, &parsed, &err), FACET_OK);

    facet_buf_t emitted;
    facet_buf_init(&emitted);
    ASSERT_EQ(facet_manifest_emit(parsed.entries, parsed.count, &emitted, &err), FACET_OK);

    const char *expected =
        "{\n"
        "    \"/assets/a.js\": \"/assets-rev/a.111.js\",\n"
        "    \"/assets/b.js\": \"/assets-rev/b.222.js\"\n"
        "}\n";
    ASSERT_TRUE(facet_slice_eq(facet_buf_as_slice(&emitted), facet_slice_from_cstr(expected)));

    /* Re-parse emitted output and confirm stability. */
    facet_manifest_t reparsed;
    ASSERT_EQ(facet_manifest_parse(facet_buf_as_slice(&emitted), &arena, &reparsed, &err), FACET_OK);
    ASSERT_EQ(reparsed.count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(reparsed.entries[0].source_key, facet_slice_from_cstr("/assets/a.js")));
    ASSERT_TRUE(facet_slice_eq(reparsed.entries[1].source_key, facet_slice_from_cstr("/assets/b.js")));

    facet_buf_free(&emitted);
    facet_arena_destroy(&arena);
}

UTEST_MAIN()
