#ifndef PREMAP_WORKER_H
#define PREMAP_WORKER_H

#include "arena.h"
#include "fs_ops.h"
#include "manifest.h"
#include "premap.h"
#include "scanner.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PM_MODE_OUT = 0,
    PM_MODE_IN_PLACE,
    PM_MODE_DRY_RUN
} pm_run_mode_t;

typedef struct {
    const pm_tree_t *tree;
    /*
     * Optional fallback scanner for PM_FILE_SITE_REWRITE when `file_scanners`
     * is NULL.
     */
    const pm_scanner_t *site_scanner;
    /*
     * Pre-resolved immutable scanner per file in `tree->files[0..file_count-1]`
     * (indexed lock-free by worker threads). Built via
     * `pm_worker_build_file_scanners`.
     */
    const pm_scanner_t *const *file_scanners;
    pm_run_mode_t mode;
    pm_link_mode_t link_mode;
    int stage_root_fd; /* Required when mode == PM_MODE_OUT, else -1 */
    _Atomic uint_least8_t *entry_used;
    size_t entry_used_count;
    size_t max_threads; /* 0 = auto (sysconf(_SC_NPROCESSORS_ONLN)) */
} pm_worker_opts_t;

typedef struct {
    size_t files_scanned;
    size_t files_rewritten;
    size_t files_mirrored;
} pm_worker_stats_t;

/*
 * Pre-resolves the immutable scanner for every entry in `tree->files`,
 * caching revved-asset automata per distinct `rev_subdir` via `stb_ds` so
 * flat layouts compile only one revved automaton and nested layouts compile
 * one per distinct subdirectory.
 *
 * Allocates the output pointer array from `arena`.
 */
pm_status_t pm_worker_build_file_scanners(const pm_tree_t *tree,
                                          const pm_manifest_t *manifest,
                                          pm_slice_t rev_dir,
                                          const pm_scanner_t *site_scanner,
                                          pm_arena_t *arena,
                                          const pm_scanner_t ***out_file_scanners,
                                          pm_err_t *err);

/*
 * Executes parallel file scanning, rewriting, and mirroring across a fixed
 * pthread pool using a lock-free C11 `atomic_fetch_add` work index.
 *
 * - In PM_MODE_OUT: writes rewritten files and mirrors untouched/zero-match
 *   files into `opts->stage_root_fd`.
 * - In PM_MODE_IN_PLACE: atomically rewrites matched files in
 *   `tree->input_root_fd` and leaves untouched/zero-match files untouched.
 * - In PM_MODE_DRY_RUN: scans rewriteable files in memory to populate
 *   `opts->entry_used` without writing any files.
 *
 * On any worker error, signals early abort, joins all threads cleanly, and
 * returns the first captured error.
 */
pm_status_t pm_worker_run(const pm_worker_opts_t *opts,
                          pm_worker_stats_t *out_stats,
                          pm_err_t *err);

#endif /* PREMAP_WORKER_H */
