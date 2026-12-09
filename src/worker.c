#include "worker.h"

#include "stb_ds.h"

#include <errno.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
typedef HANDLE facet_thread_t;
#else
#include <pthread.h>
#include <unistd.h>
typedef pthread_t facet_thread_t;
#endif
#include <stdlib.h>
#include <string.h>

#define FACET_WORKER_MAX_THREADS ((size_t)256)

/* -------------------------------------------------------------------------
 * Per-file scanner pre-resolution (cached per rev_subdir via stb_ds)
 * ------------------------------------------------------------------------- */

typedef struct {
    char *key;
    const facet_scanner_t *value;
} facet_rev_scanner_entry_t;

facet_status_t facet_worker_build_file_scanners(const facet_tree_t *tree,
                                          const facet_manifest_t *manifest,
                                          facet_slice_t rev_dir,
                                          const facet_scanner_t *site_scanner,
                                          facet_arena_t *arena,
                                          const facet_scanner_t ***out_file_scanners,
                                          facet_err_t *err) {
    if (tree == NULL || arena == NULL || out_file_scanners == NULL) {
        facet_err_set(err, FACET_ERR_USAGE, "invalid arguments to facet_worker_build_file_scanners");
        return FACET_ERR_USAGE;
    }

    *out_file_scanners = NULL;
    if (tree->file_count == 0) {
        return FACET_OK;
    }

    const facet_scanner_t **scanners = facet_arena_calloc(arena, tree->file_count,
                                                    sizeof(const facet_scanner_t *));
    if (scanners == NULL) {
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory allocating per-file scanner table");
        return FACET_ERR_NOMEM;
    }

    facet_rev_scanner_entry_t *rev_cache = NULL;
    facet_status_t st = FACET_OK;

    for (size_t i = 0; i < tree->file_count; i++) {
        const facet_file_entry_t *f = &tree->files[i];
        if (f->is_symlink || f->kind == FACET_FILE_UNTOUCHED) {
            scanners[i] = NULL;
        } else if (f->kind == FACET_FILE_SITE_REWRITE) {
            scanners[i] = site_scanner;
        } else if (f->kind == FACET_FILE_REV_REWRITE) {
            if (manifest == NULL) {
                scanners[i] = NULL;
                continue;
            }
            const char *sub_key = (f->rev_subdir.ptr != NULL)
                                      ? (const char *)f->rev_subdir.ptr
                                      : "";
            facet_rev_scanner_entry_t *hit = shgetp_null(rev_cache, sub_key);
            if (hit != NULL) {
                scanners[i] = hit->value;
            } else {
                facet_scanner_t *compiled = NULL;
                st = facet_scanner_compile_revved(manifest, rev_dir, f->rev_subdir,
                                               arena, &compiled, err);
                if (st != FACET_OK) {
                    shfree(rev_cache);
                    return st;
                }
                char *arena_key = facet_arena_strndup(arena, f->rev_subdir);
                if (arena_key == NULL) {
                    shfree(rev_cache);
                    facet_err_set(err, FACET_ERR_NOMEM, "out of memory caching revved scanner key");
                    return FACET_ERR_NOMEM;
                }
                shput(rev_cache, arena_key, (const facet_scanner_t *)compiled);
                scanners[i] = compiled;
            }
        }
    }

    shfree(rev_cache);
    *out_file_scanners = scanners;
    return FACET_OK;
}

/* -------------------------------------------------------------------------
 * Lock-free pthread worker pool
 * ------------------------------------------------------------------------- */

typedef struct {
    const facet_worker_opts_t *opts;
    FACET_ATOMIC(size_t) next_idx;
    FACET_ATOMIC(bool) abort_flag;
    FACET_ATOMIC(bool) err_claimed;
    facet_err_t first_err;
} facet_worker_shared_t;

typedef struct {
    facet_worker_shared_t *shared;
    facet_worker_stats_t stats;
} facet_worker_slot_t;

static void facet_worker_record_error(facet_worker_shared_t *shared,
                                   facet_status_t st,
                                   const facet_err_t *local_err) {
    if (!facet_atomic_exchange_explicit(&shared->err_claimed, true, memory_order_acq_rel)) {
        shared->first_err = *local_err;
        if (shared->first_err.code == FACET_OK) {
            shared->first_err.code = (int)st;
        }
    }
    facet_atomic_store_explicit(&shared->abort_flag, true, memory_order_release);
}

