#include "config.h"

#include "utest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CANARY "SUPER_SECRET_TOKEN_9999"

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static bool configs_equal(const facet_config_t *a, const facet_config_t *b) {
    if (!facet_slice_eq(a->src_dir, b->src_dir)) return false;
    if (!facet_slice_eq(a->rev_dir, b->rev_dir)) return false;
    if (a->allow_http != b->allow_http) return false;
    if (!facet_slice_eq(a->default_destination, b->default_destination)) return false;
    if (a->default_dest_index != b->default_dest_index) return false;

    if (a->rewrite_ext_count != b->rewrite_ext_count) return false;
    for (size_t i = 0; i < a->rewrite_ext_count; i++) {
        if (!facet_slice_eq(a->rewrite_exts[i], b->rewrite_exts[i])) return false;
    }

    if (a->exclude_dir_count != b->exclude_dir_count) return false;
    for (size_t i = 0; i < a->exclude_dir_count; i++) {
        if (!facet_slice_eq(a->exclude_dirs[i], b->exclude_dirs[i])) return false;
    }

    if (a->dest_count != b->dest_count) return false;
    for (size_t i = 0; i < a->dest_count; i++) {
        const facet_dest_t *da = &a->destinations[i];
        const facet_dest_t *db = &b->destinations[i];
        if (!facet_slice_eq(da->name, db->name)) return false;
        if (!facet_slice_eq(da->base_url, db->base_url)) return false;
        if (da->path_layout != db->path_layout) return false;
        if (!facet_slice_eq(da->strip_prefix, db->strip_prefix)) return false;
        if (da->encode_paths != db->encode_paths) return false;
    }

    if (a->route_count != b->route_count) return false;
    for (size_t i = 0; i < a->route_count; i++) {
        const facet_route_t *ra = &a->routes[i];
        const facet_route_t *rb = &b->routes[i];
        if (!facet_slice_eq(ra->destination, rb->destination)) return false;
        if (ra->dest_index != rb->dest_index) return false;
        if (ra->pattern_count != rb->pattern_count) return false;
        for (size_t j = 0; j < ra->pattern_count; j++) {
            if (!facet_slice_eq(ra->patterns[j], rb->patterns[j])) return false;
        }
    }

    return true;
}

static bool write_text_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return false;
    }
    size_t len = strlen(content);
    bool ok = (len == 0) || (fwrite(content, 1, len, fp) == len);
    if (fclose(fp) != 0) {
        ok = false;
    }
    return ok;
}

/* -------------------------------------------------------------------------
 * PRD §5.2 exact schema equivalence across TOML, YAML, and JSON
 * ------------------------------------------------------------------------- */

static const char *const PRD_TOML =
    "src_dir = \"assets\"\n"
    "rev_dir = \"assets-rev\"\n"
    "rewrite_extensions = [\n"
    "  \".css\", \".html\", \".js\", \".json\", \".mjs\", \".svg\", \".toml\", \".webmanifest\", \".xml\"\n"
    "]\n"
    "default_destination = \"static\"\n"
    "\n"
    "[destinations.static]\n"
    "base_url = \"https://cdn.example.com/site/prod/assets-rev/\"\n"
    "path_layout = \"flatten\"\n"
    "encode_paths = true\n"
    "\n"
    "[destinations.media]\n"
    "base_url = \"https://media.example.com/site/prod/\"\n"
    "path_layout = \"strip_prefix\"\n"
    "strip_prefix = \"/assets-rev/\"\n"
    "encode_paths = true\n"
    "\n"
    "[destinations.primary_origin]\n"
    "base_url = \"https://www.example.com/assets-rev/\"\n"
    "path_layout = \"strip_prefix\"\n"
    "strip_prefix = \"/assets-rev/\"\n"
    "encode_paths = true\n"
    "\n"
    "[[routes]]\n"
    "match = [\"**/*.webp\", \"**/*.avif\", \"**/*.png\", \"**/*.jpg\", \"**/*.jpeg\"]\n"
    "destination = \"media\"\n"
    "\n"
    "[[routes]]\n"
    "match = [\"**/*.woff2\", \"**/*.woff\"]\n"
    "destination = \"primary_origin\"\n"
    "\n"
    "[targets.prod]\n"
    "[targets.prod.destinations.static]\n"
    "base_url = \"https://cdn.example.com/site/prod/assets-rev/\"\n"
    "[targets.prod.destinations.media]\n"
    "base_url = \"https://media.example.com/site/prod/\"\n"
    "[targets.prod.destinations.primary_origin]\n"
    "base_url = \"https://www.example.com/assets-rev/\"\n"
    "\n"
    "[targets.dev]\n"
    "[targets.dev.destinations.static]\n"
    "base_url = \"https://cdn-dev.example.com/site/dev/assets-rev/\"\n"
    "[targets.dev.destinations.media]\n"
    "base_url = \"https://media-dev.example.com/site/dev/\"\n"
    "[targets.dev.destinations.primary_origin]\n"
    "base_url = \"https://dev.example.com/assets-rev/\"\n"
    "\n"
    "[targets.failover]\n"
    "[targets.failover.destinations.static]\n"
    "base_url = \"https://backup-cdn.example.net/site/prod/assets-rev/\"\n"
    "[targets.failover.destinations.media]\n"
    "base_url = \"https://backup-cdn.example.net/site/prod/media/\"\n"
    "[targets.failover.destinations.primary_origin]\n"
    "base_url = \"https://www.example.com/assets-rev/\"\n";

