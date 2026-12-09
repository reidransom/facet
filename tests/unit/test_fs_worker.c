#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#else
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif

#include "arena.h"
#include "config.h"
#include "fs_ops.h"
#include "manifest.h"
#include "scanner.h"
#include "worker.h"

#include "utest.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include "facet_atomic.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* -------------------------------------------------------------------------
 * Test filesystem helpers
 * ------------------------------------------------------------------------- */

static bool test_make_temp_dir(char *buf, size_t cap) {
    int n = snprintf(buf, cap, "/tmp/facet-test-fs-XXXXXX");
    if (n < 0 || (size_t)n >= cap) {
        return false;
    }
    return mkdtemp(buf) != NULL;
}

static void test_rm_rf_fd(int dirfd) {
    int dup_fd = fcntl(dirfd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        return;
    }
    DIR *d = fdopendir(dup_fd);
    if (d == NULL) {
        close(dup_fd);
        return;
    }
    for (;;) {
        struct dirent *de = readdir(d);
        if (de == NULL) {
            break;
        }
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        struct stat st;
        if (fstatat(dirfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd, de->d_name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub < 0 && errno == EACCES &&
                fchmodat(dirfd, de->d_name, 0700, AT_SYMLINK_NOFOLLOW) == 0) {
                sub = openat(dirfd, de->d_name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            }
            if (sub >= 0) {
                (void)fchmod(sub, 0700);
                test_rm_rf_fd(sub);
                close(sub);
            }
            (void)unlinkat(dirfd, de->d_name, AT_REMOVEDIR);
        } else {
            (void)unlinkat(dirfd, de->d_name, 0);
        }
    }
    closedir(d);
}

static void test_rm_rf(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && errno == EACCES) {
        (void)chmod(path, 0700);
        fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    if (fd >= 0) {
        (void)fchmod(fd, 0700);
        test_rm_rf_fd(fd);
        close(fd);
    }
    (void)rmdir(path);
}

static bool test_mkdir_p(const char *path) {
    char tmp[1024];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return false;
    }
    for (size_t i = 1; tmp[i] != '\0'; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            tmp[i] = '/';
        }
    }
    return mkdir(tmp, 0755) == 0 || errno == EEXIST;
}

static bool test_write_file_mode(const char *root,
                                 const char *rel,
                                 const void *data,
                                 size_t len,
                                 mode_t mode) {
    char full[1024];
    int n = snprintf(full, sizeof(full), "%s/%s", root, rel);
    if (n < 0 || (size_t)n >= sizeof(full)) {
        return false;
    }
    char *slash = strrchr(full, '/');
    if (slash != NULL && slash != full) {
        *slash = '\0';
        if (!test_mkdir_p(full)) {
            return false;
        }
        *slash = '/';
    }
    int fd = open(full, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode_t)0600);
    if (fd < 0) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w <= 0) {
            close(fd);
            return false;
        }
        off += (size_t)w;
    }
    if (fchmod(fd, mode) != 0) {
        close(fd);
        return false;
    }
    return close(fd) == 0;
}

static bool test_write_str(const char *root, const char *rel, const char *s, mode_t mode) {
    return test_write_file_mode(root, rel, s, strlen(s), mode);
}

static bool test_read_file(const char *path, facet_buf_t *out) {
    facet_buf_reset(out);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    uint8_t chunk[4096];
    for (;;) {
        ssize_t r = read(fd, chunk, sizeof(chunk));
        if (r < 0) {
            close(fd);
            return false;
        }
        if (r == 0) {
            break;
        }
        if (!facet_buf_append(out, chunk, (size_t)r)) {
            close(fd);
            return false;
        }
    }
    close(fd);
    return facet_buf_append_nul(out);
}

static size_t test_count_prefix_entries(const char *dir, const char *prefix) {
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    size_t count = 0;
    size_t plen = strlen(prefix);
    for (;;) {
        struct dirent *de = readdir(d);
        if (de == NULL) {
            break;
        }
        if (strncmp(de->d_name, prefix, plen) == 0) {
            count++;
        }
    }
    closedir(d);
    return count;
}

static void test_init_default_config(facet_config_t *cfg,
                                     facet_arena_t *arena,
                                     const char *const *exclude_dirs,
                                     size_t exclude_count) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->src_dir = facet_slice_from_cstr("assets");
    cfg->rev_dir = facet_slice_from_cstr("assets-rev");

    static const char *const exts[] = {".css", ".html", ".js", ".json", ".svg"};
    size_t ext_count = sizeof(exts) / sizeof(exts[0]);
    cfg->rewrite_exts = facet_arena_calloc(arena, ext_count, sizeof(facet_slice_t));
    for (size_t i = 0; i < ext_count; i++) {
        cfg->rewrite_exts[i] = facet_slice_from_cstr(exts[i]);
    }
    cfg->rewrite_ext_count = ext_count;

    if (exclude_count > 0) {
        cfg->exclude_dirs = facet_arena_calloc(arena, exclude_count, sizeof(facet_slice_t));
        for (size_t i = 0; i < exclude_count; i++) {
            cfg->exclude_dirs[i] = facet_slice_from_cstr(exclude_dirs[i]);
        }
        cfg->exclude_dir_count = exclude_count;
    }
}

