#ifndef FACET_FS_OPS_H
#define FACET_FS_OPS_H

#include "arena.h"
#include "config.h"
#include "facet.h"

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* -------------------------------------------------------------------------
 * Untouched file mirroring strategy for --out mode
 * ------------------------------------------------------------------------- */

typedef enum {
    FACET_LINK_COPY = 0,
    FACET_LINK_HARDLINK,
    FACET_LINK_SYMLINK
} facet_link_mode_t;

bool facet_link_mode_parse(const char *str, facet_link_mode_t *out);
const char *facet_link_mode_name(facet_link_mode_t mode);

/* -------------------------------------------------------------------------
 * Discovered input tree types
 * ------------------------------------------------------------------------- */

typedef enum {
    FACET_FILE_UNTOUCHED = 0,
    FACET_FILE_SITE_REWRITE,
    FACET_FILE_REV_REWRITE
} facet_file_kind_t;

typedef struct {
    facet_slice_t rel_path; /* Relative to input root, '/' separated, NUL-terminated */
    mode_t mode;         /* Permission bits (st_mode & 07777) */
} facet_dir_entry_t;

typedef struct {
    facet_slice_t rel_path;       /* Relative to input root, '/' separated, NUL-terminated */
    facet_slice_t rev_subdir;     /* FACET_FILE_REV_REWRITE only: dir relative to rev_dir ("" if flat) */
    facet_slice_t symlink_target; /* is_symlink only: raw readlinkat target, NUL-terminated */
    mode_t mode;               /* Permission bits (st_mode & 07777) */
    off_t size;                /* File size in bytes (0 for symlinks) */
    facet_file_kind_t kind;
    bool is_symlink;           /* Safe internal symlink staying within input root */
    bool directory_symlink;    /* Windows records the directory bit on the link itself. */
} facet_file_entry_t;

typedef struct {
    facet_dir_entry_t *dirs;
    size_t dir_count;
    facet_file_entry_t *files;
    size_t file_count;
    const char *input_real_path; /* Canonical realpath of input dir (arena-owned) */
    mode_t input_root_mode;      /* Permission bits of input dir */
    int input_root_fd;           /* Open O_RDONLY|O_DIRECTORY|O_CLOEXEC fd, or -1 */
} facet_tree_t;

void facet_tree_init(facet_tree_t *tree);
void facet_tree_close(facet_tree_t *tree);

/* -------------------------------------------------------------------------
 * Input validation, overlap rejection & TOCTOU-resistant tree walk
 * ------------------------------------------------------------------------- */

/*
 * Validates that `input_dir` exists and is a directory, that `out_dir` is not
 * a symlink (and if existing, is a directory), and that `out_dir` does not
 * equal, contain (ancestor), or nest inside `input_dir`.
 */
facet_status_t facet_fs_check_out_overlap(const char *input_dir,
                                    const char *out_dir,
                                    facet_err_t *err);

/*
 * Opens `input_dir` and walks it recursively using openat/fstatat/O_NOFOLLOW.
 * Rejects any symlink whose resolved target escapes `input_dir`, as well as
 * unsupported special files (FIFOs, sockets, devices).
 *
 * Classifies regular files into FACET_FILE_SITE_REWRITE, FACET_FILE_REV_REWRITE, or
 * FACET_FILE_UNTOUCHED according to `config`. Sorts `dirs` and `files`
 * deterministically by `rel_path`. Keeps `tree->input_root_fd` open until
 * `facet_tree_close(tree)`.
 */
facet_status_t facet_fs_discover(const char *input_dir,
                           const facet_config_t *config,
                           facet_arena_t *arena,
                           facet_tree_t *tree,
                           facet_err_t *err);

/* -------------------------------------------------------------------------
 * Atomic --out staging lifecycle
 * ------------------------------------------------------------------------- */

typedef struct {
    char *rel_path;
    mode_t mode;
} facet_stage_dir_mode_t;

typedef struct {
    char *stage_dir;
    char *out_dir;
    char *parent_dir;
    facet_stage_dir_mode_t *deferred_dir_modes;
    size_t deferred_dir_mode_count;
    mode_t root_mode;
    int stage_root_fd;
    bool active;
} facet_stage_t;

void facet_stage_init(facet_stage_t *stage);

/*
 * Creates a sibling `.facet-stage-XXXXXX` staging directory next to `out_dir`
 * and pre-creates the entire discovered directory tree from `tree->dirs` so
 * worker threads never race on directory creation.
 */
facet_status_t facet_fs_stage_begin(const char *out_dir,
                              const facet_tree_t *tree,
                              facet_stage_t *stage,
                              facet_err_t *err);

/*
 * Atomically promotes the staging directory to `out_dir` (performing a safe
 * backup-dir swap if `out_dir` already exists as a directory). Cleans up
 * internal staging resources on both success and failure.
 */
facet_status_t facet_fs_stage_commit(facet_stage_t *stage, facet_err_t *err);

/*
 * Recursively removes the staging directory (if active) and releases resources.
 * Safe to call repeatedly or after `facet_fs_stage_commit`.
 */
void facet_fs_stage_abort(facet_stage_t *stage);

/* -------------------------------------------------------------------------
 * Thread-safe fd-relative file operations (on distinct rel_paths)
 * ------------------------------------------------------------------------- */

facet_status_t facet_fs_read_file_at(int root_fd,
                               const char *rel_path,
                               facet_buf_t *out,
                               facet_err_t *err);

facet_status_t facet_fs_write_file_at(int root_fd,
                                const char *rel_path,
                                facet_slice_t data,
                                mode_t mode,
                                facet_err_t *err);

facet_status_t facet_fs_mirror_file(int src_root_fd,
                              const char *src_real_root,
                              int dst_root_fd,
                              const char *rel_path,
                              mode_t mode,
                              facet_link_mode_t link_mode,
                              facet_err_t *err);

facet_status_t facet_fs_mirror_symlink(int dst_root_fd,
                                 const char *rel_path,
                                 const char *target,
                                 bool directory_symlink,
                                 facet_err_t *err);

facet_status_t facet_fs_rewrite_in_place(int root_fd,
                                   const char *rel_path,
                                   facet_slice_t data,
                                   mode_t mode,
                                   facet_err_t *err);

/*
 * Atomically writes `data` to `path` via a sibling temp file + renameat.
 * Rejects if `path` already exists as a symlink or directory.
 */
facet_status_t facet_fs_write_atomic_file(const char *path,
                                    facet_slice_t data,
                                    mode_t mode,
                                    facet_err_t *err);

#endif /* FACET_FS_OPS_H */