static const char *const PRD_YAML =
    "src_dir: assets\n"
    "rev_dir: assets-rev\n"
    "rewrite_extensions:\n"
    "  - .css\n"
    "  - .html\n"
    "  - .js\n"
    "  - .json\n"
    "  - .mjs\n"
    "  - .svg\n"
    "  - .toml\n"
    "  - .webmanifest\n"
    "  - .xml\n"
    "default_destination: static\n"
    "destinations:\n"
    "  static:\n"
    "    base_url: https://cdn.example.com/site/prod/assets-rev/\n"
    "    path_layout: flatten\n"
    "    encode_paths: true\n"
    "  media:\n"
    "    base_url: https://media.example.com/site/prod/\n"
    "    path_layout: strip_prefix\n"
    "    strip_prefix: /assets-rev/\n"
    "    encode_paths: true\n"
    "  primary_origin:\n"
    "    base_url: https://www.example.com/assets-rev/\n"
    "    path_layout: strip_prefix\n"
    "    strip_prefix: /assets-rev/\n"
    "    encode_paths: true\n"
    "routes:\n"
    "  - match:\n"
    "      - \"**/*.webp\"\n"
    "      - \"**/*.avif\"\n"
    "      - \"**/*.png\"\n"
    "      - \"**/*.jpg\"\n"
    "      - \"**/*.jpeg\"\n"
    "    destination: media\n"
    "  - match: [\"**/*.woff2\", \"**/*.woff\"]\n"
    "    destination: primary_origin\n"
    "targets:\n"
    "  prod:\n"
    "    destinations:\n"
    "      static:\n"
    "        base_url: https://cdn.example.com/site/prod/assets-rev/\n"
    "      media:\n"
    "        base_url: https://media.example.com/site/prod/\n"
    "      primary_origin:\n"
    "        base_url: https://www.example.com/assets-rev/\n"
    "  dev:\n"
    "    destinations:\n"
    "      static:\n"
    "        base_url: https://cdn-dev.example.com/site/dev/assets-rev/\n"
    "      media:\n"
    "        base_url: https://media-dev.example.com/site/dev/\n"
    "      primary_origin:\n"
    "        base_url: https://dev.example.com/assets-rev/\n"
    "  failover:\n"
    "    destinations:\n"
    "      static:\n"
    "        base_url: https://backup-cdn.example.net/site/prod/assets-rev/\n"
    "      media:\n"
    "        base_url: https://backup-cdn.example.net/site/prod/media/\n"
    "      primary_origin:\n"
    "        base_url: https://www.example.com/assets-rev/\n";

static const char *const PRD_JSON =
    "{\n"
    "  \"src_dir\": \"assets\",\n"
    "  \"rev_dir\": \"assets-rev\",\n"
    "  \"rewrite_extensions\": [\".css\", \".html\", \".js\", \".json\", \".mjs\", \".svg\", \".toml\", \".webmanifest\", \".xml\"],\n"
    "  \"default_destination\": \"static\",\n"
    "  \"destinations\": {\n"
    "    \"static\": {\n"
    "      \"base_url\": \"https://cdn.example.com/site/prod/assets-rev/\",\n"
    "      \"path_layout\": \"flatten\",\n"
    "      \"encode_paths\": true\n"
    "    },\n"
    "    \"media\": {\n"
    "      \"base_url\": \"https://media.example.com/site/prod/\",\n"
    "      \"path_layout\": \"strip_prefix\",\n"
    "      \"strip_prefix\": \"/assets-rev/\",\n"
    "      \"encode_paths\": true\n"
    "    },\n"
    "    \"primary_origin\": {\n"
    "      \"base_url\": \"https://www.example.com/assets-rev/\",\n"
    "      \"path_layout\": \"strip_prefix\",\n"
    "      \"strip_prefix\": \"/assets-rev/\",\n"
    "      \"encode_paths\": true\n"
    "    }\n"
    "  },\n"
    "  \"routes\": [\n"
    "    {\"match\": [\"**/*.webp\", \"**/*.avif\", \"**/*.png\", \"**/*.jpg\", \"**/*.jpeg\"], \"destination\": \"media\"},\n"
    "    {\"match\": [\"**/*.woff2\", \"**/*.woff\"], \"destination\": \"primary_origin\"}\n"
    "  ],\n"
    "  \"targets\": {\n"
    "    \"prod\": {\n"
    "      \"destinations\": {\n"
    "        \"static\": {\"base_url\": \"https://cdn.example.com/site/prod/assets-rev/\"},\n"
    "        \"media\": {\"base_url\": \"https://media.example.com/site/prod/\"},\n"
    "        \"primary_origin\": {\"base_url\": \"https://www.example.com/assets-rev/\"}\n"
    "      }\n"
    "    },\n"
    "    \"dev\": {\n"
    "      \"destinations\": {\n"
    "        \"static\": {\"base_url\": \"https://cdn-dev.example.com/site/dev/assets-rev/\"},\n"
    "        \"media\": {\"base_url\": \"https://media-dev.example.com/site/dev/\"},\n"
    "        \"primary_origin\": {\"base_url\": \"https://dev.example.com/assets-rev/\"}\n"
    "      }\n"
    "    },\n"
    "    \"failover\": {\n"
    "      \"destinations\": {\n"
    "        \"static\": {\"base_url\": \"https://backup-cdn.example.net/site/prod/assets-rev/\"},\n"
    "        \"media\": {\"base_url\": \"https://backup-cdn.example.net/site/prod/media/\"},\n"
    "        \"primary_origin\": {\"base_url\": \"https://www.example.com/assets-rev/\"}\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "}\n";