static facet_status_t facet_worker_process_one(const facet_worker_opts_t *opts,
                                         size_t idx,
                                         facet_buf_t *in_buf,
                                         facet_buf_t *out_buf,
                                         facet_scan_scratch_t *scratch,
                                         facet_worker_stats_t *stats,
                                         facet_err_t *err) {
    const facet_tree_t *tree = opts->tree;
    const facet_file_entry_t *f = &tree->files[idx];
    const char *rel = (const char *)f->rel_path.ptr;

    if (f->is_symlink) {
        if (opts->mode == FACET_MODE_OUT) {
            facet_status_t st = facet_fs_mirror_symlink(opts->stage_root_fd, rel,
                                                  (const char *)f->symlink_target.ptr,
                                                  f->directory_symlink, err);
            if (st != FACET_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return FACET_OK;
    }

    if (f->kind == FACET_FILE_UNTOUCHED) {
        if (opts->mode == FACET_MODE_OUT) {
            facet_status_t st = facet_fs_mirror_file(tree->input_root_fd,
                                               tree->input_real_path,
                                               opts->stage_root_fd,
                                               rel,
                                               f->mode,
                                               opts->link_mode,
                                               err);
            if (st != FACET_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return FACET_OK;
    }

    const facet_scanner_t *scanner = NULL;
    if (opts->file_scanners != NULL) {
        scanner = opts->file_scanners[idx];
    } else if (f->kind == FACET_FILE_SITE_REWRITE) {
        scanner = opts->site_scanner;
    }

    if (scanner == NULL) {
        if (opts->mode == FACET_MODE_OUT) {
            facet_status_t st = facet_fs_mirror_file(tree->input_root_fd,
                                               tree->input_real_path,
                                               opts->stage_root_fd,
                                               rel,
                                               f->mode,
                                               opts->link_mode,
                                               err);
            if (st != FACET_OK) {
                return st;
            }
            stats->files_mirrored++;
        }
        return FACET_OK;
    }

    facet_status_t st = facet_fs_read_file_at(tree->input_root_fd, rel, in_buf, err);
    if (st != FACET_OK) {
        return st;
    }
    stats->files_scanned++;

    bool changed = false;
    st = facet_scanner_rewrite(scanner,
                            facet_buf_as_slice(in_buf),
                            out_buf,
                            scratch,
                            opts->entry_used,
                            opts->entry_used_count,
                            &changed,
                            err);
    if (st != FACET_OK) {
        return st;
    }

    if (changed) {
        stats->files_rewritten++;
        if (opts->mode == FACET_MODE_OUT) {
            return facet_fs_write_file_at(opts->stage_root_fd, rel,
                                       facet_buf_as_slice(out_buf), f->mode, err);
        }
        if (opts->mode == FACET_MODE_IN_PLACE) {
            return facet_fs_rewrite_in_place(tree->input_root_fd, rel,
                                          facet_buf_as_slice(out_buf), f->mode, err);
        }
        return FACET_OK; /* FACET_MODE_DRY_RUN */
    }

    if (opts->mode == FACET_MODE_OUT) {
        st = facet_fs_mirror_file(tree->input_root_fd,
                               tree->input_real_path,
                               opts->stage_root_fd,
                               rel,
                               f->mode,
                               opts->link_mode,
                               err);
        if (st != FACET_OK) {
            return st;
        }
        stats->files_mirrored++;
    }
    return FACET_OK;
}

#ifdef _WIN32
static unsigned __stdcall facet_worker_thread_fn(void *arg) {
#else
static void *facet_worker_thread_fn(void *arg) {
#endif
    facet_worker_slot_t *slot = (facet_worker_slot_t *)arg;
    facet_worker_shared_t *shared = slot->shared;
    const facet_worker_opts_t *opts = shared->opts;
    size_t total_files = opts->tree->file_count;

    facet_buf_t in_buf;
    facet_buf_t out_buf;
    facet_scan_scratch_t scratch;
    facet_buf_init(&in_buf);
    facet_buf_init(&out_buf);
    facet_scan_scratch_init(&scratch);

    facet_err_t local_err;
    facet_err_clear(&local_err);

    for (;;) {
        if (facet_atomic_load_explicit(&shared->abort_flag, memory_order_acquire)) {
            break;
        }
        size_t idx = facet_atomic_fetch_add_explicit(&shared->next_idx, 1, memory_order_relaxed);
        if (idx >= total_files) {
            break;
        }
        facet_status_t st = facet_worker_process_one(opts, idx, &in_buf, &out_buf,
                                               &scratch, &slot->stats, &local_err);
        if (st != FACET_OK) {
            facet_worker_record_error(shared, st, &local_err);
            break;
        }
    }

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out_buf);
    facet_buf_free(&in_buf);
    return 0;
}

static size_t facet_choose_thread_count(size_t file_count, size_t max_threads) {
    if (file_count <= 1) {
        return 1;
    }
    size_t n = max_threads;
    if (n == 0) {
#ifdef _WIN32
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        n = info.dwNumberOfProcessors;
#else
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        n = (ncpu > 0) ? (size_t)ncpu : 1;
#endif
    }
    if (n > FACET_WORKER_MAX_THREADS) {
        n = FACET_WORKER_MAX_THREADS;
    }
    if (n > file_count) {
        n = file_count;
    }
    if (n == 0) {
        n = 1;
    }
    return n;
}

facet_status_t facet_worker_run(const facet_worker_opts_t *opts,
                          facet_worker_stats_t *out_stats,
                          facet_err_t *err) {
    if (out_stats != NULL) {
        memset(out_stats, 0, sizeof(*out_stats));
    }
    if (opts == NULL || opts->tree == NULL) {
        facet_err_set(err, FACET_ERR_USAGE, "invalid arguments to facet_worker_run");
        return FACET_ERR_USAGE;
    }
    if (opts->tree->input_root_fd < 0) {
        facet_err_set(err, FACET_ERR_USAGE, "input tree root fd is not open");
        return FACET_ERR_USAGE;
    }
    if (opts->mode == FACET_MODE_OUT && opts->stage_root_fd < 0) {
        facet_err_set(err, FACET_ERR_USAGE, "stage root fd is not open for --out mode");
        return FACET_ERR_USAGE;
    }
    if (opts->tree->file_count == 0) {
        return FACET_OK;
    }

    facet_worker_shared_t shared;
    memset(&shared, 0, sizeof(shared));
    shared.opts = opts;
    facet_atomic_init(&shared.next_idx, 0);
    facet_atomic_init(&shared.abort_flag, false);
    facet_atomic_init(&shared.err_claimed, false);
    facet_err_clear(&shared.first_err);

    size_t nthreads = facet_choose_thread_count(opts->tree->file_count, opts->max_threads);

    if (nthreads == 1) {
        facet_worker_slot_t slot;
        memset(&slot, 0, sizeof(slot));
        slot.shared = &shared;
        (void)facet_worker_thread_fn(&slot);
        if (out_stats != NULL) {
            *out_stats = slot.stats;
        }
        if (facet_atomic_load_explicit(&shared.err_claimed, memory_order_acquire)) {
            if (err != NULL) {
                *err = shared.first_err;
            }
            return (facet_status_t)shared.first_err.code;
        }
        return FACET_OK;
    }

    facet_worker_slot_t *slots = calloc(nthreads, sizeof(facet_worker_slot_t));
    facet_thread_t *threads = calloc(nthreads - 1, sizeof(*threads));
    if (slots == NULL || threads == NULL) {
        free(slots);
        free(threads);
        facet_err_set(err, FACET_ERR_NOMEM, "out of memory allocating worker pool");
        return FACET_ERR_NOMEM;
    }

    for (size_t i = 0; i < nthreads; i++) {
        slots[i].shared = &shared;
    }

    size_t spawned = 0;
    for (size_t i = 0; i < nthreads - 1; i++) {
#ifdef _WIN32
        threads[i] = (HANDLE)_beginthreadex(NULL, 0, facet_worker_thread_fn, &slots[i + 1], 0, NULL);
        int rc = threads[i] ? 0 : errno;
#else
        int rc = pthread_create(&threads[i], NULL, facet_worker_thread_fn, &slots[i + 1]);
#endif
        if (rc != 0) {
            facet_err_t spawn_err;
            facet_err_set(&spawn_err, FACET_ERR_IO, "cannot start worker thread: %s", strerror(rc));
            facet_worker_record_error(&shared, FACET_ERR_IO, &spawn_err);
            break;
        }
        spawned++;
    }

    /* Run slot 0 on the calling thread while sibling workers execute. */
    if (!facet_atomic_load_explicit(&shared.abort_flag, memory_order_acquire)) {
        (void)facet_worker_thread_fn(&slots[0]);
    }

    for (size_t i = 0; i < spawned; i++) {
#ifdef _WIN32
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
#else
        (void)pthread_join(threads[i], NULL);
#endif
    }

    facet_worker_stats_t total;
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

    if (facet_atomic_load_explicit(&shared.err_claimed, memory_order_acquire)) {
        if (err != NULL) {
            *err = shared.first_err;
        }
        return (facet_status_t)shared.first_err.code;
    }
    return FACET_OK;
}