static facet_manifest_t test_make_manifest(facet_arena_t *arena) {
    facet_manifest_t m;
    m.count = 3;
    m.entries = facet_arena_calloc(arena, m.count, sizeof(facet_manifest_entry_t));

    m.entries[0].source_key = facet_slice_from_cstr("/assets/css/app.css");
    m.entries[0].revved_path = facet_slice_from_cstr("/assets-rev/app.1f81c53a.css");
    m.entries[0].target_url = facet_slice_from_cstr("https://cdn.example.com/prod/app.1f81c53a.css");
    m.entries[0].is_external = false;

    m.entries[1].source_key = facet_slice_from_cstr("/assets/images/hero.webp");
    m.entries[1].revved_path = facet_slice_from_cstr("/assets-rev/hero.e15d28a4.webp");
    m.entries[1].target_url = facet_slice_from_cstr("https://media.example.com/prod/hero.e15d28a4.webp");
    m.entries[1].is_external = false;

    m.entries[2].source_key = facet_slice_from_cstr("/assets/js/unused.js");
    m.entries[2].revved_path = facet_slice_from_cstr("/assets-rev/unused.deadbeef.js");
    m.entries[2].target_url = facet_slice_from_cstr("https://cdn.example.com/prod/unused.deadbeef.js");
    m.entries[2].is_external = false;

    return m;
}