UTEST(config, prd_schema_equivalence_toml_yaml_json) {
    static const char *const target_names[] = {NULL, "prod", "dev", "failover"};

    for (size_t t = 0; t < sizeof(target_names) / sizeof(target_names[0]); t++) {
        facet_cli_overrides_t cli;
        memset(&cli, 0, sizeof(cli));
        cli.target_name = target_names[t];

        facet_arena_t arena;
        facet_arena_init(&arena, 0);

        facet_config_t cfg_toml, cfg_yaml, cfg_json;
        facet_err_t err;

        ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(PRD_TOML), FACET_CFG_FMT_TOML,
                                        "facet.toml", &cli, &arena, &cfg_toml, &err),
                  FACET_OK);
        ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(PRD_YAML), FACET_CFG_FMT_YAML,
                                        "facet.yaml", &cli, &arena, &cfg_yaml, &err),
                  FACET_OK);
        ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(PRD_JSON), FACET_CFG_FMT_JSON,
                                        "facet.json", &cli, &arena, &cfg_json, &err),
                  FACET_OK);

        ASSERT_TRUE(configs_equal(&cfg_toml, &cfg_yaml));
        ASSERT_TRUE(configs_equal(&cfg_toml, &cfg_json));

        /* Spot-check resolved structure. */
        ASSERT_EQ(cfg_toml.dest_count, (size_t)3);
        ASSERT_EQ(cfg_toml.route_count, (size_t)2);
        ASSERT_EQ(cfg_toml.default_dest_index, (size_t)0);
        ASSERT_EQ(cfg_toml.routes[0].dest_index, (size_t)1);
        ASSERT_EQ(cfg_toml.routes[1].dest_index, (size_t)2);
        ASSERT_EQ(cfg_toml.destinations[0].path_layout, FACET_LAYOUT_FLATTEN);
        ASSERT_EQ(cfg_toml.destinations[1].path_layout, FACET_LAYOUT_STRIP_PREFIX);
        ASSERT_TRUE(facet_slice_eq(cfg_toml.destinations[1].strip_prefix,
                                facet_slice_from_cstr("/assets-rev/")));

        if (target_names[t] != NULL && strcmp(target_names[t], "dev") == 0) {
            ASSERT_TRUE(facet_slice_eq(cfg_toml.destinations[0].base_url,
                                    facet_slice_from_cstr("https://cdn-dev.example.com/site/dev/assets-rev/")));
            ASSERT_TRUE(facet_slice_eq(cfg_toml.destinations[1].base_url,
                                    facet_slice_from_cstr("https://media-dev.example.com/site/dev/")));
        } else if (target_names[t] != NULL && strcmp(target_names[t], "failover") == 0) {
            ASSERT_TRUE(facet_slice_eq(cfg_toml.destinations[0].base_url,
                                    facet_slice_from_cstr("https://backup-cdn.example.net/site/prod/assets-rev/")));
            ASSERT_TRUE(facet_slice_eq(cfg_toml.destinations[1].base_url,
                                    facet_slice_from_cstr("https://backup-cdn.example.net/site/prod/media/")));
        }

        facet_arena_destroy(&arena);
    }
}

/* -------------------------------------------------------------------------
 * Auto-discovery priority order & --config -
 * ------------------------------------------------------------------------- */

