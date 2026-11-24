#ifndef PREMAP_FS_OPS_H
#define PREMAP_FS_OPS_H

#include "arena.h"
#include "config.h"
#include "premap.h"

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* -------------------------------------------------------------------------
 * Untouched file mirroring strategy for --out mode
 * ------------------------------------------------------------------------- */

typedef enum {
    PM_LINK_COPY = 0,
    PM_LINK_HARDLINK,
    PM_LINK_SYMLINK
} pm_link_mode_t;

bool pm_link_mode_parse(const char *str, pm_link_mode_t *out);
const char *pm_link_mode_name(pm_link_mode_t mode);

/* -------------------------------------------------------------------------
 * Discovered input tree types
 * ------------------------------------------------------------------------- */

typedef enum {
    PM_FILE_UNTOUCHED = 0,
    PM_FILE_SITE_REWRITE,
    PM_FILE_REV_REWRITE
} pm_file_kind_t;

typedef struct {
    pm_slice_t rel_path; /* Relative to input root, '/' separated, NUL-terminated */
    mode_t mode;         /* Permission bits (st_mode & 07777) */
} pm_dir_entry_t;

typedef struct {
    pm_slice_t rel_path;       /* Relative to input root, '/' separated, NUL-terminated */
    pm_slice_t rev_subdir;     /* PM_FILE_REV_REWRITE only: dir relative to rev_dir ("" if flat) */
    pm_slice_t symlink_target; /* is_symlink only: raw readlinkat target, NUL-terminated */
    mode_t mode;               /* Permission bits (st_mode & 07777) */
    off_t size;                /* File size in bytes (0 for symlinks) */
    pm_file_kind_t kind;
    bool is_symlink;           /* Safe internal symlink staying within input root */
} pm_file_entry_t;

typedef struct {
    pm_dir_entry_t *dirs;
    size_t dir_count;
    pm_file_entry_t *files;
    size_t file_count;
    const char *input_real_path; /* Canonical realpath of input dir (arena-owned) */
    mode_t input_root_mode;      /* Permission bits of input dir */
    int input_root_fd;           /* Open O_RDONLY|O_DIRECTORY|O_CLOEXEC fd, or -1 */
} pm_tree_t;

void pm_tree_init(pm_tree_t *tree);
void pm_tree_close(pm_tree_t *tree);

/* -------------------------------------------------------------------------
 * Input validation, overlap rejection & TOCTOU-resistant tree walk
 * ------------------------------------------------------------------------- */

/*
 * Validates that `input_dir` exists and is a directory, that `out_dir` is not
 * a symlink (and if existing, is a directory), and that `out_dir` does not
 * equal, contain (ancestor), or nest inside `input_dir`.
 */
pm_status_t pm_fs_check_out_overlap(const char *input_dir,
                                    const char *out_dir,
                                    pm_err_t *err);

/*
 * Opens `input_dir` and walks it recursively using openat/fstatat/O_NOFOLLOW.
 * Rejects any symlink whose resolved target escapes `input_dir`, as well as
 * unsupported special files (FIFOs, sockets, devices).
 *
 * Classifies regular files into PM_FILE_SITE_REWRITE, PM_FILE_REV_REWRITE, or
 * PM_FILE_UNTOUCHED according to `config`. Sorts `dirs` and `files`
 * deterministically by `rel_path`. Keeps `tree->input_root_fd` open until
 * `pm_tree_close(tree)`.
 */
pm_status_t pm_fs_discover(const char *input_dir,
                           const pm_config_t *config,
                           pm_arena_t *arena,
                           pm_tree_t *tree,
                           pm_err_t *err);

/* -------------------------------------------------------------------------
 * Atomic --out staging lifecycle
 * ------------------------------------------------------------------------- */

typedef struct {
    char *rel_path;
    mode_t mode;
} pm_stage_dir_mode_t;

typedef struct {
    char *stage_dir;
    char *out_dir;
    char *parent_dir;
    pm_stage_dir_mode_t *deferred_dir_modes;
    size_t deferred_dir_mode_count;
    mode_t root_mode;
    int stage_root_fd;
    bool active;
} pm_stage_t;

void pm_stage_init(pm_stage_t *stage);

/*
 * Creates a sibling `.premap-stage-XXXXXX` staging directory next to `out_dir`
 * and pre-creates the entire discovered directory tree from `tree->dirs` so
 * worker threads never race on directory creation.
 */
pm_status_t pm_fs_stage_begin(const char *out_dir,
                              const pm_tree_t *tree,
                              pm_stage_t *stage,
                              pm_err_t *err);

/*
 * Atomically promotes the staging directory to `out_dir` (performing a safe
 * backup-dir swap if `out_dir` already exists as a directory). Cleans up
 * internal staging resources on both success and failure.
 */
pm_status_t pm_fs_stage_commit(pm_stage_t *stage, pm_err_t *err);

/*
 * Recursively removes the staging directory (if active) and releases resources.
 * Safe to call repeatedly or after `pm_fs_stage_commit`.
 */
void pm_fs_stage_abort(pm_stage_t *stage);

/* -------------------------------------------------------------------------
 * Thread-safe fd-relative file operations (on distinct rel_paths)
 * ------------------------------------------------------------------------- */

pm_status_t pm_fs_read_file_at(int root_fd,
                               const char *rel_path,
                               pm_buf_t *out,
                               pm_err_t *err);

pm_status_t pm_fs_write_file_at(int root_fd,
                                const char *rel_path,
                                pm_slice_t data,
                                mode_t mode,
                                pm_err_t *err);

pm_status_t pm_fs_mirror_file(int src_root_fd,
                              const char *src_real_root,
                              int dst_root_fd,
                              const char *rel_path,
                              mode_t mode,
                              pm_link_mode_t link_mode,
                              pm_err_t *err);

pm_status_t pm_fs_mirror_symlink(int dst_root_fd,
                                 const char *rel_path,
                                 const char *target,
                                 pm_err_t *err);

pm_status_t pm_fs_rewrite_in_place(int root_fd,
                                   const char *rel_path,
                                   pm_slice_t data,
                                   mode_t mode,
                                   pm_err_t *err);

/*
 * Atomically writes `data` to `path` via a sibling temp file + renameat.
 * Rejects if `path` already exists as a symlink or directory.
 */
pm_status_t pm_fs_write_atomic_file(const char *path,
                                    pm_slice_t data,
                                    mode_t mode,
                                    pm_err_t *err);

#endif /* PREMAP_FS_OPS_H */