/* -------------------------------------------------------------------------
 * 1. Link mode parsing
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, link_mode_parse) {
    facet_link_mode_t m = FACET_LINK_COPY;
    ASSERT_TRUE(facet_link_mode_parse("copy", &m));
    ASSERT_EQ(m, FACET_LINK_COPY);
    ASSERT_STREQ(facet_link_mode_name(m), "copy");

    ASSERT_TRUE(facet_link_mode_parse("hardlink", &m));
    ASSERT_EQ(m, FACET_LINK_HARDLINK);
    ASSERT_STREQ(facet_link_mode_name(m), "hardlink");

    ASSERT_TRUE(facet_link_mode_parse("symlink", &m));
    ASSERT_EQ(m, FACET_LINK_SYMLINK);
    ASSERT_STREQ(facet_link_mode_name(m), "symlink");

    ASSERT_FALSE(facet_link_mode_parse("reflink", &m));
    ASSERT_FALSE(facet_link_mode_parse("", &m));
    ASSERT_FALSE(facet_link_mode_parse(NULL, &m));
}

/* -------------------------------------------------------------------------
 * 2. --out overlap & symlink validation
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, out_overlap_rejection) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char input_dir[512];
    char out_nested_new[512];
    char out_nested_exist[512];
    char out_equal_dot[512];
    char out_sibling_prefix[512];
    char out_symlink[512];
    char out_regfile[512];
    char outside_dir[512];

    snprintf(input_dir, sizeof(input_dir), "%s/site", tmp);
    snprintf(out_nested_new, sizeof(out_nested_new), "%s/site/sub/deep", tmp);
    snprintf(out_nested_exist, sizeof(out_nested_exist), "%s/site/existing-sub", tmp);
    snprintf(out_equal_dot, sizeof(out_equal_dot), "%s/site/nonexistent/..", tmp);
    snprintf(out_sibling_prefix, sizeof(out_sibling_prefix), "%s/site-prod", tmp);
    snprintf(out_symlink, sizeof(out_symlink), "%s/out-link", tmp);
    snprintf(out_regfile, sizeof(out_regfile), "%s/out-file", tmp);
    snprintf(outside_dir, sizeof(outside_dir), "%s/target-dir", tmp);

    ASSERT_TRUE(test_mkdir_p(input_dir));
    ASSERT_TRUE(test_mkdir_p(out_nested_exist));
    ASSERT_TRUE(test_mkdir_p(outside_dir));
    ASSERT_TRUE(test_write_str(tmp, "out-file", "hello", 0644));
    ASSERT_EQ(symlink(outside_dir, out_symlink), 0);

    facet_err_t err;

    /* Equal */
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, input_dir, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_equal_dot, &err), FACET_ERR_SAFETY);

    /* Nested (existing & non-existing) */
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_nested_exist, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_nested_new, &err), FACET_ERR_SAFETY);

    /* Ancestor */
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, tmp, &err), FACET_ERR_SAFETY);

    /* Symlink & non-dir --out */
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_symlink, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_regfile, &err), FACET_ERR_SAFETY);

    /* Valid sibling with matching name prefix */
    ASSERT_EQ(facet_fs_check_out_overlap(input_dir, out_sibling_prefix, &err), FACET_OK);

    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 3. Symlink escape rejection & safe internal symlink preservation
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, symlink_escape_rejection_and_internal_symlink) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site_rel[512];
    char site_abs[512];
    char site_safe[512];
    char out_safe[512];
    char outside_file[512];

    snprintf(site_rel, sizeof(site_rel), "%s/site-rel", tmp);
    snprintf(site_abs, sizeof(site_abs), "%s/site-abs", tmp);
    snprintf(site_safe, sizeof(site_safe), "%s/site-safe", tmp);
    snprintf(out_safe, sizeof(out_safe), "%s/out-safe", tmp);
    snprintf(outside_file, sizeof(outside_file), "%s/secret.txt", tmp);

    ASSERT_TRUE(test_write_str(tmp, "secret.txt", "secret", 0644));

    /* Case A: relative escaping symlink */
    ASSERT_TRUE(test_write_str(site_rel, "sub/index.html", "hi", 0644));
    {
        char link_path[1024];
        snprintf(link_path, sizeof(link_path), "%s/sub/escape.txt", site_rel);
        ASSERT_EQ(symlink("../../secret.txt", link_path), 0);
    }

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_err_t err;
    facet_tree_t tree;

    ASSERT_EQ(facet_fs_discover(site_rel, &cfg, &arena, &tree, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(tree.input_root_fd, -1);

    /* Case B: absolute escaping symlink */
    ASSERT_TRUE(test_write_str(site_abs, "index.html", "hi", 0644));
    {
        char link_path[1024];
        snprintf(link_path, sizeof(link_path), "%s/abs-escape.txt", site_abs);
        ASSERT_EQ(symlink(outside_file, link_path), 0);
    }
    ASSERT_EQ(facet_fs_discover(site_abs, &cfg, &arena, &tree, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(tree.input_root_fd, -1);

    /* Case C: safe internal symlink staying inside input dir */
    ASSERT_TRUE(test_write_str(site_safe, "assets-rev/hero.e15d28a4.webp", "WEBP", 0644));
    ASSERT_TRUE(test_mkdir_p(site_safe));
    {
        char sub_dir[1024];
        char link_path[1024];
        snprintf(sub_dir, sizeof(sub_dir), "%s/sub", site_safe);
        ASSERT_TRUE(test_mkdir_p(sub_dir));
        snprintf(link_path, sizeof(link_path), "%s/sub/alias.webp", site_safe);
        ASSERT_EQ(symlink("../assets-rev/hero.e15d28a4.webp", link_path), 0);
    }
    ASSERT_EQ(facet_fs_discover(site_safe, &cfg, &arena, &tree, &err), FACET_OK);
    ASSERT_EQ(tree.file_count, (size_t)2);

    bool found_symlink = false;
    for (size_t i = 0; i < tree.file_count; i++) {
        if (strcmp((const char *)tree.files[i].rel_path.ptr, "sub/alias.webp") == 0) {
            ASSERT_TRUE(tree.files[i].is_symlink);
            ASSERT_EQ(tree.files[i].kind, FACET_FILE_UNTOUCHED);
            ASSERT_STREQ((const char *)tree.files[i].symlink_target.ptr,
                         "../assets-rev/hero.e15d28a4.webp");
            found_symlink = true;
        }
    }
    ASSERT_TRUE(found_symlink);

    /* Mirror into --out and verify symlink target preserved */
    facet_stage_t stage;
    ASSERT_EQ(facet_fs_stage_begin(out_safe, &tree, &stage, &err), FACET_OK);
    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.mode = FACET_MODE_OUT;
    wopts.link_mode = FACET_LINK_COPY;
    wopts.stage_root_fd = stage.stage_root_fd;
    wopts.max_threads = 2;
    ASSERT_EQ(facet_worker_run(&wopts, NULL, &err), FACET_OK);
    ASSERT_EQ(facet_fs_stage_commit(&stage, &err), FACET_OK);

    char out_link[1024];
    snprintf(out_link, sizeof(out_link), "%s/sub/alias.webp", out_safe);
    struct stat lst;
    ASSERT_EQ(lstat(out_link, &lst), 0);
    ASSERT_TRUE(S_ISLNK(lst.st_mode));
    char target_buf[256];
    ssize_t tlen = readlink(out_link, target_buf, sizeof(target_buf) - 1);
    ASSERT_TRUE(tlen > 0);
    target_buf[tlen] = '\0';
    ASSERT_STREQ(target_buf, "../assets-rev/hero.e15d28a4.webp");

    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 4. File classification & deterministic discovery ordering
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, discover_classification) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    snprintf(site, sizeof(site), "%s/site", tmp);

    ASSERT_TRUE(test_write_str(site, "index.html", "<link>", 0644));
    ASSERT_TRUE(test_write_str(site, "blog/POST.HTML", "<p>", 0644));
    ASSERT_TRUE(test_write_str(site, "robots.txt", "User-agent: *", 0644));
    ASSERT_TRUE(test_write_str(site, "assets/css/app.css", "body{}", 0644));
    ASSERT_TRUE(test_write_str(site, "vendor/lib/mod.js", "export {}", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/app.1f81c53a.css", "url()", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/css/sub/theme.abcd.css", "url()", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/hero.e15d28a4.webp", "BIN", 0644));

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    const char *excludes[] = {"vendor"};
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, excludes, 1);

    facet_tree_t tree;
    facet_err_t err;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);
    ASSERT_EQ(tree.file_count, (size_t)8);

    /* Verify strict lexicographical sort on files & dirs */
    for (size_t i = 1; i < tree.file_count; i++) {
        ASSERT_TRUE(facet_slice_cmp(tree.files[i - 1].rel_path, tree.files[i].rel_path) < 0);
    }
    for (size_t i = 1; i < tree.dir_count; i++) {
        ASSERT_TRUE(facet_slice_cmp(tree.dirs[i - 1].rel_path, tree.dirs[i].rel_path) < 0);
    }

    for (size_t i = 0; i < tree.file_count; i++) {
        const facet_file_entry_t *f = &tree.files[i];
        const char *p = (const char *)f->rel_path.ptr;
        if (strcmp(p, "index.html") == 0 || strcmp(p, "blog/POST.HTML") == 0) {
            ASSERT_EQ(f->kind, FACET_FILE_SITE_REWRITE);
        } else if (strcmp(p, "assets-rev/app.1f81c53a.css") == 0) {
            ASSERT_EQ(f->kind, FACET_FILE_REV_REWRITE);
            ASSERT_EQ(f->rev_subdir.len, (size_t)0);
        } else if (strcmp(p, "assets-rev/css/sub/theme.abcd.css") == 0) {
            ASSERT_EQ(f->kind, FACET_FILE_REV_REWRITE);
            ASSERT_STREQ((const char *)f->rev_subdir.ptr, "css/sub");
        } else {
            ASSERT_EQ(f->kind, FACET_FILE_UNTOUCHED);
        }
    }

    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 5. Staging rollback on mid-run error
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, staging_rollback_on_mid_run_error) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    char out_new[512];
    char out_existing[512];
    snprintf(site, sizeof(site), "%s/site", tmp);
    snprintf(out_new, sizeof(out_new), "%s/out-new", tmp);
    snprintf(out_existing, sizeof(out_existing), "%s/out-existing", tmp);

    ASSERT_TRUE(test_write_str(site, "a.html", "<link href=\"/assets/css/app.css\">", 0644));
    ASSERT_TRUE(test_write_str(site, "b.html", "<link href=\"/assets/css/app.css\">", 0644));
    ASSERT_TRUE(test_write_str(site, "c.html", "no match here", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/hero.e15d28a4.webp", "WEBP", 0644));

    /* Pre-populate an existing --out dir with a sentinel file to verify it is untouched on abort */
    ASSERT_TRUE(test_write_str(out_existing, "sentinel.txt", "original-out", 0644));

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_manifest_t manifest = test_make_manifest(&arena);

    facet_err_t err;
    facet_tree_t tree;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);

    facet_scanner_t *site_sc = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &site_sc, &err), FACET_OK);
    const facet_scanner_t **file_scanners = NULL;
    ASSERT_EQ(facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_sc,
                                            &arena, &file_scanners, &err), FACET_OK);

    /* Case A: non-existent --out */
    facet_stage_t stage;
    ASSERT_EQ(facet_fs_stage_begin(out_new, &tree, &stage, &err), FACET_OK);

    /* Inject a colliding file inside staging so worker fails mid-run with EEXIST */
    ASSERT_TRUE(test_write_str(stage.stage_dir, "b.html", "collision", 0644));

    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.site_scanner = site_sc;
    wopts.file_scanners = file_scanners;
    wopts.mode = FACET_MODE_OUT;
    wopts.link_mode = FACET_LINK_COPY;
    wopts.stage_root_fd = stage.stage_root_fd;
    wopts.max_threads = 4;

    facet_status_t st = facet_worker_run(&wopts, NULL, &err);
    ASSERT_NE(st, FACET_OK);
    facet_fs_stage_abort(&stage);

    /* Zero leftover .facet-stage-* dirs and out_new does not exist */
    ASSERT_EQ(test_count_prefix_entries(tmp, ".facet-stage-"), (size_t)0);
    struct stat st_out;
    ASSERT_NE(stat(out_new, &st_out), 0);
    ASSERT_EQ(errno, ENOENT);

    /* Case B: existing --out stays untouched after abort */
    ASSERT_EQ(facet_fs_stage_begin(out_existing, &tree, &stage, &err), FACET_OK);
    ASSERT_TRUE(test_write_str(stage.stage_dir, "c.html", "collision", 0644));
    wopts.stage_root_fd = stage.stage_root_fd;
    ASSERT_NE(facet_worker_run(&wopts, NULL, &err), FACET_OK);
    facet_fs_stage_abort(&stage);

    ASSERT_EQ(test_count_prefix_entries(tmp, ".facet-stage-"), (size_t)0);
    facet_buf_t buf;
    facet_buf_init(&buf);
    char sentinel_path[1024];
    snprintf(sentinel_path, sizeof(sentinel_path), "%s/sentinel.txt", out_existing);
    ASSERT_TRUE(test_read_file(sentinel_path, &buf));
    ASSERT_STREQ((const char *)buf.data, "original-out");

    facet_buf_free(&buf);
    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 6. --link-mode=copy, hardlink, symlink + existing --out atomic swap
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, link_modes_and_out_swap) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    snprintf(site, sizeof(site), "%s/site", tmp);

    /* Create binary payload > 64KiB with embedded NUL bytes */
    const size_t bin_len = 80000;
    uint8_t *bin_data = malloc(bin_len);
    ASSERT_TRUE(bin_data != NULL);
    for (size_t i = 0; i < bin_len; i++) {
        bin_data[i] = (uint8_t)((i % 251 == 0) ? 0 : (i & 0xFF));
    }

    ASSERT_TRUE(test_write_str(site, "index.html",
                               "<link href=\"/assets/css/app.css\">", 0640));
    ASSERT_TRUE(test_write_str(site, "nomatch.html",
                               "<h1>Static page</h1>", 0755));
    ASSERT_TRUE(test_write_str(site, "assets/css/app.css",
                               "body { background: url('../images/hero.webp'); }", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/app.1f81c53a.css",
                               "body { background: url('./hero.e15d28a4.webp'); }", 0644));
    ASSERT_TRUE(test_write_file_mode(site, "assets-rev/hero.e15d28a4.webp",
                                     bin_data, bin_len, 0644));

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_manifest_t manifest = test_make_manifest(&arena);

    facet_err_t err;
    facet_tree_t tree;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);

    facet_scanner_t *site_sc = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &site_sc, &err), FACET_OK);
    const facet_scanner_t **file_scanners = NULL;
    ASSERT_EQ(facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_sc,
                                            &arena, &file_scanners, &err), FACET_OK);

    struct stat in_index_st, in_nomatch_st, in_bin_st, in_css_st, in_src_st;
    char pbuf[1024];
    snprintf(pbuf, sizeof(pbuf), "%s/index.html", site);
    ASSERT_EQ(stat(pbuf, &in_index_st), 0);
    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", site);
    ASSERT_EQ(stat(pbuf, &in_nomatch_st), 0);
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", site);
    ASSERT_EQ(stat(pbuf, &in_bin_st), 0);
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/app.1f81c53a.css", site);
    ASSERT_EQ(stat(pbuf, &in_css_st), 0);
    snprintf(pbuf, sizeof(pbuf), "%s/assets/css/app.css", site);
    ASSERT_EQ(stat(pbuf, &in_src_st), 0);

    facet_buf_t rbuf;
    facet_buf_init(&rbuf);

    /* --- Mode 1: copy --- */
    char out_copy[512];
    snprintf(out_copy, sizeof(out_copy), "%s/out-copy", tmp);
    facet_stage_t stage;
    ASSERT_EQ(facet_fs_stage_begin(out_copy, &tree, &stage, &err), FACET_OK);
    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.site_scanner = site_sc;
    wopts.file_scanners = file_scanners;
    wopts.mode = FACET_MODE_OUT;
    wopts.link_mode = FACET_LINK_COPY;
    wopts.stage_root_fd = stage.stage_root_fd;
    wopts.max_threads = 4;

    facet_worker_stats_t stats;
    ASSERT_EQ(facet_worker_run(&wopts, &stats, &err), FACET_OK);
    ASSERT_EQ(facet_fs_stage_commit(&stage, &err), FACET_OK);
    ASSERT_EQ(stats.files_scanned, (size_t)3);
    ASSERT_EQ(stats.files_rewritten, (size_t)2);
    ASSERT_EQ(stats.files_mirrored, (size_t)3);

    /* Check rewritten contents & permissions */
    snprintf(pbuf, sizeof(pbuf), "%s/index.html", out_copy);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "<link href=\"https://cdn.example.com/prod/app.1f81c53a.css\">");
    struct stat out_st;
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_EQ((unsigned)(out_st.st_mode & 07777u), (unsigned)0640u);
    ASSERT_NE(out_st.st_ino, in_index_st.st_ino);

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/app.1f81c53a.css", out_copy);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "body { background: url('https://media.example.com/prod/hero.e15d28a4.webp'); }");

    /* Check untouched binary (>64KiB with NULs) copied verbatim */
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", out_copy);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_EQ(rbuf.len, bin_len);
    ASSERT_EQ(memcmp(rbuf.data, bin_data, bin_len), 0);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_NE(out_st.st_ino, in_bin_st.st_ino);

    /* Check nomatch permissions preserved */
    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", out_copy);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_EQ((unsigned)(out_st.st_mode & 07777u), (unsigned)0755u);
    ASSERT_NE(out_st.st_ino, in_nomatch_st.st_ino);

    /* --- Mode 2: hardlink --- */
    char out_hard[512];
    snprintf(out_hard, sizeof(out_hard), "%s/out-hard", tmp);
    ASSERT_EQ(facet_fs_stage_begin(out_hard, &tree, &stage, &err), FACET_OK);
    wopts.link_mode = FACET_LINK_HARDLINK;
    wopts.stage_root_fd = stage.stage_root_fd;
    ASSERT_EQ(facet_worker_run(&wopts, NULL, &err), FACET_OK);
    ASSERT_EQ(facet_fs_stage_commit(&stage, &err), FACET_OK);

    /* Untouched binary, src_dir, and zero-match file MUST share st_ino */
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", out_hard);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_EQ(out_st.st_ino, in_bin_st.st_ino);

    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", out_hard);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_EQ(out_st.st_ino, in_nomatch_st.st_ino);

    snprintf(pbuf, sizeof(pbuf), "%s/assets/css/app.css", out_hard);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_EQ(out_st.st_ino, in_src_st.st_ino);

    /* Rewritten files MUST have distinct st_ino */
    snprintf(pbuf, sizeof(pbuf), "%s/index.html", out_hard);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_NE(out_st.st_ino, in_index_st.st_ino);

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/app.1f81c53a.css", out_hard);
    ASSERT_EQ(stat(pbuf, &out_st), 0);
    ASSERT_NE(out_st.st_ino, in_css_st.st_ino);

    /* --- Mode 3: symlink (also exercises overwriting existing --out via swap!) --- */
    char out_sym[512];
    snprintf(out_sym, sizeof(out_sym), "%s/out-sym", tmp);
    ASSERT_TRUE(test_write_str(out_sym, "stale.txt", "stale", 0644));

    ASSERT_EQ(facet_fs_stage_begin(out_sym, &tree, &stage, &err), FACET_OK);
    wopts.link_mode = FACET_LINK_SYMLINK;
    wopts.stage_root_fd = stage.stage_root_fd;
    ASSERT_EQ(facet_worker_run(&wopts, NULL, &err), FACET_OK);
    ASSERT_EQ(facet_fs_stage_commit(&stage, &err), FACET_OK);

    /* Stale file must be gone and no leftover stage/old dirs */
    snprintf(pbuf, sizeof(pbuf), "%s/stale.txt", out_sym);
    ASSERT_NE(stat(pbuf, &out_st), 0);
    ASSERT_EQ(test_count_prefix_entries(tmp, ".facet-stage-"), (size_t)0);
    ASSERT_EQ(test_count_prefix_entries(tmp, ".facet-old-"), (size_t)0);

    /* Untouched binary & zero-match HTML are symlinks; rewritten HTML is regular file */
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", out_sym);
    ASSERT_EQ(lstat(pbuf, &out_st), 0);
    ASSERT_TRUE(S_ISLNK(out_st.st_mode));
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_EQ(rbuf.len, bin_len);

    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", out_sym);
    ASSERT_EQ(lstat(pbuf, &out_st), 0);
    ASSERT_TRUE(S_ISLNK(out_st.st_mode));

    snprintf(pbuf, sizeof(pbuf), "%s/index.html", out_sym);
    ASSERT_EQ(lstat(pbuf, &out_st), 0);
    ASSERT_TRUE(S_ISREG(out_st.st_mode));

    free(bin_data);
    facet_buf_free(&rbuf);
    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 7. --in-place preserves permissions and leaves zero-match files untouched
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, in_place_mode_permissions_and_untouched) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    snprintf(site, sizeof(site), "%s/site", tmp);

    ASSERT_TRUE(test_write_str(site, "index.html",
                               "<link href=\"/assets/css/app.css\">", 0640));
    ASSERT_TRUE(test_write_str(site, "scripts/run.js",
                               "const u = '/assets/images/hero.webp';", 0755));
    ASSERT_TRUE(test_write_str(site, "nomatch.html",
                               "<p>unchanged</p>", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/hero.e15d28a4.webp",
                               "BINARY", 0600));

    struct stat before_nomatch, before_bin;
    char pbuf[1024];
    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", site);
    ASSERT_EQ(stat(pbuf, &before_nomatch), 0);
    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", site);
    ASSERT_EQ(stat(pbuf, &before_bin), 0);

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_manifest_t manifest = test_make_manifest(&arena);

    facet_err_t err;
    facet_tree_t tree;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);

    facet_scanner_t *site_sc = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &site_sc, &err), FACET_OK);
    const facet_scanner_t **file_scanners = NULL;
    ASSERT_EQ(facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_sc,
                                            &arena, &file_scanners, &err), FACET_OK);

    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.site_scanner = site_sc;
    wopts.file_scanners = file_scanners;
    wopts.mode = FACET_MODE_IN_PLACE;
    wopts.stage_root_fd = -1;
    wopts.max_threads = 4;

    facet_worker_stats_t stats;
    ASSERT_EQ(facet_worker_run(&wopts, &stats, &err), FACET_OK);
    ASSERT_EQ(stats.files_rewritten, (size_t)2);

    /* Verify rewritten files kept exact modes and left zero temp files */
    facet_buf_t rbuf;
    facet_buf_init(&rbuf);
    struct stat after_st;

    snprintf(pbuf, sizeof(pbuf), "%s/index.html", site);
    ASSERT_EQ(stat(pbuf, &after_st), 0);
    ASSERT_EQ((unsigned)(after_st.st_mode & 07777u), (unsigned)0640u);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "<link href=\"https://cdn.example.com/prod/app.1f81c53a.css\">");

    snprintf(pbuf, sizeof(pbuf), "%s/scripts/run.js", site);
    ASSERT_EQ(stat(pbuf, &after_st), 0);
    ASSERT_EQ((unsigned)(after_st.st_mode & 07777u), (unsigned)0755u);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "const u = 'https://media.example.com/prod/hero.e15d28a4.webp';");

    /* Verify zero-match & untouched files kept identical st_ino and bytes */
    snprintf(pbuf, sizeof(pbuf), "%s/nomatch.html", site);
    ASSERT_EQ(stat(pbuf, &after_st), 0);
    ASSERT_EQ(after_st.st_ino, before_nomatch.st_ino);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data, "<p>unchanged</p>");

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/hero.e15d28a4.webp", site);
    ASSERT_EQ(stat(pbuf, &after_st), 0);
    ASSERT_EQ(after_st.st_ino, before_bin.st_ino);

    ASSERT_EQ(test_count_prefix_entries(site, ".facet-tmp-"), (size_t)0);

    facet_buf_free(&rbuf);
    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 8. Dry-run mode tracks --strict references without mutating files
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, dry_run_strict_tracking_no_writes) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    snprintf(site, sizeof(site), "%s/site", tmp);
    ASSERT_TRUE(test_write_str(site, "index.html",
                               "<link href=\"/assets/css/app.css\">", 0644));
    ASSERT_TRUE(test_write_str(site, "assets-rev/app.1f81c53a.css",
                               "url('./hero.e15d28a4.webp')", 0644));

    struct stat before_html;
    char pbuf[1024];
    snprintf(pbuf, sizeof(pbuf), "%s/index.html", site);
    ASSERT_EQ(stat(pbuf, &before_html), 0);

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_manifest_t manifest = test_make_manifest(&arena);

    facet_err_t err;
    facet_tree_t tree;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);

    facet_scanner_t *site_sc = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &site_sc, &err), FACET_OK);
    const facet_scanner_t **file_scanners = NULL;
    ASSERT_EQ(facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_sc,
                                            &arena, &file_scanners, &err), FACET_OK);

    FACET_ATOMIC(uint_least8_t) used[3];
    for (size_t i = 0; i < 3; i++) {
        facet_atomic_init(&used[i], 0);
    }

    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.site_scanner = site_sc;
    wopts.file_scanners = file_scanners;
    wopts.mode = FACET_MODE_DRY_RUN;
    wopts.stage_root_fd = -1;
    wopts.entry_used = used;
    wopts.entry_used_count = 3;
    wopts.max_threads = 2;

    ASSERT_EQ(facet_worker_run(&wopts, NULL, &err), FACET_OK);

    /* Entries 0 and 1 referenced; entry 2 unused */
    ASSERT_EQ(facet_atomic_load(&used[0]), (uint_least8_t)1);
    ASSERT_EQ(facet_atomic_load(&used[1]), (uint_least8_t)1);
    ASSERT_EQ(facet_atomic_load(&used[2]), (uint_least8_t)0);

    /* File completely untouched on disk */
    struct stat after_html;
    ASSERT_EQ(stat(pbuf, &after_html), 0);
    ASSERT_EQ(after_html.st_ino, before_html.st_ino);
    facet_buf_t rbuf;
    facet_buf_init(&rbuf);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data, "<link href=\"/assets/css/app.css\">");

    facet_buf_free(&rbuf);
    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 9. Atomic single-file writer (--manifest-out)
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, atomic_manifest_out_writer) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char out_file[512];
    char out_dir[512];
    char out_link[512];
    snprintf(out_file, sizeof(out_file), "%s/manifest.json", tmp);
    snprintf(out_dir, sizeof(out_dir), "%s/a-dir", tmp);
    snprintf(out_link, sizeof(out_link), "%s/a-link", tmp);
    ASSERT_TRUE(test_mkdir_p(out_dir));
    ASSERT_EQ(symlink(out_file, out_link), 0);

    facet_err_t err;
    const char *v1 = "{\n  \"/assets/a.css\": \"https://cdn.example.com/a.css\"\n}\n";
    const char *v2 = "{\n  \"/assets/b.css\": \"https://cdn.example.com/b.css\"\n}\n";

    ASSERT_EQ(facet_fs_write_atomic_file(out_file, facet_slice_from_cstr(v1), 0644, &err), FACET_OK);

    facet_buf_t rbuf;
    facet_buf_init(&rbuf);
    ASSERT_TRUE(test_read_file(out_file, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data, v1);

    /* Atomic overwrite */
    ASSERT_EQ(facet_fs_write_atomic_file(out_file, facet_slice_from_cstr(v2), 0640, &err), FACET_OK);
    ASSERT_TRUE(test_read_file(out_file, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data, v2);
    struct stat st;
    ASSERT_EQ(stat(out_file, &st), 0);
    ASSERT_EQ((unsigned)(st.st_mode & 07777u), (unsigned)0640u);
    ASSERT_EQ(test_count_prefix_entries(tmp, ".facet-tmp-"), (size_t)0);

    /* Reject symlink and directory targets */
    ASSERT_EQ(facet_fs_write_atomic_file(out_link, facet_slice_from_cstr(v1), 0644, &err), FACET_ERR_SAFETY);
    ASSERT_EQ(facet_fs_write_atomic_file(out_dir, facet_slice_from_cstr(v1), 0644, &err), FACET_ERR_SAFETY);

    facet_buf_free(&rbuf);
    test_rm_rf(tmp);
}

/* -------------------------------------------------------------------------
 * 10. Multi-threaded stress test (240+ mixed files, 8 threads, ASan & TSan)
 * ------------------------------------------------------------------------- */

UTEST(fs_worker, multithreaded_stress_240_files) {
    char tmp[256];
    ASSERT_TRUE(test_make_temp_dir(tmp, sizeof(tmp)));

    char site[512];
    char out_dir[512];
    snprintf(site, sizeof(site), "%s/site", tmp);
    snprintf(out_dir, sizeof(out_dir), "%s/out", tmp);

    /* 120 matching site HTML files across nested directories */
    for (int i = 0; i < 120; i++) {
        char rel[128];
        char body[256];
        snprintf(rel, sizeof(rel), "pages/g%d/p%03d.html", i % 6, i);
        snprintf(body, sizeof(body),
                 "<html><link href=\"/assets/css/app.css\"><img src=\"/assets/images/hero.webp?v=%d\"></html>",
                 i);
        ASSERT_TRUE(test_write_str(site, rel, body, 0644));
    }

    /* 40 zero-match site HTML files */
    for (int i = 0; i < 40; i++) {
        char rel[128];
        snprintf(rel, sizeof(rel), "static/no%03d.html", i);
        ASSERT_TRUE(test_write_str(site, rel, "<p>plain content</p>", 0644));
    }

    /* 30 flat revved CSS files + 30 nested revved CSS files */
    for (int i = 0; i < 30; i++) {
        char rel[128];
        snprintf(rel, sizeof(rel), "assets-rev/style%02d.1111.css", i);
        ASSERT_TRUE(test_write_str(site, rel,
                                   "body { background: url('./hero.e15d28a4.webp'); }", 0644));
        snprintf(rel, sizeof(rel), "assets-rev/sub%d/nested%02d.2222.css", i % 3, i);
        ASSERT_TRUE(test_write_str(site, rel,
                                   "body { background: url('../hero.e15d28a4.webp'); }", 0644));
    }

    /* 20 binary revved files + 10 untouched source files */
    const uint8_t bin_blob[] = {0x52, 0x49, 0x46, 0x46, 0x00, 0x01, 0x02, 0x00, 0xFF};
    for (int i = 0; i < 20; i++) {
        char rel[128];
        snprintf(rel, sizeof(rel), "assets-rev/img%02d.abcd.webp", i);
        ASSERT_TRUE(test_write_file_mode(site, rel, bin_blob, sizeof(bin_blob), 0644));
    }
    for (int i = 0; i < 10; i++) {
        char rel[128];
        snprintf(rel, sizeof(rel), "assets/src%02d.css", i);
        ASSERT_TRUE(test_write_str(site, rel, "/* /assets/css/app.css */", 0644));
    }

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_config_t cfg;
    test_init_default_config(&cfg, &arena, NULL, 0);
    facet_manifest_t manifest = test_make_manifest(&arena);

    facet_err_t err;
    facet_tree_t tree;
    ASSERT_EQ(facet_fs_discover(site, &cfg, &arena, &tree, &err), FACET_OK);
    ASSERT_EQ(tree.file_count, (size_t)250);

    facet_scanner_t *site_sc = NULL;
    ASSERT_EQ(facet_scanner_compile_site(&manifest, false, &arena, &site_sc, &err), FACET_OK);
    const facet_scanner_t **file_scanners = NULL;
    ASSERT_EQ(facet_worker_build_file_scanners(&tree, &manifest, cfg.rev_dir, site_sc,
                                            &arena, &file_scanners, &err), FACET_OK);

    FACET_ATOMIC(uint_least8_t) used[3];
    for (size_t i = 0; i < 3; i++) {
        facet_atomic_init(&used[i], 0);
    }

    facet_stage_t stage;
    ASSERT_EQ(facet_fs_stage_begin(out_dir, &tree, &stage, &err), FACET_OK);

    facet_worker_opts_t wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.tree = &tree;
    wopts.site_scanner = site_sc;
    wopts.file_scanners = file_scanners;
    wopts.mode = FACET_MODE_OUT;
    wopts.link_mode = FACET_LINK_HARDLINK;
    wopts.stage_root_fd = stage.stage_root_fd;
    wopts.entry_used = used;
    wopts.entry_used_count = 3;
    wopts.max_threads = 8;

    facet_worker_stats_t stats;
    ASSERT_EQ(facet_worker_run(&wopts, &stats, &err), FACET_OK);
    ASSERT_EQ(facet_fs_stage_commit(&stage, &err), FACET_OK);

    ASSERT_EQ(stats.files_scanned, (size_t)220);   /* 120 + 40 + 30 + 30 */
    ASSERT_EQ(stats.files_rewritten, (size_t)180); /* 120 + 30 + 30 */
    ASSERT_EQ(stats.files_mirrored, (size_t)70);   /* 40 + 20 + 10 */

    ASSERT_EQ(facet_atomic_load(&used[0]), (uint_least8_t)1);
    ASSERT_EQ(facet_atomic_load(&used[1]), (uint_least8_t)1);
    ASSERT_EQ(facet_atomic_load(&used[2]), (uint_least8_t)0);

    /* Spot-check rewritten site, flat revved, nested revved, untouched src, and binary */
    facet_buf_t rbuf;
    facet_buf_init(&rbuf);
    char pbuf[1024];

    for (int i = 0; i < 120; i += 17) {
        char expected[256];
        snprintf(pbuf, sizeof(pbuf), "%s/pages/g%d/p%03d.html", out_dir, i % 6, i);
        snprintf(expected, sizeof(expected),
                 "<html><link href=\"https://cdn.example.com/prod/app.1f81c53a.css\">"
                 "<img src=\"https://media.example.com/prod/hero.e15d28a4.webp?v=%d\"></html>",
                 i);
        ASSERT_TRUE(test_read_file(pbuf, &rbuf));
        ASSERT_STREQ((const char *)rbuf.data, expected);
    }

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/style15.1111.css", out_dir);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "body { background: url('https://media.example.com/prod/hero.e15d28a4.webp'); }");

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/sub2/nested29.2222.css", out_dir);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data,
                 "body { background: url('https://media.example.com/prod/hero.e15d28a4.webp'); }");

    snprintf(pbuf, sizeof(pbuf), "%s/assets/src05.css", out_dir);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_STREQ((const char *)rbuf.data, "/* /assets/css/app.css */");

    snprintf(pbuf, sizeof(pbuf), "%s/assets-rev/img10.abcd.webp", out_dir);
    ASSERT_TRUE(test_read_file(pbuf, &rbuf));
    ASSERT_EQ(rbuf.len, sizeof(bin_blob));
    ASSERT_EQ(memcmp(rbuf.data, bin_blob, sizeof(bin_blob)), 0);

    facet_buf_free(&rbuf);
    facet_tree_close(&tree);
    facet_arena_destroy(&arena);
    test_rm_rf(tmp);
}

UTEST_MAIN()