UTEST(config, autodiscovery_priority_and_disable) {
    char tmpdir[] = "/tmp/facet_cfg_test_XXXXXX";
    ASSERT_TRUE(mkdtemp(tmpdir) != NULL);

    facet_buf_t found;
    facet_buf_init(&found);

    /* Empty directory: nothing discovered. */
    ASSERT_FALSE(facet_config_discover(tmpdir, &found));
    ASSERT_EQ(found.len, (size_t)0);

    char p_project[256], p_json[256], p_yml[256], p_yaml[256], p_toml[256];
    (void)snprintf(p_project, sizeof(p_project), "%s/project.toml", tmpdir);
    (void)snprintf(p_json, sizeof(p_json), "%s/facet.json", tmpdir);
    (void)snprintf(p_yml, sizeof(p_yml), "%s/facet.yml", tmpdir);
    (void)snprintf(p_yaml, sizeof(p_yaml), "%s/facet.yaml", tmpdir);
    (void)snprintf(p_toml, sizeof(p_toml), "%s/facet.toml", tmpdir);

    /* 0. project.toml discovered when no facet.* config exists */
    ASSERT_TRUE(write_text_file(
        p_project,
        "[takeoff.default]\ncdn_base_url = \"https://cdn.example.com/site/prod/assets-rev/\"\n"));
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_project);

    /* 1. facet.json beats project.toml */
    ASSERT_TRUE(write_text_file(p_json, PRD_JSON));
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_json);

    /* 2. facet.yml beats facet.json */
    ASSERT_TRUE(write_text_file(p_yml, PRD_YAML));
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_yml);

    /* 3. facet.yaml beats facet.yml */
    ASSERT_TRUE(write_text_file(p_yaml, PRD_YAML));
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_yaml);

    /* 4. Directory named facet.toml is NOT a regular file -> still facet.yaml */
    ASSERT_EQ(mkdir(p_toml, 0700), 0);
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_yaml);
    ASSERT_EQ(rmdir(p_toml), 0);

    /* 5. Regular file facet.toml beats all */
    ASSERT_TRUE(write_text_file(p_toml, PRD_TOML));
    ASSERT_TRUE(facet_config_discover(tmpdir, &found));
    ASSERT_STREQ((const char *)found.data, p_toml);

    /* Test facet_config_load in tmpdir: auto-discovery vs --config - */
    char old_cwd[512];
    ASSERT_TRUE(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    ASSERT_EQ(chdir(tmpdir), 0);

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    facet_err_t err;

    /* Auto-discovers facet.toml */
    ASSERT_EQ(facet_config_load(NULL, &arena, &cfg, &err), FACET_OK);
    ASSERT_EQ(cfg.dest_count, (size_t)3);
    ASSERT_TRUE(facet_slice_eq(cfg.default_destination, facet_slice_from_cstr("static")));

    /* --config - disables discovery and synthesizes from --cdn */
    facet_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));
    cli.config_path = "-";
    cli.cdn_url = "https://zero.example.com/flat/";
    ASSERT_EQ(facet_config_load(&cli, &arena, &cfg, &err), FACET_OK);
    ASSERT_EQ(cfg.dest_count, (size_t)1);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].name, facet_slice_from_cstr("default")));
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://zero.example.com/flat/")));
    ASSERT_EQ(cfg.destinations[0].path_layout, FACET_LAYOUT_FLATTEN);
    ASSERT_TRUE(cfg.destinations[0].encode_paths);
    ASSERT_EQ(cfg.default_dest_index, (size_t)0);
    ASSERT_EQ(cfg.route_count, (size_t)0);

    /* --config - without --cdn fails fast */
    memset(&cli, 0, sizeof(cli));
    cli.config_path = "-";
    ASSERT_EQ(facet_config_load(&cli, &arena, &cfg, &err), FACET_ERR_CONFIG);

    /* Explicit --config with unsupported extension fails fast */
    memset(&cli, 0, sizeof(cli));
    cli.config_path = "facet.ini";
    ASSERT_EQ(facet_config_load(&cli, &arena, &cfg, &err), FACET_ERR_CONFIG);

    ASSERT_EQ(chdir(old_cwd), 0);

    /* Cleanup temp files */
    (void)unlink(p_toml);
    (void)unlink(p_yaml);
    (void)unlink(p_yml);
    (void)unlink(p_json);
    (void)unlink(p_project);
    (void)rmdir(tmpdir);
    facet_buf_free(&found);
    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * Target isolation & CLI precedence
 * ------------------------------------------------------------------------- */

