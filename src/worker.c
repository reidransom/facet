#include "worker.h"

#include "stb_ds.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PM_WORKER_MAX_THREADS ((size_t)256)

/* -------------------------------------------------------------------------
 * Per-file scanner pre-resolution (cached per rev_subdir via stb_ds)
 * ------------------------------------------------------------------------- */

typedef struct {
    char *key;
    const pm_scanner_t *value;
} pm_rev_scanner_entry_t;

pm_status_t pm_worker_build_file_scanners(const pm_tree_t *tree,
                                          const pm_manifest_t *manifest,
                                          pm_slice_t rev_dir,
                                          const pm_scanner_t *site_scanner,
                                          pm_arena_t *arena,
                                          const pm_scanner_t ***out_file_scanners,
                                          pm_err_t *err) {
    if (tree == NULL || arena == NULL || out_file_scanners == NULL) {
        pm_err_set(err, PM_ERR_USAGE, "invalid arguments to pm_worker_build_file_scanners");
        return PM_ERR_USAGE;
    }

    *out_file_scanners = NULL;
    if (tree->file_count == 0) {
        return PM_OK;
    }

    const pm_scanner_t **scanners = pm_arena_calloc(arena, tree->file_count,
                                                    sizeof(const pm_scanner_t *));
    if (scanners == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating per-file scanner table");
        return PM_ERR_NOMEM;
    }

    pm_rev_scanner_entry_t *rev_cache = NULL;
    pm_status_t st = PM_OK;

    for (size_t i = 0; i < tree->file_count; i++) {
        const pm_file_entry_t *f = &tree->files[i];
        if (f->is_symlink || f->kind == PM_FILE_UNTOUCHED) {
            scanners[i] = NULL;
        } else if (f->kind == PM_FILE_SITE_REWRITE) {
            scanners[i] = site_scanner;
        } else if (f->kind == PM_FILE_REV_REWRITE) {
            if (manifest == NULL) {
                scanners[i] = NULL;
                continue;
            }
            const char *sub_key = (f->rev_subdir.ptr != NULL)
                                      ? (const char *)f->rev_subdir.ptr
                                      : "";
            pm_rev_scanner_entry_t *hit = shgetp_null(rev_cache, sub_key);
            if (hit != NULL) {
                scanners[i] = hit->value;
            } else {
                pm_scanner_t *compiled = NULL;
                st = pm_scanner_compile_revved(manifest, rev_dir, f->rev_subdir,
                                               arena, &compiled, err);
                if (st != PM_OK) {
                    shfree(rev_cache);
                    return st;
                }
                char *arena_key = pm_arena_strndup(arena, f->rev_subdir);
                if (arena_key == NULL) {
                    shfree(rev_cache);
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory caching revved scanner key");
                    return PM_ERR_NOMEM;
                }
                shput(rev_cache, arena_key, (const pm_scanner_t *)compiled);
                scanners[i] = compiled;
            }
        }
    }

    shfree(rev_cache);
    *out_file_scanners = scanners;
    return PM_OK;
}

/* -------------------------------------------------------------------------
 * Lock-free pthread worker pool
 * ------------------------------------------------------------------------- */

typedef struct {
    const pm_worker_opts_t *opts;
    _Atomic size_t next_idx;
    _Atomic bool abort_flag;
    _Atomic bool err_claimed;
    pm_err_t first_err;
} pm_worker_shared_t;

typedef struct {
    pm_worker_shared_t *shared;
    pm_worker_stats_t stats;
} pm_worker_slot_t;

static void pm_worker_record_error(pm_worker_shared_t *shared,
                                   pm_status_t st,
                                   const pm_err_t *local_err) {
    if (!atomic_exchange_explicit(&shared->err_claimed, true, memory_order_acq_rel)) {
        shared->first_err = *local_err;
        if (shared->first_err.code == PM_OK) {
            shared->first_err.code = (int)st;
        }
    }
    atomic_store_explicit(&shared->abort_flag, true, memory_order_release);
}

