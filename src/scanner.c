#include "scanner.h"

#include "cwalk.h"
#include "url.h"

#include <stdlib.h>
#include <string.h>

#define PM_AC_NONE            UINT32_MAX
#define PM_AC_EDGE_DENSE      UINT16_MAX
#define PM_AC_DENSE_THRESHOLD 16u
#define PM_AC_MAX_STATES      ((size_t)(UINT32_MAX - 1u))
#define PM_AC_MAX_PATTERNS    ((size_t)(UINT32_MAX - 1u))

/* -------------------------------------------------------------------------
 * O(1) Boundary Classification Tables
 *
 * PM_RIGHT_BLOCK: 1 for [A-Za-z0-9._\-/~%] and all bytes >= 0x80; 0 otherwise.
 * PM_LEFT_BLOCK:  identical to PM_RIGHT_BLOCK plus ':' (0x3A) == 1.
 * ------------------------------------------------------------------------- */

const uint8_t PM_RIGHT_BLOCK[256] = {
    /* 0x00..0x0F */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 0x10..0x1F */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 0x20..0x2F: '%' (0x25), '-' (0x2D), '.' (0x2E), '/' (0x2F) */
    0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1,
    /* 0x30..0x3F: '0'-'9' (0x30..0x39) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
    /* 0x40..0x4F: 'A'-'O' (0x41..0x4F) */
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 0x50..0x5F: 'P'-'Z' (0x50..0x5A), '_' (0x5F) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    /* 0x60..0x6F: 'a'-'o' (0x61..0x6F) */
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 0x70..0x7F: 'p'-'z' (0x70..0x7A), '~' (0x7E) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0,
    /* 0x80..0xFF: all non-ASCII bytes blocked */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
};

const uint8_t PM_LEFT_BLOCK[256] = {
    /* 0x00..0x0F */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 0x10..0x1F */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 0x20..0x2F: '%' (0x25), '-' (0x2D), '.' (0x2E), '/' (0x2F) */
    0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1,
    /* 0x30..0x3F: '0'-'9' (0x30..0x39), ':' (0x3A) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    /* 0x40..0x4F: 'A'-'O' (0x41..0x4F) */
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 0x50..0x5F: 'P'-'Z' (0x50..0x5A), '_' (0x5F) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    /* 0x60..0x6F: 'a'-'o' (0x61..0x6F) */
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 0x70..0x7F: 'p'-'z' (0x70..0x7A), '~' (0x7E) */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0,
    /* 0x80..0xFF: all non-ASCII bytes blocked */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
};

/* -------------------------------------------------------------------------
 * Internal Automaton Representation (Immutable, Arena-Allocated)
 * ------------------------------------------------------------------------- */

typedef struct pm_pat_owner {
    size_t entry_idx;
    struct pm_pat_owner *next;
} pm_pat_owner_t;

typedef struct {
    size_t token_len;
    pm_slice_t replacement;
    size_t first_entry_idx;
    pm_pat_owner_t *extra_entries;
} pm_ac_pattern_t;

typedef struct {
    uint32_t fail;
    uint32_t output_idx; /* pattern index or PM_AC_NONE */
    uint32_t dict_link;  /* nearest failure ancestor with output, or PM_AC_NONE */
    uint32_t edge_off;   /* dense table index if edge_cnt == PM_AC_EDGE_DENSE, else CSR offset */
    uint16_t edge_cnt;   /* 0..PM_AC_DENSE_THRESHOLD-1 sparse, or PM_AC_EDGE_DENSE */
} pm_ac_state_t;

struct pm_scanner {
    pm_ac_state_t *states;
    uint32_t state_count;

    pm_ac_pattern_t *patterns;
    uint32_t pattern_count;

    /*
     * Flat array of 256-entry transition tables.
     * Table 0 is always the root state (total DFA: missing bytes map to 0).
     * Non-root dense tables use PM_AC_NONE for absent transitions.
     */
    uint32_t *dense_tables;
    uint32_t dense_count;

    /* Compact sorted CSR edge arrays for sparse non-root states. */
    uint8_t *edge_ch;
    uint32_t *edge_next;
    uint32_t edge_count;
};

/* -------------------------------------------------------------------------
 * Scratch Buffer Lifecycle
 * ------------------------------------------------------------------------- */

void pm_scan_scratch_init(pm_scan_scratch_t *scratch) {
    if (scratch == NULL) {
        return;
    }
    scratch->candidates = NULL;
    scratch->len = 0;
    scratch->cap = 0;
}

void pm_scan_scratch_reset(pm_scan_scratch_t *scratch) {
    if (scratch == NULL) {
        return;
    }
    scratch->len = 0;
}

void pm_scan_scratch_free(pm_scan_scratch_t *scratch) {
    if (scratch == NULL) {
        return;
    }
    free(scratch->candidates);
    scratch->candidates = NULL;
    scratch->len = 0;
    scratch->cap = 0;
}

static bool pm_scan_scratch_push(pm_scan_scratch_t *scratch, pm_scan_candidate_t cand) {
    if (scratch->len == scratch->cap) {
        size_t new_cap = (scratch->cap == 0) ? 32u : 0u;
        if (scratch->cap > 0) {
            if (!pm_mul_size(scratch->cap, 2u, &new_cap)) {
                return false;
            }
        }
        size_t bytes = 0;
        if (!pm_mul_size(new_cap, sizeof(*scratch->candidates), &bytes)) {
            return false;
        }
        pm_scan_candidate_t *grown = realloc(scratch->candidates, bytes);
        if (grown == NULL) {
            return false;
        }
        scratch->candidates = grown;
        scratch->cap = new_cap;
    }
    scratch->candidates[scratch->len++] = cand;
    return true;
}

/* -------------------------------------------------------------------------
 * Build-Time Temporary Trie Structures (Freed Before Compile Returns)
 * ------------------------------------------------------------------------- */

typedef struct {
    uint32_t next_edge;
    uint32_t target;
    uint8_t ch;
} pm_build_edge_t;

typedef struct {
    uint32_t *dense;
    uint32_t first_edge;
    uint32_t output_idx;
    uint16_t edge_cnt;
} pm_build_node_t;

typedef struct {
    pm_build_node_t *nodes;
    size_t node_len;
    size_t node_cap;

    pm_build_edge_t *edges;
    size_t edge_len;
    size_t edge_cap;

    pm_ac_pattern_t *patterns;
    size_t pat_len;
    size_t pat_cap;
} pm_ac_builder_t;