UTEST(config, target_isolation_and_cli_overrides) {
    const char *toml =
        "src_dir = \"top-src\"\n"
        "rev_dir = \"top-rev\"\n"
        "rewrite_extensions = [\".CSS\", \"html\"]\n"
        "default_destination = \"main\"\n"
        "\n"
        "[destinations.main]\n"
        "base_url = \"https://top.example.com/a/\"\n"
        "path_layout = \"strip_prefix\"\n"
        "strip_prefix = \"/top-rev/\"\n"
        "encode_paths = false\n"
        "\n"
        "[targets.dev]\n"
        "src_dir = \"dev-src\"\n"
        "allow_http = true\n"
        "default_destination = \"local\"\n"
        "[targets.dev.destinations.local]\n"
        "base_url = \"http://127.0.0.1:8080/assets/\"\n"
        "path_layout = \"preserve\"\n"
        "[[targets.dev.routes]]\n"
        "match = [\"**/*.png\"]\n"
        "destination = \"local\"\n"
        "\n"
        "[targets.prod]\n"
        "[targets.prod.destinations.main]\n"
        "base_url = \"https://prod.example.com/v1/\"\n";

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    facet_err_t err;

    /* 1. --target prod is completely isolated from targets.dev */
    facet_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));
    cli.target_name = "prod";

    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(toml), FACET_CFG_FMT_TOML,
                                    "facet.toml", &cli, &arena, &cfg, &err),
              FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.src_dir, facet_slice_from_cstr("top-src")));
    ASSERT_TRUE(facet_slice_eq(cfg.rev_dir, facet_slice_from_cstr("top-rev")));
    ASSERT_FALSE(cfg.allow_http);
    ASSERT_EQ(cfg.dest_count, (size_t)1);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].name, facet_slice_from_cstr("main")));
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://prod.example.com/v1/")));
    ASSERT_EQ(cfg.destinations[0].path_layout, FACET_LAYOUT_STRIP_PREFIX);
    ASSERT_FALSE(cfg.destinations[0].encode_paths);
    ASSERT_EQ(cfg.route_count, (size_t)0);
    ASSERT_EQ(cfg.rewrite_ext_count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(cfg.rewrite_exts[0], facet_slice_from_cstr(".css")));
    ASSERT_TRUE(facet_slice_eq(cfg.rewrite_exts[1], facet_slice_from_cstr(".html")));

    /* 2. --target dev activates dev-only http URL, src_dir, destination, and route */
    cli.target_name = "dev";
    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(toml), FACET_CFG_FMT_TOML,
                                    "facet.toml", &cli, &arena, &cfg, &err),
              FACET_OK);
    ASSERT_TRUE(cfg.allow_http);
    ASSERT_TRUE(facet_slice_eq(cfg.src_dir, facet_slice_from_cstr("dev-src")));
    ASSERT_EQ(cfg.dest_count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(cfg.default_destination, facet_slice_from_cstr("local")));
    ASSERT_EQ(cfg.default_dest_index, (size_t)1);
    ASSERT_EQ(cfg.route_count, (size_t)1);
    ASSERT_EQ(cfg.routes[0].dest_index, (size_t)1);

    /* 3. Unknown --target fails fast */
    cli.target_name = "staging";
    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(toml), FACET_CFG_FMT_TOML,
                                    "facet.toml", &cli, &arena, &cfg, &err),
              FACET_ERR_CONFIG);

    /* 4. CLI overrides beat both target and top-level */
    const char *cli_exts[] = {"HTML", ".MJS"};
    const char *cli_excludes[] = {"./vendor/cache/", "drafts/"};
    memset(&cli, 0, sizeof(cli));
    cli.target_name = "prod";
    cli.src_dir = "./custom/src/";
    cli.rev_dir = "custom/rev/";
    cli.rewrite_exts = cli_exts;
    cli.rewrite_ext_count = 2;
    cli.exclude_dirs = cli_excludes;
    cli.exclude_dir_count = 2;
    cli.has_path_layout = true;
    cli.path_layout = FACET_LAYOUT_FLATTEN;
    cli.allow_http = true;

    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_cstr(toml), FACET_CFG_FMT_TOML,
                                    "facet.toml", &cli, &arena, &cfg, &err),
              FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.src_dir, facet_slice_from_cstr("custom/src")));
    ASSERT_TRUE(facet_slice_eq(cfg.rev_dir, facet_slice_from_cstr("custom/rev")));
    ASSERT_TRUE(cfg.allow_http);
    ASSERT_EQ(cfg.rewrite_ext_count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(cfg.rewrite_exts[0], facet_slice_from_cstr(".html")));
    ASSERT_TRUE(facet_slice_eq(cfg.rewrite_exts[1], facet_slice_from_cstr(".mjs")));
    ASSERT_EQ(cfg.exclude_dir_count, (size_t)2);
    ASSERT_TRUE(facet_slice_eq(cfg.exclude_dirs[0], facet_slice_from_cstr("vendor/cache")));
    ASSERT_TRUE(facet_slice_eq(cfg.exclude_dirs[1], facet_slice_from_cstr("drafts")));
    ASSERT_EQ(cfg.destinations[0].path_layout, FACET_LAYOUT_FLATTEN);
    ASSERT_EQ(cfg.destinations[0].strip_prefix.len, (size_t)0);

    facet_arena_destroy(&arena);
}

/* -------------------------------------------------------------------------
 * Strict schema & semantic rejection tests
 * ------------------------------------------------------------------------- */

