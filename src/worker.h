#ifndef FACET_WORKER_H
#define FACET_WORKER_H

#include "arena.h"
#include "fs_ops.h"
#include "manifest.h"
#include "facet.h"
#include "scanner.h"

#include "facet_atomic.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FACET_MODE_OUT = 0,
    FACET_MODE_IN_PLACE,
    FACET_MODE_DRY_RUN
} facet_run_mode_t;

typedef struct {
    const facet_tree_t *tree;
    /*
     * Optional fallback scanner for FACET_FILE_SITE_REWRITE when `file_scanners`
     * is NULL.
     */
    const facet_scanner_t *site_scanner;
    /*
     * Pre-resolved immutable scanner per file in `tree->files[0..file_count-1]`
     * (indexed lock-free by worker threads). Built via
     * `facet_worker_build_file_scanners`.
     */
    const facet_scanner_t *const *file_scanners;
    facet_run_mode_t mode;
    facet_link_mode_t link_mode;
    int stage_root_fd; /* Required when mode == FACET_MODE_OUT, else -1 */
    FACET_ATOMIC(uint_least8_t) *entry_used;
    size_t entry_used_count;
    size_t max_threads; /* 0 = auto (sysconf(_SC_NPROCESSORS_ONLN)) */
} facet_worker_opts_t;

typedef struct {
    size_t files_scanned;
    size_t files_rewritten;
    size_t files_mirrored;
} facet_worker_stats_t;

/*
 * Pre-resolves the immutable scanner for every entry in `tree->files`,
 * caching revved-asset automata per distinct `rev_subdir` via `stb_ds` so
 * flat layouts compile only one revved automaton and nested layouts compile
 * one per distinct subdirectory.
 *
 * Allocates the output pointer array from `arena`.
 */
facet_status_t facet_worker_build_file_scanners(const facet_tree_t *tree,
                                          const facet_manifest_t *manifest,
                                          facet_slice_t rev_dir,
                                          const facet_scanner_t *site_scanner,
                                          facet_arena_t *arena,
                                          const facet_scanner_t ***out_file_scanners,
                                          facet_err_t *err);

/*
 * Executes parallel file scanning, rewriting, and mirroring across a fixed
 * pthread pool using a lock-free C11 `atomic_fetch_add` work index.
 *
 * - In FACET_MODE_OUT: writes rewritten files and mirrors untouched/zero-match
 *   files into `opts->stage_root_fd`.
 * - In FACET_MODE_IN_PLACE: atomically rewrites matched files in
 *   `tree->input_root_fd` and leaves untouched/zero-match files untouched.
 * - In FACET_MODE_DRY_RUN: scans rewriteable files in memory to populate
 *   `opts->entry_used` without writing any files.
 *
 * On any worker error, signals early abort, joins all threads cleanly, and
 * returns the first captured error.
 */
facet_status_t facet_worker_run(const facet_worker_opts_t *opts,
                          facet_worker_stats_t *out_stats,
                          facet_err_t *err);

#endif /* FACET_WORKER_H */