static pm_status_t pm_worker_process_one(const pm_worker_opts_t *opts,
                                         size_t idx,
                                         pm_buf_t *in_buf,
                                         pm_buf_t *out_buf,
                                         pm_scan_scratch_t *scratch,
                                         pm_worker_stats_t *stats,
                                         pm_err_t *err) {
    const pm_tree_t *tree = opts->tree;
    const pm_file_entry_t *f = &tree->files[idx];
    const char *rel = (const char *)f->rel_path.ptr;

    if (f->is_symlink) {
        if (opts->mode == PM_MODE_OUT) {
            pm_status_t st = pm_fs_mirror_symlink(opts->stage_root_fd, rel,
                                                  (const char *)f->symlink_target.ptr, err);
            if (st != PM_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return PM_OK;
    }

    if (f->kind == PM_FILE_UNTOUCHED) {
        if (opts->mode == PM_MODE_OUT) {
            pm_status_t st = pm_fs_mirror_file(tree->input_root_fd,
                                               tree->input_real_path,
                                               opts->stage_root_fd,
                                               rel,
                                               f->mode,
                                               opts->link_mode,
                                               err);
            if (st != PM_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return PM_OK;
    }

    const pm_scanner_t *scanner = NULL;
    if (opts->file_scanners != NULL) {
        scanner = opts->file_scanners[idx];
    } else if (f->kind == PM_FILE_SITE_REWRITE) {
        scanner = opts->site_scanner;
    }

    if (scanner == NULL) {
        if (opts->mode == PM_MODE_OUT) {
            pm_status_t st = pm_fs_mirror_file(tree->input_root_fd,
                                               tree->input_real_path,
                                               opts->stage_root_fd,
                                               rel,
                                               f->mode,
                                               opts->link_mode,
                                               err);
            if (st != PM_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return PM_OK;
    }

    pm_status_t st = pm_fs_read_file_at(tree->input_root_fd, rel, in_buf, err);
    if (st != PM_OK) {
        return st;
    }
    stats->files_scanned++;

    bool changed = false;
    st = pm_scanner_rewrite(scanner,
                            pm_buf_as_slice(in_buf),
                            out_buf,
                            scratch,
                            opts->entry_used,
                            opts->entry_used_count,
                            &changed,
                            err);
    if (st != PM_OK) {
        return st;
    }

    if (changed) {
        stats->files_rewritten++;
        if (opts->mode == PM_MODE_OUT) {
            return pm_fs_write_file_at(opts->stage_root_fd, rel,
                                       pm_buf_as_slice(out_buf), f->mode, err);
        }
        if (opts->mode == PM_MODE_IN_PLACE) {
            return pm_fs_rewrite_in_place(tree->input_root_fd, rel,
                                          pm_buf_as_slice(out_buf), f->mode, err);
        }
        return PM_OK; /* PM_MODE_DRY_RUN */
    }

    if (opts->mode == PM_MODE_OUT) {
        st = pm_fs_mirror_file(tree->input_root_fd,
                               tree->input_real_path,
                               opts->stage_root_fd,
                               rel,
                               f->mode,
                               opts->link_mode,
                               err);
        if (st != PM_OK) {
            return st;
        }
        stats->files_mirrored++;
    }
    return PM_OK;
}

static void *pm_worker_thread_fn(void *arg) {
    pm_worker_slot_t *slot = (pm_worker_slot_t *)arg;
    pm_worker_shared_t *shared = slot->shared;
    const pm_worker_opts_t *opts = shared->opts;
    size_t total_files = opts->tree->file_count;

    pm_buf_t in_buf;
    pm_buf_t out_buf;
    pm_scan_scratch_t scratch;
    pm_buf_init(&in_buf);
    pm_buf_init(&out_buf);
    pm_scan_scratch_init(&scratch);

    pm_err_t local_err;
    pm_err_clear(&local_err);

    for (;;) {
        if (atomic_load_explicit(&shared->abort_flag, memory_order_acquire)) {
            break;
        }
        size_t idx = atomic_fetch_add_explicit(&shared->next_idx, 1, memory_order_relaxed);
        if (idx >= total_files) {
            break;
        }
        pm_status_t st = pm_worker_process_one(opts, idx, &in_buf, &out_buf,
                                               &scratch, &slot->stats, &local_err);
        if (st != PM_OK) {
            pm_worker_record_error(shared, st, &local_err);
            break;
        }
    }

    pm_scan_scratch_free(&scratch);
    pm_buf_free(&out_buf);
    pm_buf_free(&in_buf);
    return NULL;
}

static size_t pm_choose_thread_count(size_t file_count, size_t max_threads) {
    if (file_count <= 1) {
        return 1;
    }
    size_t n = max_threads;
    if (n == 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        n = (ncpu > 0) ? (size_t)ncpu : 1;
    }
    if (n > PM_WORKER_MAX_THREADS) {
        n = PM_WORKER_MAX_THREADS;
    }
    if (n > file_count) {
        n = file_count;
    }
    if (n == 0) {
        n = 1;
    }
    return n;
}

pm_status_t pm_worker_run(const pm_worker_opts_t *opts,
                          pm_worker_stats_t *out_stats,
                          pm_err_t *err) {
    if (out_stats != NULL) {
        memset(out_stats, 0, sizeof(*out_stats));
    }
    if (opts == NULL || opts->tree == NULL) {
        pm_err_set(err, PM_ERR_USAGE, "invalid arguments to pm_worker_run");
        return PM_ERR_USAGE;
    }
    if (opts->tree->input_root_fd < 0) {
        pm_err_set(err, PM_ERR_USAGE, "input tree root fd is not open");
        return PM_ERR_USAGE;
    }
    if (opts->mode == PM_MODE_OUT && opts->stage_root_fd < 0) {
        pm_err_set(err, PM_ERR_USAGE, "stage root fd is not open for --out mode");
        return PM_ERR_USAGE;
    }
    if (opts->tree->file_count == 0) {
        return PM_OK;
    }

    pm_worker_shared_t shared;
    memset(&shared, 0, sizeof(shared));
    shared.opts = opts;
    atomic_init(&shared.next_idx, 0);
    atomic_init(&shared.abort_flag, false);
    atomic_init(&shared.err_claimed, false);
    pm_err_clear(&shared.first_err);

    size_t nthreads = pm_choose_thread_count(opts->tree->file_count, opts->max_threads);

    if (nthreads == 1) {
        pm_worker_slot_t slot;
        memset(&slot, 0, sizeof(slot));
        slot.shared = &shared;
        (void)pm_worker_thread_fn(&slot);
        if (out_stats != NULL) {
            *out_stats = slot.stats;
        }
        if (atomic_load_explicit(&shared.err_claimed, memory_order_acquire)) {
            if (err != NULL) {
                *err = shared.first_err;
            }
            return (pm_status_t)shared.first_err.code;
        }
        return PM_OK;
    }

    pm_worker_slot_t *slots = calloc(nthreads, sizeof(pm_worker_slot_t));
    pthread_t *threads = calloc(nthreads - 1, sizeof(pthread_t));
    if (slots == NULL || threads == NULL) {
        free(slots);
        free(threads);
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating worker pool");
        return PM_ERR_NOMEM;
    }

    for (size_t i = 0; i < nthreads; i++) {
        slots[i].shared = &shared;
    }

    size_t spawned = 0;
    for (size_t i = 0; i < nthreads - 1; i++) {
        int rc = pthread_create(&threads[i], NULL, pm_worker_thread_fn, &slots[i + 1]);
        if (rc != 0) {
            pm_err_t spawn_err;
            pm_err_set(&spawn_err, PM_ERR_IO, "pthread_create failed: %s", strerror(rc));
            pm_worker_record_error(&shared, PM_ERR_IO, &spawn_err);
            break;
        }
        spawned++;
    }

    /* Run slot 0 on the calling thread while sibling workers execute. */
    if (!atomic_load_explicit(&shared.abort_flag, memory_order_acquire)) {
        (void)pm_worker_thread_fn(&slots[0]);
    }

    for (size_t i = 0; i < spawned; i++) {
        (void)pthread_join(threads[i], NULL);
    }

    pm_worker_stats_t total;
    memset(&total, 0, sizeof(total));
    for (size_t i = 0; i < nthreads; i++) {
        total.files_scanned += slots[i].stats.files_scanned;
        total.files_rewritten += slots[i].stats.files_rewritten;
        total.files_mirrored += slots[i].stats.files_mirrored;
    }
    if (out_stats != NULL) {
        *out_stats = total;
    }

    free(threads);
    free(slots);

    if (atomic_load_explicit(&shared.err_claimed, memory_order_acquire)) {
        if (err != NULL) {
            *err = shared.first_err;
        }
        return (pm_status_t)shared.first_err.code;
    }
    return PM_OK;
}