UTEST(config, strict_schema_and_validation_rejections) {
    struct bad_case {
        facet_config_format_t fmt;
        const char *text;
        facet_status_t expected;
    };

    static const struct bad_case cases[] = {
        /* Unknown keys */
        {FACET_CFG_FMT_TOML, "unknown = 1\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "unknown: 1\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"unknown\": 1}", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML, "[destinations.a]\nbase_url = \"https://a.com/\"\nfoo = true\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "destinations:\n  a:\n    base_url: https://a.com/\n    foo: true\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"destinations\":{\"a\":{\"base_url\":\"https://a.com/\",\"foo\":true}}}", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML, "[[routes]]\nmatch = [\"*\"]\ndestination = \"a\"\nextra = 1\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "targets:\n  prod:\n    targets: {}\n", FACET_ERR_CONFIG},

        /* Wrong types */
        {FACET_CFG_FMT_TOML, "allow_http = \"true\"\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "allow_http: \"true\"\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "allow_http: yes\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "src_dir: 123\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "src_dir: true\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "src_dir: null\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"allow_http\": \"true\"}", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"rewrite_extensions\": \".css\"}", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML, "rewrite_extensions = [1, 2]\n", FACET_ERR_CONFIG},

        /* Duplicate keys */
        {FACET_CFG_FMT_TOML, "src_dir = \"a\"\nsrc_dir = \"b\"\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "src_dir: a\nsrc_dir: b\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"src_dir\": \"a\", \"src_dir\": \"b\"}", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "destinations:\n  a:\n    base_url: https://a.com/\n    base_url: https://b.com/\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON, "{\"destinations\":{\"a\":{\"base_url\":\"https://a.com/\",\"base_url\":\"https://b.com/\"}}}", FACET_ERR_CONFIG},

        /* YAML safety: anchors, aliases, non-scalar keys, multi-doc */
        {FACET_CFG_FMT_YAML, "a: &anc\n  x: 1\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "destinations:\n  a: &d\n    base_url: https://a.com/\n  b: *d\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "[a, b]: value\n", FACET_ERR_CONFIG},
        {FACET_CFG_FMT_YAML, "---\ndefault_destination: a\ndestinations:\n  a:\n    base_url: https://a.com/\n---\nsrc_dir: b\n", FACET_ERR_CONFIG},

        /* Undefined destination references */
        {FACET_CFG_FMT_TOML,
         "default_destination = \"missing\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n",
         FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n"
         "[[routes]]\nmatch = [\"**/*.png\"]\ndestination = \"nope\"\n",
         FACET_ERR_CONFIG},

        /* Invalid glob & empty match */
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n"
         "[[routes]]\nmatch = [\"[unclosed\"]\ndestination = \"a\"\n",
         FACET_ERR_ROUTE},
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n"
         "[[routes]]\nmatch = []\ndestination = \"a\"\n",
         FACET_ERR_CONFIG},

        /* Missing base_url / invalid base_url / missing strip_prefix */
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\npath_layout = \"flatten\"\n",
         FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"http://a.com/\"\n",
         FACET_ERR_URL},
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\npath_layout = \"strip_prefix\"\n",
         FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML,
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\npath_layout = \"flatten\"\nstrip_prefix = \"/x/\"\n",
         FACET_ERR_CONFIG},

        /* Invalid directory paths (absolute / traversal) */
        {FACET_CFG_FMT_TOML,
         "src_dir = \"/etc/passwd\"\n"
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n",
         FACET_ERR_CONFIG},
        {FACET_CFG_FMT_TOML,
         "rev_dir = \"../escape\"\n"
         "default_destination = \"a\"\n"
         "[destinations.a]\nbase_url = \"https://a.com/\"\n",
         FACET_ERR_CONFIG},
        {FACET_CFG_FMT_JSON,
         "{\"src_dir\":\"assets/../../etc\",\"default_destination\":\"a\",\"destinations\":{\"a\":{\"base_url\":\"https://a.com/\"}}}",
         FACET_ERR_CONFIG},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_config_t cfg;
        facet_err_t err;

        facet_status_t st = facet_config_parse_bytes(facet_slice_from_cstr(cases[i].text),
                                               cases[i].fmt,
                                               "test_cfg",
                                               NULL,
                                               &arena,
                                               &cfg,
                                               &err);
        ASSERT_EQ_MSG(st, cases[i].expected, cases[i].text);
        ASSERT_NE(err.code, FACET_OK);
        ASSERT_TRUE(err.msg[0] != '\0');
        facet_arena_destroy(&arena);
    }
}

/* -------------------------------------------------------------------------
 * Secret Redaction Canary Suite (TOML, YAML, JSON)
 * ------------------------------------------------------------------------- */

