#include "facet.h"

#include "cwalk.h"
#include "optparse.h"
#include "stb_ds.h"
#include "tomlc17.h"
#include "utest.h"
#include "yaml.h"
#include "yyjson.h"

#include <string.h>

UTEST(smoke, facet_header) {
    ASSERT_EQ(FACET_OK, 0);
    ASSERT_EQ(FACET_EXIT_OK, 0);
    ASSERT_EQ(FACET_EXIT_ERR, 1);
    ASSERT_EQ(FACET_EXIT_USAGE, 2);
    ASSERT_TRUE(strlen(FACET_VERSION_STRING) > 0);
}

UTEST(smoke, yyjson_parse_and_read) {
    const char *json = "{\"key\":\"/assets-rev/app.abc123.js\"}";
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    ASSERT_TRUE(doc != NULL);

    yyjson_val *root = yyjson_doc_get_root(doc);
    ASSERT_TRUE(yyjson_is_obj(root));

    yyjson_val *val = yyjson_obj_get(root, "key");
    ASSERT_TRUE(yyjson_is_str(val));
    ASSERT_STREQ("/assets-rev/app.abc123.js", yyjson_get_str(val));

    yyjson_doc_free(doc);
}

UTEST(smoke, tomlc17_parse) {
    const char *toml = "src_dir = \"assets\"\nallow_http = false\n";
    toml_result_t res = toml_parse(toml, (int)strlen(toml));
    ASSERT_TRUE(res.ok);

    toml_datum_t src_dir = toml_get(res.toptab, "src_dir");
    ASSERT_EQ(src_dir.type, TOML_STRING);
    ASSERT_STREQ("assets", src_dir.u.s);

    toml_datum_t allow_http = toml_get(res.toptab, "allow_http");
    ASSERT_EQ(allow_http.type, TOML_BOOLEAN);
    ASSERT_FALSE(allow_http.u.boolean);

    toml_free(res);
}

UTEST(smoke, libyaml_event_parse) {
    const char *yaml = "src_dir: assets\n";
    yaml_parser_t parser;
    ASSERT_TRUE(yaml_parser_initialize(&parser) != 0);

    yaml_parser_set_input_string(&parser, (const unsigned char *)yaml, strlen(yaml));

    yaml_event_t event;
    int saw_scalar = 0;
    for (;;) {
        ASSERT_TRUE(yaml_parser_parse(&parser, &event) != 0);
        if (event.type == YAML_SCALAR_EVENT) {
            if (strcmp((const char *)event.data.scalar.value, "assets") == 0) {
                saw_scalar = 1;
            }
        }
        int done = (event.type == YAML_STREAM_END_EVENT);
        yaml_event_delete(&event);
        if (done) {
            break;
        }
    }

    ASSERT_EQ(saw_scalar, 1);
    yaml_parser_delete(&parser);
}

UTEST(smoke, stb_ds_array_and_shmap) {
    int *nums = NULL;
    arrput(nums, 10);
    arrput(nums, 20);
    ASSERT_EQ(arrlen(nums), 2);
    ASSERT_EQ(nums[0], 10);
    ASSERT_EQ(nums[1], 20);
    arrfree(nums);

    struct {
        char *key;
        int value;
    } *map = NULL;
    shput(map, "prod", 42);
    ASSERT_EQ(shget(map, "prod"), 42);
    shfree(map);
}

UTEST(smoke, cwalk_normalize_and_basename) {
    char normalized[128];
    size_t n = cwk_path_normalize("/assets/../assets-rev/app.js", normalized, sizeof(normalized));
    ASSERT_TRUE(n > 0);
    ASSERT_STREQ("/assets-rev/app.js", normalized);

    const char *base = NULL;
    size_t base_len = 0;
    cwk_path_get_basename(normalized, &base, &base_len);
    ASSERT_EQ(base_len, (size_t)6);
    ASSERT_TRUE(strncmp(base, "app.js", base_len) == 0);
}

UTEST(smoke, optparse_long_flags) {
    char arg0[] = "facet";
    char arg1[] = "--target";
    char arg2[] = "prod";
    char arg3[] = "public";
    char *argv[] = {arg0, arg1, arg2, arg3, NULL};

    static const struct optparse_long longopts[] = {
        {"target", 't', OPTPARSE_REQUIRED},
        {0, 0, OPTPARSE_NONE}
    };

    struct optparse options;
    optparse_init(&options, argv);

    int opt = optparse_long(&options, longopts, NULL);
    ASSERT_EQ(opt, 't');
    ASSERT_STREQ("prod", options.optarg);

    opt = optparse_long(&options, longopts, NULL);
    ASSERT_EQ(opt, -1);

    char *pos = optparse_arg(&options);
    ASSERT_TRUE(pos != NULL);
    ASSERT_STREQ("public", pos);
}

UTEST_MAIN()