static void pm_ac_builder_init(pm_ac_builder_t *b) {
    memset(b, 0, sizeof(*b));
}

static void pm_ac_builder_free(pm_ac_builder_t *b) {
    if (b->nodes != NULL) {
        for (size_t i = 0; i < b->node_len; i++) {
            free(b->nodes[i].dense);
        }
        free(b->nodes);
    }
    free(b->edges);
    free(b->patterns);
    memset(b, 0, sizeof(*b));
}

static uint32_t *pm_alloc_dense_table(void) {
    uint32_t *tbl = malloc(256u * sizeof(uint32_t));
    if (tbl == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < 256u; i++) {
        tbl[i] = PM_AC_NONE;
    }
    return tbl;
}

static uint32_t pm_ac_builder_add_node(pm_ac_builder_t *b, bool with_dense) {
    if (b->node_len >= PM_AC_MAX_STATES) {
        return PM_AC_NONE;
    }
    if (b->node_len == b->node_cap) {
        size_t new_cap = (b->node_cap == 0) ? 256u : 0u;
        if (b->node_cap > 0 && !pm_mul_size(b->node_cap, 2u, &new_cap)) {
            return PM_AC_NONE;
        }
        size_t bytes = 0;
        if (!pm_mul_size(new_cap, sizeof(*b->nodes), &bytes)) {
            return PM_AC_NONE;
        }
        pm_build_node_t *grown = realloc(b->nodes, bytes);
        if (grown == NULL) {
            return PM_AC_NONE;
        }
        b->nodes = grown;
        b->node_cap = new_cap;
    }

    uint32_t *dense = NULL;
    if (with_dense) {
        dense = pm_alloc_dense_table();
        if (dense == NULL) {
            return PM_AC_NONE;
        }
    }

    uint32_t idx = (uint32_t)b->node_len;
    b->nodes[idx].dense = dense;
    b->nodes[idx].first_edge = PM_AC_NONE;
    b->nodes[idx].output_idx = PM_AC_NONE;
    b->nodes[idx].edge_cnt = 0;
    b->node_len++;
    return idx;
}

static uint32_t pm_ac_builder_find_child(const pm_ac_builder_t *b, uint32_t node_idx, uint8_t ch) {
    const pm_build_node_t *n = &b->nodes[node_idx];
    if (n->dense != NULL) {
        return n->dense[ch];
    }
    for (uint32_t e = n->first_edge; e != PM_AC_NONE; e = b->edges[e].next_edge) {
        if (b->edges[e].ch == ch) {
            return b->edges[e].target;
        }
    }
    return PM_AC_NONE;
}

static bool pm_ac_builder_add_edge(pm_ac_builder_t *b, uint32_t node_idx, uint8_t ch, uint32_t target) {
    pm_build_node_t *n = &b->nodes[node_idx];
    if (n->dense != NULL) {
        n->dense[ch] = target;
        return true;
    }

    if (n->edge_cnt >= PM_AC_DENSE_THRESHOLD) {
        uint32_t *tbl = pm_alloc_dense_table();
        if (tbl == NULL) {
            return false;
        }
        for (uint32_t e = n->first_edge; e != PM_AC_NONE; e = b->edges[e].next_edge) {
            tbl[b->edges[e].ch] = b->edges[e].target;
        }
        tbl[ch] = target;
        n->dense = tbl;
        n->first_edge = PM_AC_NONE;
        n->edge_cnt = 0;
        return true;
    }

    if (b->edge_len >= PM_AC_MAX_STATES) {
        return false;
    }
    if (b->edge_len == b->edge_cap) {
        size_t new_cap = (b->edge_cap == 0) ? 256u : 0u;
        if (b->edge_cap > 0 && !pm_mul_size(b->edge_cap, 2u, &new_cap)) {
            return false;
        }
        size_t bytes = 0;
        if (!pm_mul_size(new_cap, sizeof(*b->edges), &bytes)) {
            return false;
        }
        pm_build_edge_t *grown = realloc(b->edges, bytes);
        if (grown == NULL) {
            return false;
        }
        b->edges = grown;
        b->edge_cap = new_cap;
    }

    uint32_t edge_id = (uint32_t)b->edge_len;
    b->edges[edge_id].next_edge = n->first_edge;
    b->edges[edge_id].target = target;
    b->edges[edge_id].ch = ch;
    b->edge_len++;

    n->first_edge = edge_id;
    n->edge_cnt++;
    return true;
}

static uint32_t pm_ac_builder_add_pattern(pm_ac_builder_t *b, pm_ac_pattern_t pat) {
    if (b->pat_len >= PM_AC_MAX_PATTERNS) {
        return PM_AC_NONE;
    }
    if (b->pat_len == b->pat_cap) {
        size_t new_cap = (b->pat_cap == 0) ? 64u : 0u;
        if (b->pat_cap > 0 && !pm_mul_size(b->pat_cap, 2u, &new_cap)) {
            return PM_AC_NONE;
        }
        size_t bytes = 0;
        if (!pm_mul_size(new_cap, sizeof(*b->patterns), &bytes)) {
            return PM_AC_NONE;
        }
        pm_ac_pattern_t *grown = realloc(b->patterns, bytes);
        if (grown == NULL) {
            return PM_AC_NONE;
        }
        b->patterns = grown;
        b->pat_cap = new_cap;
    }
    uint32_t idx = (uint32_t)b->pat_len;
    b->patterns[idx] = pat;
    b->pat_len++;
    return idx;
}

static bool pm_pattern_add_owner(pm_ac_pattern_t *pat, size_t entry_idx, pm_arena_t *arena) {
    if (entry_idx == PM_MANIFEST_ENTRY_NONE) {
        return true;
    }
    if (pat->first_entry_idx == PM_MANIFEST_ENTRY_NONE) {
        pat->first_entry_idx = entry_idx;
        return true;
    }
    if (pat->first_entry_idx == entry_idx) {
        return true;
    }
    for (const pm_pat_owner_t *cur = pat->extra_entries; cur != NULL; cur = cur->next) {
        if (cur->entry_idx == entry_idx) {
            return true;
        }
    }
    pm_pat_owner_t *node = pm_arena_alloc(arena, sizeof(*node));
    if (node == NULL) {
        return false;
    }
    node->entry_idx = entry_idx;
    node->next = pat->extra_entries;
    pat->extra_entries = node;
    return true;
}