UTEST(config, secret_redaction_canary_never_leaks) {
    struct redaction_case {
        facet_config_format_t fmt;
        const char *label;
        const char *payload;
    };

    static const struct redaction_case cases[] = {
        /* TOML */
        {FACET_CFG_FMT_TOML, "toml unknown key value",
         "api_secret = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml unknown key name",
         CANARY " = \"foo\"\n"},
        {FACET_CFG_FMT_TOML, "toml unrelated table",
         "[aws_credentials]\nsecret_key = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml unknown dest key",
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\n" CANARY " = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml invalid base_url with userinfo",
         "default_destination = \"static\"\n"
         "[destinations.static]\nbase_url = \"https://user:" CANARY "@cdn.example.com/a/\"\n"},
        {FACET_CFG_FMT_TOML, "toml invalid base_url with query",
         "default_destination = \"static\"\n"
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/?token=" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml wrong type bool",
         "allow_http = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml invalid path_layout",
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\npath_layout = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml undefined default_destination",
         "default_destination = \"" CANARY "\"\n"
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\n"},
        {FACET_CFG_FMT_TOML, "toml undefined route destination",
         "default_destination = \"static\"\n"
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\n"
         "[[routes]]\nmatch = [\"**/*.png\"]\ndestination = \"" CANARY "\"\n"},
        {FACET_CFG_FMT_TOML, "toml invalid glob",
         "default_destination = \"static\"\n"
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\n"
         "[[routes]]\nmatch = [\"[" CANARY "\"]\ndestination = \"static\"\n"},
        {FACET_CFG_FMT_TOML, "toml invalid src_dir",
         "src_dir = \"/" CANARY "\"\n"
         "default_destination = \"static\"\n"
         "[destinations.static]\nbase_url = \"https://cdn.example.com/a/\"\n"},
        {FACET_CFG_FMT_TOML, "toml syntax error near secret",
         "src_dir = \"" CANARY "\n"},

        /* YAML */
        {FACET_CFG_FMT_YAML, "yaml unknown key value",
         "api_secret: " CANARY "\n"},
        {FACET_CFG_FMT_YAML, "yaml unknown key name",
         CANARY ": value\n"},
        {FACET_CFG_FMT_YAML, "yaml unrelated table",
         "credentials:\n  token: " CANARY "\n"},
        {FACET_CFG_FMT_YAML, "yaml invalid base_url",
         "default_destination: static\n"
         "destinations:\n  static:\n    base_url: http://" CANARY "@cdn.example.com/a/\n"},
        {FACET_CFG_FMT_YAML, "yaml wrong type bool",
         "allow_http: " CANARY "\n"},
        {FACET_CFG_FMT_YAML, "yaml invalid path_layout",
         "destinations:\n  static:\n    base_url: https://cdn.example.com/a/\n    path_layout: " CANARY "\n"},
        {FACET_CFG_FMT_YAML, "yaml anchor with secret",
         "src_dir: &" CANARY " assets\n"},
        {FACET_CFG_FMT_YAML, "yaml syntax error near secret",
         "src_dir: [" CANARY "\n"},

        /* JSON */
        {FACET_CFG_FMT_JSON, "json unknown key value",
         "{\"api_secret\": \"" CANARY "\"}"},
        {FACET_CFG_FMT_JSON, "json unknown key name",
         "{\"" CANARY "\": \"value\"}"},
        {FACET_CFG_FMT_JSON, "json unrelated object",
         "{\"credentials\": {\"token\": \"" CANARY "\"}}"},
        {FACET_CFG_FMT_JSON, "json invalid base_url",
         "{\"default_destination\":\"s\",\"destinations\":{\"s\":{\"base_url\":\"https://cdn.example.com/" CANARY "#frag\"}}}"},
        {FACET_CFG_FMT_JSON, "json wrong type bool",
         "{\"allow_http\": \"" CANARY "\"}"},
        {FACET_CFG_FMT_JSON, "json invalid path_layout",
         "{\"destinations\":{\"s\":{\"base_url\":\"https://cdn.example.com/a/\",\"path_layout\":\"" CANARY "\"}}}"},
        {FACET_CFG_FMT_JSON, "json undefined destination",
         "{\"default_destination\":\"" CANARY "\",\"destinations\":{\"s\":{\"base_url\":\"https://cdn.example.com/a/\"}}}"},
        {FACET_CFG_FMT_JSON, "json syntax error near secret",
         "{\"src_dir\": \"" CANARY "\", }"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        facet_arena_t arena;
        facet_arena_init(&arena, 0);
        facet_config_t cfg;
        facet_err_t err;

        facet_status_t st = facet_config_parse_bytes(facet_slice_from_cstr(cases[i].payload),
                                               cases[i].fmt,
                                               "secret_test.cfg",
                                               NULL,
                                               &arena,
                                               &cfg,
                                               &err);
        ASSERT_NE_MSG(st, FACET_OK, cases[i].label);
        ASSERT_NE_MSG(err.code, FACET_OK, cases[i].label);
        ASSERT_TRUE_MSG(err.msg[0] != '\0', cases[i].label);
        ASSERT_TRUE_MSG(strstr(err.msg, CANARY) == NULL, err.msg);
        facet_arena_destroy(&arena);
    }
}

UTEST(config, invalid_utf8_and_embedded_nul_rejected) {
    const uint8_t bad_utf8[] = {'s', 'r', 'c', '_', 'd', 'i', 'r', '=', '"', 0xFFu, '"', '\n'};
    const uint8_t json_nul[] = "{\"src_dir\":\"a\\u0000b\"}";
    const uint8_t toml_nul[] = {'s', 'r', 'c', '_', 'd', 'i', 'r', '=', '"', 'a', 0x00u, 'b', '"'};

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    facet_err_t err;

    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_bytes(bad_utf8, sizeof(bad_utf8)),
                                    FACET_CFG_FMT_TOML, "bad.toml", NULL, &arena, &cfg, &err),
              FACET_ERR_CONFIG);
    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_bytes(bad_utf8, sizeof(bad_utf8)),
                                    FACET_CFG_FMT_YAML, "bad.yaml", NULL, &arena, &cfg, &err),
              FACET_ERR_CONFIG);
    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_bytes(json_nul, sizeof(json_nul) - 1),
                                    FACET_CFG_FMT_JSON, "bad.json", NULL, &arena, &cfg, &err),
              FACET_ERR_CONFIG);
    ASSERT_EQ(facet_config_parse_bytes(facet_slice_from_bytes(toml_nul, sizeof(toml_nul)),
                                    FACET_CFG_FMT_TOML, "bad.toml", NULL, &arena, &cfg, &err),
              FACET_ERR_CONFIG);

    facet_arena_destroy(&arena);
}

