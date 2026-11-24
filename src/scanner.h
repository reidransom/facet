#ifndef PREMAP_SCANNER_H
#define PREMAP_SCANNER_H

#include "arena.h"
#include "manifest.h"
#include "premap.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Sentinel manifest entry index for rules not tied to a manifest entry. */
#define PM_MANIFEST_ENTRY_NONE SIZE_MAX

/*
 * O(1) left- and right-boundary classification tables.
 *
 * PM_RIGHT_BLOCK[b] == 1 for ASCII [A-Za-z0-9._\-/~%] and all bytes >= 0x80.
 * PM_LEFT_BLOCK[b]  == PM_RIGHT_BLOCK[b] plus PM_LEFT_BLOCK[':'] == 1.
 */
extern const uint8_t PM_LEFT_BLOCK[256];
extern const uint8_t PM_RIGHT_BLOCK[256];

/*
 * Single rewrite rule compiled into an Aho-Corasick automaton.
 */
typedef struct {
    pm_slice_t token;
    pm_slice_t replacement;
    size_t manifest_entry_idx;
} pm_scan_rule_t;

/*
 * Immutable, arena-allocated Aho-Corasick byte scanner.
 * Safe to share concurrently across arbitrary worker threads.
 */
typedef struct pm_scanner pm_scanner_t;

/*
 * Boundary-valid match candidate recorded during the single scan pass.
 */
typedef struct {
    size_t start;
    size_t end;
    uint32_t pat_idx;
} pm_scan_candidate_t;

/*
 * Reusable per-worker scratch memory for candidate spans.
 * Zero allocations in steady state across repeated scans.
 */
typedef struct {
    pm_scan_candidate_t *candidates;
    size_t len;
    size_t cap;
} pm_scan_scratch_t;

void pm_scan_scratch_init(pm_scan_scratch_t *scratch);
void pm_scan_scratch_reset(pm_scan_scratch_t *scratch);
void pm_scan_scratch_free(pm_scan_scratch_t *scratch);

/*
 * Compiles `rules[0..rule_count-1]` into an immutable Aho-Corasick automaton
 * stored entirely in `arena`.
 *
 * - Empty rule lists (`rule_count == 0`) compile cleanly into a no-op scanner.
 * - Duplicate identical tokens with equal replacements are deduplicated while
 *   preserving all owning `manifest_entry_idx` values for `--strict` tracking.
 * - Duplicate identical tokens with differing replacements deterministically
 *   retain the first rule.
 * - All replacement bytes are copied into `arena` so callers may release rule
 *   buffers immediately after compilation.
 */
pm_status_t pm_scanner_compile(const pm_scan_rule_t *rules,
                               size_t rule_count,
                               pm_arena_t *arena,
                               pm_scanner_t **out_scanner,
                               pm_err_t *err);

/*
 * Performs a single-pass, binary-safe, leftmost-longest non-overlapping rewrite
 * of `input` using `scanner` with O(1) left- and right-boundary guards.
 *
 * - When zero boundary-valid matches occur, sets `*out_changed = false` and
 *   leaves `output` untouched without copying any bytes.
 * - When one or more matches occur, writes the rewritten bytes to `output`
 *   (resetting `output` first), marks `entry_used[idx] = 1` with relaxed atomic
 *   stores for every emitted match whose owning index `< entry_used_count`
 *   (if `entry_used != NULL`), and sets `*out_changed = true`.
 * - `scratch` may be reused across calls on the same worker thread (or passed
 *   as NULL for an internal temporary scratch buffer).
 */
pm_status_t pm_scanner_rewrite(const pm_scanner_t *scanner,
                               pm_slice_t input,
                               pm_buf_t *output,
                               pm_scan_scratch_t *scratch,
                               _Atomic uint_least8_t *entry_used,
                               size_t entry_used_count,
                               bool *out_changed,
                               pm_err_t *err);

/*
 * Builds the site-file scanner from a routed `manifest`:
 *   - Every entry's `source_key` (literal + RFC 3986 encoded variant if
 *     distinct; external `https://...` keys encode only the path component).
 *   - If `match_revved` is true: every entry's canonical root-relative revved
 *     path (`/<norm_revved>`, literal + RFC 3986 encoded variant).
 */
pm_status_t pm_scanner_compile_site(const pm_manifest_t *manifest,
                                    bool match_revved,
                                    pm_arena_t *arena,
                                    pm_scanner_t **out_scanner,
                                    pm_err_t *err);

/*
 * Builds the revved textual asset scanner for files located inside
 * `<rev_dir>/<asset_subdir_rel_to_rev_dir>`:
 *   - Relative path from `<rev_dir>/<subdir>` to each entry's revved path via
 *     `cwalk` (`cwk_path_get_relative`):
 *       * Same directory (`hero.<hash>.webp`): `./hero.<hash>.webp`
 *       * Subdirectory (`img/hero.<hash>.webp`): `./img/hero.<hash>.webp` and
 *         `img/hero.<hash>.webp`
 *       * Parent/sibling (`../img/hero.<hash>.webp`): `../img/hero.<hash>.webp`
 *     plus RFC 3986 encoded variants of each.
 *   - Canonical root-relative revved path (`/<norm_revved>`, literal + encoded).
 *   - Manifest `source_key` (literal + encoded).
 */
pm_status_t pm_scanner_compile_revved(const pm_manifest_t *manifest,
                                      pm_slice_t rev_dir,
                                      pm_slice_t asset_subdir_rel_to_rev_dir,
                                      pm_arena_t *arena,
                                      pm_scanner_t **out_scanner,
                                      pm_err_t *err);

#endif /* PREMAP_SCANNER_H */