/* -------------------------------------------------------------------------
 * Automaton Transitions & Failure Link Construction
 * ------------------------------------------------------------------------- */

static inline uint32_t pm_ac_step_nonroot(const pm_scanner_t *sc, uint32_t state, uint8_t ch) {
    const pm_ac_state_t *st = &sc->states[state];
    uint16_t cnt = st->edge_cnt;
    if (cnt == 0) {
        return PM_AC_NONE;
    }
    if (cnt == PM_AC_EDGE_DENSE) {
        return sc->dense_tables[(size_t)st->edge_off * 256u + (size_t)ch];
    }
    const uint8_t *chs = sc->edge_ch + st->edge_off;
    if (cnt == 1) {
        return (chs[0] == ch) ? sc->edge_next[st->edge_off] : PM_AC_NONE;
    }

    uint32_t lo = 0;
    uint32_t hi = (uint32_t)cnt;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint8_t mid_ch = chs[mid];
        if (mid_ch == ch) {
            return sc->edge_next[st->edge_off + mid];
        }
        if (mid_ch < ch) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return PM_AC_NONE;
}

static void pm_ac_link_child(pm_scanner_t *sc, uint32_t parent, uint8_t ch, uint32_t child) {
    uint32_t f = sc->states[parent].fail;
    while (f != 0) {
        uint32_t nxt = pm_ac_step_nonroot(sc, f, ch);
        if (nxt != PM_AC_NONE) {
            f = nxt;
            goto linked;
        }
        f = sc->states[f].fail;
    }
    f = sc->dense_tables[ch]; /* root transition (0 if absent) */

linked:
    sc->states[child].fail = f;
    sc->states[child].dict_link = (sc->states[f].output_idx != PM_AC_NONE)
                                      ? f
                                      : sc->states[f].dict_link;
}

/* -------------------------------------------------------------------------
 * Public Compiler: pm_scanner_compile
 * ------------------------------------------------------------------------- */