UTEST(config, project_toml_loading_and_redaction) {
    const char *proj =
        "[takeoff.default]\n"
        "url = \"https://r2ware.dev/\"\n"
        "api_key_env = \"DASH_API_TOKEN\"\n"
        "site = \"pfly\"\n"
        "directory = \"./_site\"\n"
        "cdn_base_url = \"https://cdn.r2ware.dev/pfly/prod/assets-rev/\"\n"
        "\n"
        "[takeoff.dev]\n"
        "url = \"https://r2ware.smart.r2box.dev:8444/\"\n"
        "api_key_env = \"DASH_DEV_API_TOKEN\"\n"
        "site = \"pfly\"\n"
        "directory = \"./_site-dev\"\n"
        "cdn_base_url = \"https://cdn.r2ware.dev/pfly/dev/assets-rev/\"\n"
        "\n"
        "[takeoff.nocdn]\n"
        "url = \"https://r2ware.dev/\"\n"
        "site = \"pfly\"\n"
        "\n"
        "[cdnware]\n"
        "src = \"static-src\"\n"
        "dest = \"static-rev\"\n"
        "google_fonts = true\n"
        "\n"
        "[notifuse]\n"
        "api_url = \"https://mail.r2ware.dev\"\n"
        "secret = \"" CANARY "\"\n";

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    facet_err_t err;

    /* 1. Default target (no --target) selects [takeoff.default] and [cdnware] src/dest */
    ASSERT_EQ(facet_config_parse_project_bytes(facet_slice_from_cstr(proj), "project.toml",
                                            NULL, &arena, &cfg, &err),
              FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.src_dir, facet_slice_from_cstr("static-src")));
    ASSERT_TRUE(facet_slice_eq(cfg.rev_dir, facet_slice_from_cstr("static-rev")));
    ASSERT_EQ(cfg.dest_count, (size_t)1);
    ASSERT_EQ(cfg.default_dest_index, (size_t)0);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://cdn.r2ware.dev/pfly/prod/assets-rev/")));
    ASSERT_EQ(cfg.destinations[0].path_layout, FACET_LAYOUT_STRIP_PREFIX);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].strip_prefix,
                            facet_slice_from_cstr("/static-rev/")));
    ASSERT_TRUE(cfg.destinations[0].encode_paths);

    /* 2. --target dev selects [takeoff.dev], isolated from [takeoff.nocdn] */
    facet_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));
    cli.target_name = "dev";
    ASSERT_EQ(facet_config_parse_project_bytes(facet_slice_from_cstr(proj), "project.toml",
                                            &cli, &arena, &cfg, &err),
              FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://cdn.r2ware.dev/pfly/dev/assets-rev/")));

    /* 3. Missing cdn_base_url fails cleanly without leaking unrelated secrets */
    memset(&cli, 0, sizeof(cli));
    cli.target_name = "nocdn";
    ASSERT_EQ(facet_config_parse_project_bytes(facet_slice_from_cstr(proj), "project.toml",
                                            &cli, &arena, &cfg, &err),
              FACET_ERR_CONFIG);
    ASSERT_TRUE(strstr(err.msg, CANARY) == NULL);

    /* 4. Unknown target fails cleanly without leaking secrets */
    memset(&cli, 0, sizeof(cli));
    cli.target_name = "staging";
    ASSERT_EQ(facet_config_parse_project_bytes(facet_slice_from_cstr(proj), "project.toml",
                                            &cli, &arena, &cfg, &err),
              FACET_ERR_CONFIG);
    ASSERT_TRUE(strstr(err.msg, CANARY) == NULL);

    /* 5. Malformed project.toml with secret canary never leaks canary */
    const char *bad_proj =
        "[takeoff.default]\n"
        "cdn_base_url = \"http://" CANARY "/\"\n"
        "[notifuse]\n"
        "token = \"" CANARY "\"\n";
    ASSERT_EQ(facet_config_parse_project_bytes(facet_slice_from_cstr(bad_proj), "project.toml",
                                            NULL, &arena, &cfg, &err),
              FACET_ERR_URL);
    ASSERT_TRUE(strstr(err.msg, CANARY) == NULL);

    /* 6. Auto-discovery via facet_config_load in a directory containing only project.toml */
    char tmpdir[] = "/tmp/facet_proj_test_XXXXXX";
    ASSERT_TRUE(mkdtemp(tmpdir) != NULL);
    char p_proj[256];
    (void)snprintf(p_proj, sizeof(p_proj), "%s/project.toml", tmpdir);
    ASSERT_TRUE(write_text_file(p_proj, proj));

    char old_cwd[512];
    ASSERT_TRUE(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    ASSERT_EQ(chdir(tmpdir), 0);

    ASSERT_EQ(facet_config_load(NULL, &arena, &cfg, &err), FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://cdn.r2ware.dev/pfly/prod/assets-rev/")));

    memset(&cli, 0, sizeof(cli));
    cli.project_path = p_proj;
    cli.target_name = "dev";
    ASSERT_EQ(facet_config_load(&cli, &arena, &cfg, &err), FACET_OK);
    ASSERT_TRUE(facet_slice_eq(cfg.destinations[0].base_url,
                            facet_slice_from_cstr("https://cdn.r2ware.dev/pfly/dev/assets-rev/")));

    /* --config and --project together rejected */
    cli.config_path = "facet.toml";
    ASSERT_EQ(facet_config_load(&cli, &arena, &cfg, &err), FACET_ERR_CONFIG);

    ASSERT_EQ(chdir(old_cwd), 0);
    (void)unlink(p_proj);
    (void)rmdir(tmpdir);

    facet_arena_destroy(&arena);
}

UTEST_MAIN()