pm_status_t pm_scanner_compile(const pm_scan_rule_t *rules,
                               size_t rule_count,
                               pm_arena_t *arena,
                               pm_scanner_t **out_scanner,
                               pm_err_t *err) {
    pm_err_clear(err);

    if (arena == NULL || out_scanner == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "scanner compile arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }
    *out_scanner = NULL;

    if (rule_count > 0 && rules == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "scanner rules must not be NULL when rule_count > 0");
        return PM_ERR_INTERNAL;
    }

    /* Fast path for empty rule set: immutable no-op scanner. */
    if (rule_count == 0) {
        pm_scanner_t *empty = pm_arena_calloc(arena, 1, sizeof(*empty));
        if (empty == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating empty scanner");
            return PM_ERR_NOMEM;
        }
        *out_scanner = empty;
        return PM_OK;
    }

    pm_ac_builder_t builder;
    pm_ac_builder_init(&builder);
    uint32_t *queue = NULL;
    pm_status_t status = PM_OK;

    /* Create root state (always dense for O(1) scan fast path). */
    if (pm_ac_builder_add_node(&builder, true) != 0) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory initializing scanner root");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    /* Insert all rules into the temporary trie. */
    for (size_t r = 0; r < rule_count; r++) {
        pm_slice_t tok = rules[r].token;
        pm_slice_t repl = rules[r].replacement;

        if (tok.len == 0 || tok.ptr == NULL) {
            pm_err_set(err, PM_ERR_USAGE, "scanner rule %zu has empty token", r);
            status = PM_ERR_USAGE;
            goto cleanup;
        }
        if (repl.len > 0 && repl.ptr == NULL) {
            pm_err_set(err, PM_ERR_INTERNAL, "scanner rule %zu has NULL replacement data", r);
            status = PM_ERR_INTERNAL;
            goto cleanup;
        }

        uint32_t cur = 0;
        for (size_t k = 0; k < tok.len; k++) {
            uint8_t ch = tok.ptr[k];
            uint32_t nxt = pm_ac_builder_find_child(&builder, cur, ch);
            if (nxt == PM_AC_NONE) {
                nxt = pm_ac_builder_add_node(&builder, false);
                if (nxt == PM_AC_NONE) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory building scanner trie");
                    status = PM_ERR_NOMEM;
                    goto cleanup;
                }
                if (!pm_ac_builder_add_edge(&builder, cur, ch, nxt)) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory adding scanner trie edge");
                    status = PM_ERR_NOMEM;
                    goto cleanup;
                }
            }
            cur = nxt;
        }

        uint32_t existing_pat = builder.nodes[cur].output_idx;
        if (existing_pat == PM_AC_NONE) {
            pm_slice_t repl_copy = {NULL, 0};
            if (repl.len > 0) {
                uint8_t *buf = pm_arena_memdup(arena, repl.ptr, repl.len);
                if (buf == NULL) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory copying replacement string");
                    status = PM_ERR_NOMEM;
                    goto cleanup;
                }
                repl_copy = pm_slice_from_bytes(buf, repl.len);
            }

            pm_ac_pattern_t pat;
            pat.token_len = tok.len;
            pat.replacement = repl_copy;
            pat.first_entry_idx = rules[r].manifest_entry_idx;
            pat.extra_entries = NULL;

            uint32_t pat_idx = pm_ac_builder_add_pattern(&builder, pat);
            if (pat_idx == PM_AC_NONE) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory recording scanner pattern");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
            builder.nodes[cur].output_idx = pat_idx;
        } else {
            /* Duplicate token: merge entry_idx if replacement matches; otherwise keep first. */
            pm_ac_pattern_t *pat = &builder.patterns[existing_pat];
            if (pm_slice_eq(pat->replacement, repl)) {
                if (!pm_pattern_add_owner(pat, rules[r].manifest_entry_idx, arena)) {
                    pm_err_set(err, PM_ERR_NOMEM, "out of memory recording shared pattern owner");
                    status = PM_ERR_NOMEM;
                    goto cleanup;
                }
            }
        }
    }

    /* Count dense tables and sparse CSR edges for compact arena freezing. */
    size_t dense_count = 0;
    size_t sparse_edge_total = 0;
    for (size_t i = 0; i < builder.node_len; i++) {
        if (builder.nodes[i].dense != NULL) {
            dense_count++;
        } else {
            if (!pm_add_size(sparse_edge_total, builder.nodes[i].edge_cnt, &sparse_edge_total)) {
                pm_err_set(err, PM_ERR_OVERFLOW, "scanner edge count overflow");
                status = PM_ERR_OVERFLOW;
                goto cleanup;
            }
        }
    }
    if (sparse_edge_total > PM_AC_MAX_STATES || dense_count > PM_AC_MAX_STATES) {
        pm_err_set(err, PM_ERR_OVERFLOW, "scanner automaton size exceeds 32-bit index limit");
        status = PM_ERR_OVERFLOW;
        goto cleanup;
    }

    size_t dense_elems = 0;
    size_t dense_bytes = 0;
    if (!pm_mul_size(dense_count, 256u, &dense_elems) ||
        !pm_mul_size(dense_elems, sizeof(uint32_t), &dense_bytes)) {
        pm_err_set(err, PM_ERR_OVERFLOW, "scanner dense table size overflow");
        status = PM_ERR_OVERFLOW;
        goto cleanup;
    }

    /* Allocate final immutable automaton arrays from arena. */
    pm_scanner_t *sc = pm_arena_calloc(arena, 1, sizeof(*sc));
    if (sc == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating scanner");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    sc->states = pm_arena_calloc(arena, builder.node_len, sizeof(*sc->states));
    sc->dense_tables = pm_arena_alloc(arena, dense_bytes);
    if (sc->states == NULL || sc->dense_tables == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating scanner state tables");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    if (builder.pat_len > 0) {
        size_t pat_bytes = 0;
        if (!pm_mul_size(builder.pat_len, sizeof(*sc->patterns), &pat_bytes)) {
            pm_err_set(err, PM_ERR_OVERFLOW, "scanner pattern table size overflow");
            status = PM_ERR_OVERFLOW;
            goto cleanup;
        }
        sc->patterns = pm_arena_memdup(arena, builder.patterns, pat_bytes);
        if (sc->patterns == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating scanner patterns");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
    }

    if (sparse_edge_total > 0) {
        size_t next_bytes = 0;
        if (!pm_mul_size(sparse_edge_total, sizeof(*sc->edge_next), &next_bytes)) {
            pm_err_set(err, PM_ERR_OVERFLOW, "scanner edge table size overflow");
            status = PM_ERR_OVERFLOW;
            goto cleanup;
        }
        sc->edge_ch = pm_arena_alloc(arena, sparse_edge_total);
        sc->edge_next = pm_arena_alloc(arena, next_bytes);
        if (sc->edge_ch == NULL || sc->edge_next == NULL) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating scanner edges");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
    }

    sc->state_count = (uint32_t)builder.node_len;
    sc->pattern_count = (uint32_t)builder.pat_len;
    sc->dense_count = (uint32_t)dense_count;
    sc->edge_count = (uint32_t)sparse_edge_total;

    /* Freeze trie nodes into compact dense + sorted CSR representation. */
    uint32_t dense_cursor = 0;
    uint32_t edge_cursor = 0;
    for (size_t i = 0; i < builder.node_len; i++) {
        const pm_build_node_t *bn = &builder.nodes[i];
        pm_ac_state_t *st = &sc->states[i];

        st->fail = 0;
        st->output_idx = bn->output_idx;
        st->dict_link = PM_AC_NONE;

        if (bn->dense != NULL) {
            memcpy(&sc->dense_tables[(size_t)dense_cursor * 256u],
                   bn->dense,
                   256u * sizeof(uint32_t));
            st->edge_off = dense_cursor;
            st->edge_cnt = PM_AC_EDGE_DENSE;
            dense_cursor++;
        } else {
            uint16_t cnt = bn->edge_cnt;
            st->edge_off = edge_cursor;
            st->edge_cnt = cnt;

            uint32_t pos = edge_cursor;
            for (uint32_t e = bn->first_edge; e != PM_AC_NONE; e = builder.edges[e].next_edge) {
                sc->edge_ch[pos] = builder.edges[e].ch;
                sc->edge_next[pos] = builder.edges[e].target;
                pos++;
            }

            /* Insertion-sort sparse edges (< PM_AC_DENSE_THRESHOLD) ascending by byte value. */
            for (uint16_t a = 1; a < cnt; a++) {
                uint8_t key_ch = sc->edge_ch[edge_cursor + a];
                uint32_t key_nxt = sc->edge_next[edge_cursor + a];
                uint16_t b = a;
                while (b > 0 && sc->edge_ch[edge_cursor + b - 1u] > key_ch) {
                    sc->edge_ch[edge_cursor + b] = sc->edge_ch[edge_cursor + b - 1u];
                    sc->edge_next[edge_cursor + b] = sc->edge_next[edge_cursor + b - 1u];
                    b--;
                }
                sc->edge_ch[edge_cursor + b] = key_ch;
                sc->edge_next[edge_cursor + b] = key_nxt;
            }

            edge_cursor += cnt;
        }
    }

    /* Compute BFS failure links and dictionary-suffix output chains. */
    size_t queue_bytes = 0;
    if (!pm_mul_size(builder.node_len, sizeof(*queue), &queue_bytes)) {
        pm_err_set(err, PM_ERR_OVERFLOW, "scanner BFS queue size overflow");
        status = PM_ERR_OVERFLOW;
        goto cleanup;
    }
    queue = malloc(queue_bytes);
    if (queue == NULL) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory allocating scanner BFS queue");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    size_t q_head = 0;
    size_t q_tail = 0;
    uint32_t *root_tbl = &sc->dense_tables[0];
    for (size_t b = 0; b < 256u; b++) {
        uint32_t child = root_tbl[b];
        if (child != PM_AC_NONE) {
            sc->states[child].fail = 0;
            sc->states[child].dict_link = PM_AC_NONE;
            queue[q_tail++] = child;
        } else {
            /* Make root transitions total so scanning stays branch-free at root. */
            root_tbl[b] = 0;
        }
    }

    while (q_head < q_tail) {
        uint32_t u = queue[q_head++];
        const pm_ac_state_t *ust = &sc->states[u];

        if (ust->edge_cnt == PM_AC_EDGE_DENSE) {
            const uint32_t *tbl = &sc->dense_tables[(size_t)ust->edge_off * 256u];
            for (size_t b = 0; b < 256u; b++) {
                uint32_t v = tbl[b];
                if (v == PM_AC_NONE) {
                    continue;
                }
                pm_ac_link_child(sc, u, (uint8_t)b, v);
                queue[q_tail++] = v;
            }
        } else {
            uint32_t off = ust->edge_off;
            uint16_t cnt = ust->edge_cnt;
            for (uint16_t j = 0; j < cnt; j++) {
                uint8_t ch = sc->edge_ch[off + j];
                uint32_t v = sc->edge_next[off + j];
                pm_ac_link_child(sc, u, ch, v);
                queue[q_tail++] = v;
            }
        }
    }

    *out_scanner = sc;
    status = PM_OK;

cleanup:
    free(queue);
    pm_ac_builder_free(&builder);
    return status;
}

/* -------------------------------------------------------------------------
 * Single-Pass Leftmost-Longest Binary-Safe Rewrite
 * ------------------------------------------------------------------------- */

static int pm_candidate_cmp(const void *a, const void *b) {
    const pm_scan_candidate_t *ca = (const pm_scan_candidate_t *)a;
    const pm_scan_candidate_t *cb = (const pm_scan_candidate_t *)b;

    /* Primary: start ASC */
    if (ca->start < cb->start) {
        return -1;
    }
    if (ca->start > cb->start) {
        return 1;
    }
    /* Secondary: length DESC (equivalently end DESC when start == start) */
    if (ca->end > cb->end) {
        return -1;
    }
    if (ca->end < cb->end) {
        return 1;
    }
    /* Deterministic tie-breaker */
    if (ca->pat_idx < cb->pat_idx) {
        return -1;
    }
    if (ca->pat_idx > cb->pat_idx) {
        return 1;
    }
    return 0;
}

static inline void pm_mark_pattern_used(const pm_ac_pattern_t *pat,
                                        _Atomic uint_least8_t *entry_used,
                                        size_t entry_used_count) {
    if (pat->first_entry_idx != PM_MANIFEST_ENTRY_NONE &&
        pat->first_entry_idx < entry_used_count) {
        atomic_store_explicit(&entry_used[pat->first_entry_idx],
                              (uint_least8_t)1u,
                              memory_order_relaxed);
    }
    for (const pm_pat_owner_t *cur = pat->extra_entries; cur != NULL; cur = cur->next) {
        if (cur->entry_idx < entry_used_count) {
            atomic_store_explicit(&entry_used[cur->entry_idx],
                                  (uint_least8_t)1u,
                                  memory_order_relaxed);
        }
    }
}

pm_status_t pm_scanner_rewrite(const pm_scanner_t *scanner,
                               pm_slice_t input,
                               pm_buf_t *output,
                               pm_scan_scratch_t *scratch,
                               _Atomic uint_least8_t *entry_used,
                               size_t entry_used_count,
                               bool *out_changed,
                               pm_err_t *err) {
    pm_err_clear(err);
    if (out_changed != NULL) {
        *out_changed = false;
    }

    if (scanner == NULL || output == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "scanner rewrite arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }
    if (input.len > 0 && input.ptr == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "scanner input slice has NULL data with non-zero length");
        return PM_ERR_INTERNAL;
    }

    /* Fast path: empty automaton or empty input never modifies output. */
    if (scanner->pattern_count == 0 || input.len == 0) {
        return PM_OK;
    }

    pm_scan_scratch_t local_scratch;
    pm_scan_scratch_t *work = scratch;
    if (work == NULL) {
        pm_scan_scratch_init(&local_scratch);
        work = &local_scratch;
    } else {
        pm_scan_scratch_reset(work);
    }

    pm_status_t status = PM_OK;
    const pm_ac_state_t *states = scanner->states;
    const pm_ac_pattern_t *patterns = scanner->patterns;
    const uint32_t *root_next = &scanner->dense_tables[0];
    const uint8_t *buf = input.ptr;
    const size_t len = input.len;

    uint32_t state = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = buf[i];
        while (state != 0) {
            uint32_t nxt = pm_ac_step_nonroot(scanner, state, b);
            if (nxt != PM_AC_NONE) {
                state = nxt;
                goto stepped;
            }
            state = states[state].fail;
        }
        state = root_next[b];

    stepped:
        if (states[state].output_idx != PM_AC_NONE || states[state].dict_link != PM_AC_NONE) {
            size_t end = i + 1u;
            /* Right-boundary guard is shared across all matches ending at `end`. */
            if (end == len || !PM_RIGHT_BLOCK[buf[end]]) {
                uint32_t out_state = (states[state].output_idx != PM_AC_NONE)
                                         ? state
                                         : states[state].dict_link;
                while (out_state != PM_AC_NONE) {
                    uint32_t pat_idx = states[out_state].output_idx;
                    size_t pat_len = patterns[pat_idx].token_len;
                    size_t start = end - pat_len;
                    if (start == 0 || !PM_LEFT_BLOCK[buf[start - 1u]]) {
                        pm_scan_candidate_t cand = {start, end, pat_idx};
                        if (!pm_scan_scratch_push(work, cand)) {
                            pm_err_set(err, PM_ERR_NOMEM,
                                       "out of memory collecting scanner match candidates");
                            status = PM_ERR_NOMEM;
                            goto cleanup;
                        }
                    }
                    out_state = states[out_state].dict_link;
                }
            }
        }
    }

    /* Zero boundary-valid matches -> untouched fast path (no copy into output). */
    if (work->len == 0) {
        status = PM_OK;
        goto cleanup;
    }

    /* Sort candidates by (start ASC, end DESC) if not already in exact order. */
    if (work->len > 1) {
        bool already_sorted = true;
        for (size_t k = 1; k < work->len; k++) {
            if (pm_candidate_cmp(&work->candidates[k - 1u], &work->candidates[k]) > 0) {
                already_sorted = false;
                break;
            }
        }
        if (!already_sorted) {
            qsort(work->candidates, work->len, sizeof(*work->candidates), pm_candidate_cmp);
        }
    }

    /* Emit leftmost-longest non-overlapping replacements in one copy pass. */
    pm_buf_reset(output);
    (void)pm_buf_reserve(output, len);

    size_t cursor = 0;
    for (size_t c = 0; c < work->len; c++) {
        pm_scan_candidate_t cand = work->candidates[c];
        if (cand.start < cursor) {
            continue;
        }
        if (cand.start > cursor) {
            if (!pm_buf_append(output, buf + cursor, cand.start - cursor)) {
                pm_buf_reset(output);
                pm_err_set(err, PM_ERR_NOMEM, "out of memory writing rewritten output");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
        }
        const pm_ac_pattern_t *pat = &patterns[cand.pat_idx];
        if (pat->replacement.len > 0) {
            if (!pm_buf_append(output, pat->replacement.ptr, pat->replacement.len)) {
                pm_buf_reset(output);
                pm_err_set(err, PM_ERR_NOMEM, "out of memory writing replacement bytes");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
        }
        if (entry_used != NULL) {
            pm_mark_pattern_used(pat, entry_used, entry_used_count);
        }
        cursor = cand.end;
    }

    if (cursor < len) {
        if (!pm_buf_append(output, buf + cursor, len - cursor)) {
            pm_buf_reset(output);
            pm_err_set(err, PM_ERR_NOMEM, "out of memory writing trailing bytes");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
    }

    if (out_changed != NULL) {
        *out_changed = true;
    }
    status = PM_OK;

cleanup:
    if (scratch == NULL) {
        pm_scan_scratch_free(&local_scratch);
    }
    return status;
}

/* -------------------------------------------------------------------------
 * Token Rule Accumulator Helpers (Used by Site & Revved Token Builders)
 * ------------------------------------------------------------------------- */

typedef struct {
    pm_scan_rule_t *items;
    size_t len;
    size_t cap;
    pm_arena_t tmp_arena;
} pm_rule_list_t;

static void pm_rule_list_init(pm_rule_list_t *list) {
    list->items = NULL;
    list->len = 0;
    list->cap = 0;
    pm_arena_init(&list->tmp_arena, 0);
}

static void pm_rule_list_free(pm_rule_list_t *list) {
    free(list->items);
    list->items = NULL;
    list->len = 0;
    list->cap = 0;
    pm_arena_destroy(&list->tmp_arena);
}

static bool pm_rule_list_add_copy(pm_rule_list_t *list,
                                  pm_slice_t token,
                                  pm_slice_t replacement,
                                  size_t entry_idx) {
    if (token.len == 0) {
        return true;
    }
    if (list->len == list->cap) {
        size_t new_cap = (list->cap == 0) ? 64u : 0u;
        if (list->cap > 0 && !pm_mul_size(list->cap, 2u, &new_cap)) {
            return false;
        }
        size_t bytes = 0;
        if (!pm_mul_size(new_cap, sizeof(*list->items), &bytes)) {
            return false;
        }
        pm_scan_rule_t *grown = realloc(list->items, bytes);
        if (grown == NULL) {
            return false;
        }
        list->items = grown;
        list->cap = new_cap;
    }

    uint8_t *tok_copy = pm_arena_memdup(&list->tmp_arena, token.ptr, token.len);
    if (tok_copy == NULL) {
        return false;
    }

    list->items[list->len].token = pm_slice_from_bytes(tok_copy, token.len);
    list->items[list->len].replacement = replacement;
    list->items[list->len].manifest_entry_idx = entry_idx;
    list->len++;
    return true;
}

static bool pm_rule_list_add_path_variants(pm_rule_list_t *list,
                                           pm_slice_t literal_path,
                                           pm_slice_t replacement,
                                           size_t entry_idx,
                                           pm_buf_t *enc_buf) {
    if (!pm_rule_list_add_copy(list, literal_path, replacement, entry_idx)) {
        return false;
    }
    if (!pm_encode_rfc3986_path(literal_path, enc_buf)) {
        return false;
    }
    pm_slice_t encoded = pm_buf_as_slice(enc_buf);
    if (!pm_slice_eq(literal_path, encoded)) {
        if (!pm_rule_list_add_copy(list, encoded, replacement, entry_idx)) {
            return false;
        }
    }
    return true;
}

/*
 * Adds an external "https://..." source key verbatim, plus a variant where
 * only the path component (between authority and optional ?query/#fragment) is
 * RFC 3986 encoded if that differs from the literal key.
 */
static bool pm_rule_list_add_external_variants(pm_rule_list_t *list,
                                               pm_slice_t source_key,
                                               pm_slice_t replacement,
                                               size_t entry_idx,
                                               pm_buf_t *enc_path_buf,
                                               pm_buf_t *full_buf) {
    if (!pm_rule_list_add_copy(list, source_key, replacement, entry_idx)) {
        return false;
    }

    static const char https_prefix[] = "https://";
    const size_t prefix_len = sizeof(https_prefix) - 1u;
    if (!pm_slice_starts_with(source_key, pm_slice_from_bytes(https_prefix, prefix_len))) {
        return true;
    }

    size_t path_start = prefix_len;
    while (path_start < source_key.len &&
           source_key.ptr[path_start] != (uint8_t)'/' &&
           source_key.ptr[path_start] != (uint8_t)'?' &&
           source_key.ptr[path_start] != (uint8_t)'#') {
        path_start++;
    }
    if (path_start >= source_key.len || source_key.ptr[path_start] != (uint8_t)'/') {
        return true; /* no path component to encode */
    }

    size_t path_end = path_start;
    while (path_end < source_key.len &&
           source_key.ptr[path_end] != (uint8_t)'?' &&
           source_key.ptr[path_end] != (uint8_t)'#') {
        path_end++;
    }

    pm_slice_t path_part = pm_slice_from_bytes(source_key.ptr + path_start, path_end - path_start);
    if (!pm_encode_rfc3986_path(path_part, enc_path_buf)) {
        return false;
    }
    pm_slice_t enc_path = pm_buf_as_slice(enc_path_buf);
    if (pm_slice_eq(path_part, enc_path)) {
        return true;
    }

    pm_buf_reset(full_buf);
    if (!pm_buf_append(full_buf, source_key.ptr, path_start) ||
        !pm_buf_append_slice(full_buf, enc_path) ||
        !pm_buf_append(full_buf, source_key.ptr + path_end, source_key.len - path_end)) {
        return false;
    }

    return pm_rule_list_add_copy(list, pm_buf_as_slice(full_buf), replacement, entry_idx);
}

static bool pm_rule_list_add_source_key(pm_rule_list_t *list,
                                        const pm_manifest_entry_t *entry,
                                        size_t entry_idx,
                                        pm_buf_t *enc_buf,
                                        pm_buf_t *full_buf) {
    if (entry->is_external ||
        pm_slice_starts_with(entry->source_key, pm_slice_from_cstr("https://"))) {
        return pm_rule_list_add_external_variants(list,
                                                  entry->source_key,
                                                  entry->target_url,
                                                  entry_idx,
                                                  enc_buf,
                                                  full_buf);
    }
    return pm_rule_list_add_path_variants(list,
                                          entry->source_key,
                                          entry->target_url,
                                          entry_idx,
                                          enc_buf);
}

static bool pm_build_canonical_root_revved(pm_slice_t revved_path,
                                           pm_buf_t *norm_buf,
                                           pm_buf_t *root_buf,
                                           pm_err_t *err) {
    if (!pm_normalize_rel_path(revved_path, norm_buf, err)) {
        return false;
    }
    pm_buf_reset(root_buf);
    if (!pm_buf_append_byte(root_buf, (uint8_t)'/') ||
        !pm_buf_append_slice(root_buf, pm_buf_as_slice(norm_buf)) ||
        !pm_buf_append_nul(root_buf)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory building canonical revved path");
        return false;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Token Builder: Site Files Automaton
 * ------------------------------------------------------------------------- */

pm_status_t pm_scanner_compile_site(const pm_manifest_t *manifest,
                                    bool match_revved,
                                    pm_arena_t *arena,
                                    pm_scanner_t **out_scanner,
                                    pm_err_t *err) {
    pm_err_clear(err);

    if (manifest == NULL || arena == NULL || out_scanner == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "site scanner compile arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }
    *out_scanner = NULL;

    if (manifest->count == 0) {
        return pm_scanner_compile(NULL, 0, arena, out_scanner, err);
    }
    if (manifest->entries == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "manifest entries must not be NULL when count > 0");
        return PM_ERR_INTERNAL;
    }

    pm_rule_list_t rules;
    pm_buf_t enc_buf;
    pm_buf_t full_buf;
    pm_buf_t norm_buf;
    pm_buf_t root_rev_buf;
    pm_rule_list_init(&rules);
    pm_buf_init(&enc_buf);
    pm_buf_init(&full_buf);
    pm_buf_init(&norm_buf);
    pm_buf_init(&root_rev_buf);

    pm_status_t status = PM_OK;

    for (size_t i = 0; i < manifest->count; i++) {
        const pm_manifest_entry_t *e = &manifest->entries[i];
        if (e->source_key.len == 0 || e->source_key.ptr == NULL) {
            pm_err_set(err, PM_ERR_MANIFEST, "manifest entry %zu has empty source_key", i);
            status = PM_ERR_MANIFEST;
            goto cleanup;
        }
        if (e->target_url.len == 0 || e->target_url.ptr == NULL) {
            pm_err_set(err, PM_ERR_INTERNAL, "manifest entry %zu has empty target_url", i);
            status = PM_ERR_INTERNAL;
            goto cleanup;
        }

        if (!pm_rule_list_add_source_key(&rules, e, i, &enc_buf, &full_buf)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory building site scanner rules");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        if (match_revved) {
            if (!pm_build_canonical_root_revved(e->revved_path, &norm_buf, &root_rev_buf, err)) {
                status = (err != NULL && err->code != PM_OK)
                             ? (pm_status_t)err->code
                             : PM_ERR_MANIFEST;
                goto cleanup;
            }
            if (!pm_rule_list_add_path_variants(&rules,
                                                pm_buf_as_slice(&root_rev_buf),
                                                e->target_url,
                                                i,
                                                &enc_buf)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory building revved-path site rules");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
        }
    }

    status = pm_scanner_compile(rules.items, rules.len, arena, out_scanner, err);

cleanup:
    pm_buf_free(&enc_buf);
    pm_buf_free(&full_buf);
    pm_buf_free(&norm_buf);
    pm_buf_free(&root_rev_buf);
    pm_rule_list_free(&rules);
    return status;
}

/* -------------------------------------------------------------------------
 * Token Builder: Revved Textual Asset Automaton
 * ------------------------------------------------------------------------- */

static bool pm_is_current_dir_slice(pm_slice_t s) {
    if (s.len == 0) {
        return true;
    }
    if (pm_slice_eq(s, pm_slice_from_cstr(".")) ||
        pm_slice_eq(s, pm_slice_from_cstr("./")) ||
        pm_slice_eq(s, pm_slice_from_cstr("/"))) {
        return true;
    }
    return false;
}

pm_status_t pm_scanner_compile_revved(const pm_manifest_t *manifest,
                                      pm_slice_t rev_dir,
                                      pm_slice_t asset_subdir_rel_to_rev_dir,
                                      pm_arena_t *arena,
                                      pm_scanner_t **out_scanner,
                                      pm_err_t *err) {
    pm_err_clear(err);

    if (manifest == NULL || arena == NULL || out_scanner == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "revved scanner compile arguments must not be NULL");
        return PM_ERR_INTERNAL;
    }
    *out_scanner = NULL;

    if (manifest->count == 0) {
        return pm_scanner_compile(NULL, 0, arena, out_scanner, err);
    }
    if (manifest->entries == NULL) {
        pm_err_set(err, PM_ERR_INTERNAL, "manifest entries must not be NULL when count > 0");
        return PM_ERR_INTERNAL;
    }

    if (cwk_path_get_style() != CWK_STYLE_UNIX) {
        cwk_path_set_style(CWK_STYLE_UNIX);
    }

    pm_rule_list_t rules;
    pm_buf_t norm_rev_dir;
    pm_buf_t norm_subdir;
    pm_buf_t base_dir;
    pm_buf_t norm_target;
    pm_buf_t root_target;
    pm_buf_t rel_buf;
    pm_buf_t dot_rel_buf;
    pm_buf_t enc_buf;
    pm_buf_t full_buf;

    pm_rule_list_init(&rules);
    pm_buf_init(&norm_rev_dir);
    pm_buf_init(&norm_subdir);
    pm_buf_init(&base_dir);
    pm_buf_init(&norm_target);
    pm_buf_init(&root_target);
    pm_buf_init(&rel_buf);
    pm_buf_init(&dot_rel_buf);
    pm_buf_init(&enc_buf);
    pm_buf_init(&full_buf);

    pm_status_t status = PM_OK;

    if (!pm_normalize_rel_path(rev_dir, &norm_rev_dir, err)) {
        status = (err != NULL && err->code != PM_OK) ? (pm_status_t)err->code : PM_ERR_URL;
        goto cleanup;
    }

    if (!pm_buf_append_byte(&base_dir, (uint8_t)'/') ||
        !pm_buf_append_slice(&base_dir, pm_buf_as_slice(&norm_rev_dir))) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory building revved base directory");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    if (!pm_is_current_dir_slice(asset_subdir_rel_to_rev_dir)) {
        if (!pm_normalize_rel_path(asset_subdir_rel_to_rev_dir, &norm_subdir, err)) {
            status = (err != NULL && err->code != PM_OK) ? (pm_status_t)err->code : PM_ERR_URL;
            goto cleanup;
        }
        if (!pm_buf_append_byte(&base_dir, (uint8_t)'/') ||
            !pm_buf_append_slice(&base_dir, pm_buf_as_slice(&norm_subdir))) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory building revved asset directory");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
    }

    if (!pm_buf_append_nul(&base_dir)) {
        pm_err_set(err, PM_ERR_NOMEM, "out of memory terminating revved asset directory");
        status = PM_ERR_NOMEM;
        goto cleanup;
    }

    for (size_t i = 0; i < manifest->count; i++) {
        const pm_manifest_entry_t *e = &manifest->entries[i];
        if (e->source_key.len == 0 || e->source_key.ptr == NULL) {
            pm_err_set(err, PM_ERR_MANIFEST, "manifest entry %zu has empty source_key", i);
            status = PM_ERR_MANIFEST;
            goto cleanup;
        }
        if (e->target_url.len == 0 || e->target_url.ptr == NULL) {
            pm_err_set(err, PM_ERR_INTERNAL, "manifest entry %zu has empty target_url", i);
            status = PM_ERR_INTERNAL;
            goto cleanup;
        }

        if (!pm_build_canonical_root_revved(e->revved_path, &norm_target, &root_target, err)) {
            status = (err != NULL && err->code != PM_OK)
                         ? (pm_status_t)err->code
                         : PM_ERR_MANIFEST;
            goto cleanup;
        }

        /* 1. Compute canonical relative path from base_dir to /<norm_revved>. */
        size_t rel_len = cwk_path_get_relative((const char *)base_dir.data,
                                               (const char *)root_target.data,
                                               NULL,
                                               0);
        if (rel_len > 0) {
            size_t rel_cap = 0;
            pm_buf_reset(&rel_buf);
            if (!pm_add_size(rel_len, 1u, &rel_cap) || !pm_buf_reserve(&rel_buf, rel_cap)) {
                pm_err_set(err, PM_ERR_NOMEM, "out of memory computing relative revved path");
                status = PM_ERR_NOMEM;
                goto cleanup;
            }
            cwk_path_get_relative((const char *)base_dir.data,
                                  (const char *)root_target.data,
                                  (char *)rel_buf.data,
                                  rel_cap);
            rel_buf.len = rel_len;

            pm_slice_t rel = pm_buf_as_slice(&rel_buf);
            if (!pm_slice_eq(rel, pm_slice_from_cstr("."))) {
                bool is_parent = pm_slice_starts_with(rel, pm_slice_from_cstr("../")) ||
                                 pm_slice_eq(rel, pm_slice_from_cstr(".."));
                if (is_parent) {
                    /* Parent or sibling directory: "../img/hero.<hash>.webp" */
                    if (!pm_rule_list_add_path_variants(&rules, rel, e->target_url, i, &enc_buf)) {
                        pm_err_set(err, PM_ERR_NOMEM, "out of memory adding relative rule");
                        status = PM_ERR_NOMEM;
                        goto cleanup;
                    }
                } else {
                    /* Same dir or subdirectory: always add "./<rel>" */
                    pm_buf_reset(&dot_rel_buf);
                    if (!pm_buf_append(&dot_rel_buf, "./", 2u) ||
                        !pm_buf_append_slice(&dot_rel_buf, rel)) {
                        pm_err_set(err, PM_ERR_NOMEM, "out of memory building './' relative rule");
                        status = PM_ERR_NOMEM;
                        goto cleanup;
                    }
                    if (!pm_rule_list_add_path_variants(&rules,
                                                        pm_buf_as_slice(&dot_rel_buf),
                                                        e->target_url,
                                                        i,
                                                        &enc_buf)) {
                        pm_err_set(err, PM_ERR_NOMEM, "out of memory adding './' relative rule");
                        status = PM_ERR_NOMEM;
                        goto cleanup;
                    }

                    /* For subdirectories (contains '/'), also add bare "<sub/file>". */
                    if (memchr(rel.ptr, '/', rel.len) != NULL) {
                        if (!pm_rule_list_add_path_variants(&rules, rel, e->target_url, i, &enc_buf)) {
                            pm_err_set(err, PM_ERR_NOMEM, "out of memory adding subdir relative rule");
                            status = PM_ERR_NOMEM;
                            goto cleanup;
                        }
                    }
                }
            }
        }

        /* 2. Canonical root-relative revved path ("/<norm_revved>", literal + encoded). */
        if (!pm_rule_list_add_path_variants(&rules,
                                            pm_buf_as_slice(&root_target),
                                            e->target_url,
                                            i,
                                            &enc_buf)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory adding root-relative revved rule");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }

        /* 3. Manifest source_key (literal + encoded). */
        if (!pm_rule_list_add_source_key(&rules, e, i, &enc_buf, &full_buf)) {
            pm_err_set(err, PM_ERR_NOMEM, "out of memory adding source_key rule");
            status = PM_ERR_NOMEM;
            goto cleanup;
        }
    }

    status = pm_scanner_compile(rules.items, rules.len, arena, out_scanner, err);

cleanup:
    pm_buf_free(&norm_rev_dir);
    pm_buf_free(&norm_subdir);
    pm_buf_free(&base_dir);
    pm_buf_free(&norm_target);
    pm_buf_free(&root_target);
    pm_buf_free(&rel_buf);
    pm_buf_free(&dot_rel_buf);
    pm_buf_free(&enc_buf);
    pm_buf_free(&full_buf);
    pm_rule_list_free(&rules);
    return status;
}
