#include "glob.h"

#include <string.h>

/* -------------------------------------------------------------------------
 * ASCII helpers
 * ------------------------------------------------------------------------- */

static inline uint8_t glob_ascii_lower(uint8_t c) {
    if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
        return (uint8_t)(c + ((uint8_t)'a' - (uint8_t)'A'));
    }
    return c;
}

static inline uint8_t glob_ascii_upper(uint8_t c) {
    if (c >= (uint8_t)'a' && c <= (uint8_t)'z') {
        return (uint8_t)(c - ((uint8_t)'a' - (uint8_t)'A'));
    }
    return c;
}

static inline bool glob_is_ascii_alpha(uint8_t c) {
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
           (c >= (uint8_t)'a' && c <= (uint8_t)'z');
}

static inline bool glob_is_control_byte(uint8_t c) {
    return c < (uint8_t)0x20 || c == (uint8_t)0x7F;
}

/* -------------------------------------------------------------------------
 * Key normalization
 * ------------------------------------------------------------------------- */

facet_slice_t facet_glob_normalize_key(facet_slice_t source_key) {
    if (source_key.ptr == NULL || source_key.len == 0) {
        facet_slice_t empty = {NULL, 0};
        return empty;
    }
    if (source_key.ptr[0] == (uint8_t)'/') {
        facet_slice_t trimmed = {source_key.ptr + 1, source_key.len - 1};
        return trimmed;
    }
    return source_key;
}

/* -------------------------------------------------------------------------
 * Character class parsing and matching
 * ------------------------------------------------------------------------- */

/*
 * Validates a character class starting at `pat.ptr[open_pos] == '['`.
 * On success, stores the index immediately after the closing ']' in `*end_out`
 * and returns FACET_OK.
 */
static facet_status_t glob_validate_char_class(facet_slice_t pat,
                                            size_t open_pos,
                                            size_t *end_out,
                                            facet_err_t *err) {
    size_t i = open_pos + 1;
    if (i >= pat.len) {
        facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has unclosed character class");
        return FACET_ERR_ROUTE;
    }

    if (pat.ptr[i] == (uint8_t)'!' || pat.ptr[i] == (uint8_t)'^') {
        i++;
        if (i >= pat.len) {
            facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has unclosed character class");
            return FACET_ERR_ROUTE;
        }
    }

    bool first = true;
    while (i < pat.len) {
        if (!first && pat.ptr[i] == (uint8_t)']') {
            *end_out = i + 1;
            return FACET_OK;
        }
        first = false;

        uint8_t lo = 0;
        if (pat.ptr[i] == (uint8_t)'\\') {
            if (i + 1 >= pat.len) {
                facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has unclosed character class");
                return FACET_ERR_ROUTE;
            }
            lo = pat.ptr[i + 1];
            i += 2;
        } else {
            lo = pat.ptr[i];
            i++;
        }

        if (i < pat.len && pat.ptr[i] == (uint8_t)'-' &&
            i + 1 < pat.len && pat.ptr[i + 1] != (uint8_t)']') {
            i++; /* consume '-' */
            uint8_t hi = 0;
            if (pat.ptr[i] == (uint8_t)'\\') {
                if (i + 1 >= pat.len) {
                    facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has unclosed character class");
                    return FACET_ERR_ROUTE;
                }
                hi = pat.ptr[i + 1];
                i += 2;
            } else {
                hi = pat.ptr[i];
                i++;
            }

            if (lo > hi) {
                facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has inverted character class range");
                return FACET_ERR_ROUTE;
            }
        }
    }

    facet_err_set(err, FACET_ERR_ROUTE, "glob pattern has unclosed character class");
    return FACET_ERR_ROUTE;
}

/*
 * Matches a single subject byte `sc` against the character class starting at
 * `pat.ptr[open_pos] == '['`. Never matches '/'.
 * Returns false only if the class itself is malformed.
 */
static bool glob_match_char_class(facet_slice_t pat,
                                  size_t open_pos,
                                  uint8_t sc,
                                  size_t *end_out,
                                  bool *matched_out) {
    size_t i = open_pos + 1;
    if (i >= pat.len) {
        return false;
    }

    bool negated = false;
    if (pat.ptr[i] == (uint8_t)'!' || pat.ptr[i] == (uint8_t)'^') {
        negated = true;
        i++;
        if (i >= pat.len) {
            return false;
        }
    }

    bool hit = false;
    bool is_alpha = glob_is_ascii_alpha(sc);
    uint8_t sc_lo = glob_ascii_lower(sc);
    uint8_t sc_hi = glob_ascii_upper(sc);

    bool first = true;
    while (i < pat.len) {
        if (!first && pat.ptr[i] == (uint8_t)']') {
            *end_out = i + 1;
            if (sc == (uint8_t)'/') {
                *matched_out = false;
            } else {
                *matched_out = negated ? !hit : hit;
            }
            return true;
        }
        first = false;

        uint8_t lo = 0;
        if (pat.ptr[i] == (uint8_t)'\\') {
            if (i + 1 >= pat.len) {
                return false;
            }
            lo = pat.ptr[i + 1];
            i += 2;
        } else {
            lo = pat.ptr[i];
            i++;
        }

        if (i < pat.len && pat.ptr[i] == (uint8_t)'-' &&
            i + 1 < pat.len && pat.ptr[i + 1] != (uint8_t)']') {
            i++; /* consume '-' */
            uint8_t hi = 0;
            if (pat.ptr[i] == (uint8_t)'\\') {
                if (i + 1 >= pat.len) {
                    return false;
                }
                hi = pat.ptr[i + 1];
                i += 2;
            } else {
                hi = pat.ptr[i];
                i++;
            }

            if (lo > hi) {
                return false;
            }

            if (!hit) {
                if (is_alpha) {
                    if ((sc_lo >= lo && sc_lo <= hi) || (sc_hi >= lo && sc_hi <= hi)) {
                        hit = true;
                    }
                } else if (sc >= lo && sc <= hi) {
                    hit = true;
                }
            }
        } else {
            if (!hit && sc_lo == glob_ascii_lower(lo)) {
                hit = true;
            }
        }
    }

    return false;
}

/* -------------------------------------------------------------------------
 * Pattern validation (recursive descent over brace groups, O(P) time)
 * ------------------------------------------------------------------------- */

typedef struct {
    facet_slice_t pat;
    size_t pos;
    size_t brace_groups;
    facet_err_t *err;
} glob_validator_t;

static facet_status_t glob_validate_seq(glob_validator_t *v,
                                     size_t brace_depth,
                                     size_t *expansions_out);

static facet_status_t glob_validate_brace_group(glob_validator_t *v,
                                             size_t brace_depth,
                                             size_t *expansions_out) {
    if (brace_depth > FACET_GLOB_MAX_BRACE_DEPTH) {
        facet_err_set(v->err, FACET_ERR_ROUTE,
                   "glob pattern exceeds maximum brace nesting depth");
        return FACET_ERR_ROUTE;
    }

    v->brace_groups++;
    if (v->brace_groups > FACET_GLOB_MAX_BRACE_GROUPS) {
        facet_err_set(v->err, FACET_ERR_ROUTE,
                   "glob pattern exceeds maximum brace complexity");
        return FACET_ERR_ROUTE;
    }

    size_t total_alts = 0;
    for (;;) {
        size_t alt_exp = 0;
        facet_status_t st = glob_validate_seq(v, brace_depth, &alt_exp);
        if (st != FACET_OK) {
            return st;
        }

        if (!facet_add_size(total_alts, alt_exp, &total_alts) ||
            total_alts > FACET_GLOB_MAX_EXPANSIONS) {
            facet_err_set(v->err, FACET_ERR_ROUTE,
                       "glob pattern exceeds maximum brace complexity");
            return FACET_ERR_ROUTE;
        }

        if (v->pos >= v->pat.len) {
            facet_err_set(v->err, FACET_ERR_ROUTE, "glob pattern has unclosed brace");
            return FACET_ERR_ROUTE;
        }

        uint8_t sep = v->pat.ptr[v->pos];
        if (sep == (uint8_t)',') {
            v->pos++; /* consume ',' and parse next alternative */
            continue;
        }
        if (sep == (uint8_t)'}') {
            v->pos++; /* consume '}' */
            *expansions_out = total_alts;
            return FACET_OK;
        }

        facet_err_set(v->err, FACET_ERR_ROUTE, "glob pattern has unclosed brace");
        return FACET_ERR_ROUTE;
    }
}

static facet_status_t glob_validate_seq(glob_validator_t *v,
                                     size_t brace_depth,
                                     size_t *expansions_out) {
    size_t product = 1;

    while (v->pos < v->pat.len) {
        uint8_t c = v->pat.ptr[v->pos];

        if (c == (uint8_t)'\\') {
            if (v->pos + 1 >= v->pat.len) {
                facet_err_set(v->err, FACET_ERR_ROUTE, "glob pattern has trailing escape");
                return FACET_ERR_ROUTE;
            }
            v->pos += 2;
            continue;
        }

        if (c == (uint8_t)'[') {
            size_t class_end = 0;
            facet_status_t st = glob_validate_char_class(v->pat, v->pos, &class_end, v->err);
            if (st != FACET_OK) {
                return st;
            }
            v->pos = class_end;
            continue;
        }

        if (c == (uint8_t)'{') {
            v->pos++; /* consume '{' */
            size_t group_exp = 0;
            facet_status_t st = glob_validate_brace_group(v, brace_depth + 1, &group_exp);
            if (st != FACET_OK) {
                return st;
            }
            if (!facet_mul_size(product, group_exp, &product) ||
                product > FACET_GLOB_MAX_EXPANSIONS) {
                facet_err_set(v->err, FACET_ERR_ROUTE,
                           "glob pattern exceeds maximum brace complexity");
                return FACET_ERR_ROUTE;
            }
            continue;
        }

        if (c == (uint8_t)'}') {
            if (brace_depth == 0) {
                facet_err_set(v->err, FACET_ERR_ROUTE,
                           "glob pattern has unmatched closing brace");
                return FACET_ERR_ROUTE;
            }
            break;
        }

        if (c == (uint8_t)',' && brace_depth > 0) {
            break;
        }

        v->pos++;
    }

    *expansions_out = product;
    return FACET_OK;
}

facet_status_t facet_glob_validate(facet_slice_t pattern, facet_err_t *err) {
    facet_err_clear(err);

    if (pattern.ptr == NULL || pattern.len == 0) {
        facet_err_set(err, FACET_ERR_ROUTE, "glob pattern must not be empty");
        return FACET_ERR_ROUTE;
    }

    if (pattern.len > FACET_GLOB_MAX_PATTERN_LEN) {
        facet_err_set(err, FACET_ERR_ROUTE, "glob pattern exceeds maximum length");
        return FACET_ERR_ROUTE;
    }

    for (size_t i = 0; i < pattern.len; i++) {
        if (glob_is_control_byte(pattern.ptr[i])) {
            facet_err_set(err, FACET_ERR_ROUTE, "glob pattern contains control byte");
            return FACET_ERR_ROUTE;
        }
    }

    glob_validator_t v = {
        .pat = pattern,
        .pos = 0,
        .brace_groups = 0,
        .err = err
    };
    size_t total_expansions = 0;
    return glob_validate_seq(&v, 0, &total_expansions);
}

/* -------------------------------------------------------------------------
 * Brace-free doublestar matcher (two-level star / doublestar backtrack)
 * ------------------------------------------------------------------------- */

typedef enum {
    FACET_DSTAR_NONE = 0,
    FACET_DSTAR_ANY,   /* bare '**': matches 0+ of any byte including '/' */
    FACET_DSTAR_SLASH  /* segment-bounded doublestar + '/': matches 0+ segments */
} facet_dstar_mode_t;

static bool glob_match_nobrace(facet_slice_t pat, facet_slice_t subj, size_t *steps) {
    size_t pi = 0;
    size_t si = 0;
    bool at_seg_start = true;

    bool has_star = false;
    size_t star_p = 0;
    size_t star_s = 0;

    facet_dstar_mode_t dstar_mode = FACET_DSTAR_NONE;
    size_t dstar_p = 0;
    size_t dstar_s = 0;

    for (;;) {
        if (*steps >= FACET_GLOB_MAX_STEPS) {
            return false;
        }
        (*steps)++;

        if (pi < pat.len) {
            uint8_t pc = pat.ptr[pi];

            if (pc == (uint8_t)'*') {
                size_t stars = 0;
                while (pi + stars < pat.len && pat.ptr[pi + stars] == (uint8_t)'*') {
                    stars++;
                }

                if (stars >= 2) {
                    pi += stars;
                    if (at_seg_start && pi < pat.len && pat.ptr[pi] == (uint8_t)'/') {
                        pi++; /* consume '/' */
                        dstar_mode = FACET_DSTAR_SLASH;
                        dstar_p = pi;
                        dstar_s = si;
                        has_star = false;
                        at_seg_start = true;
                    } else {
                        if (pi == pat.len) {
                            /* Trailing bare '**' matches any remaining bytes. */
                            return true;
                        }
                        dstar_mode = FACET_DSTAR_ANY;
                        dstar_p = pi;
                        dstar_s = si;
                        has_star = false;
                        at_seg_start = false;
                    }
                    continue;
                }

                pi++;
                has_star = true;
                star_p = pi;
                star_s = si;
                at_seg_start = false;
                continue;
            }

            if (si < subj.len) {
                uint8_t sc = subj.ptr[si];

                if (pc == (uint8_t)'?') {
                    if (sc != (uint8_t)'/') {
                        pi++;
                        si++;
                        at_seg_start = false;
                        continue;
                    }
                } else if (pc == (uint8_t)'[') {
                    size_t class_end = 0;
                    bool matched = false;
                    if (!glob_match_char_class(pat, pi, sc, &class_end, &matched)) {
                        return false;
                    }
                    if (matched) {
                        pi = class_end;
                        si++;
                        at_seg_start = false;
                        continue;
                    }
                } else {
                    uint8_t lit = pc;
                    size_t step_p = 1;
                    if (pc == (uint8_t)'\\') {
                        if (pi + 1 >= pat.len) {
                            return false;
                        }
                        lit = pat.ptr[pi + 1];
                        step_p = 2;
                    }
                    if (glob_ascii_lower(lit) == glob_ascii_lower(sc)) {
                        pi += step_p;
                        si++;
                        at_seg_start = (lit == (uint8_t)'/');
                        if (lit == (uint8_t)'/') {
                            has_star = false;
                        }
                        continue;
                    }
                }
            }
        } else if (si == subj.len) {
            return true;
        }

        /* Backtrack single '*' within the current path segment. */
        if (has_star && star_s < subj.len && subj.ptr[star_s] != (uint8_t)'/') {
            star_s++;
            si = star_s;
            pi = star_p;
            at_seg_start = false;
            continue;
        }
        has_star = false;

        /* Backtrack doublestar (bare or segment-bounded). */
        if (dstar_mode == FACET_DSTAR_ANY) {
            if (dstar_s < subj.len) {
                dstar_s++;
                si = dstar_s;
                pi = dstar_p;
                at_seg_start = false;
                continue;
            }
        } else if (dstar_mode == FACET_DSTAR_SLASH) {
            const uint8_t *slash = NULL;
            if (dstar_s < subj.len) {
                slash = (const uint8_t *)memchr(subj.ptr + dstar_s, '/', subj.len - dstar_s);
            }
            if (slash != NULL) {
                dstar_s = (size_t)(slash - subj.ptr) + 1;
                si = dstar_s;
                pi = dstar_p;
                at_seg_start = true;
                continue;
            }
        }

        return false;
    }
}

/* -------------------------------------------------------------------------
 * Brace expansion driver (single reusable scratch buffer, bounded work)
 * ------------------------------------------------------------------------- */

typedef struct {
    facet_buf_t scratch;
    facet_slice_t subject;
    size_t expansions;
    size_t steps;
    bool budget_exceeded;
} glob_expand_ctx_t;

/*
 * Skips over a character class starting at `pat.ptr[pos] == '['`.
 * Returns false if unclosed.
 */
static bool glob_skip_char_class(facet_slice_t pat, size_t pos, size_t *end_out) {
    size_t i = pos + 1;
    if (i >= pat.len) {
        return false;
    }
    if (pat.ptr[i] == (uint8_t)'!' || pat.ptr[i] == (uint8_t)'^') {
        i++;
        if (i >= pat.len) {
            return false;
        }
    }
    bool first = true;
    while (i < pat.len) {
        if (!first && pat.ptr[i] == (uint8_t)']') {
            *end_out = i + 1;
            return true;
        }
        first = false;
        if (pat.ptr[i] == (uint8_t)'\\') {
            if (i + 1 >= pat.len) {
                return false;
            }
            i += 2;
        } else {
            i++;
        }
    }
    return false;
}

/*
 * Finds the first unescaped '{' outside character classes and its matching '}'.
 * Returns:
 *   1 if a brace group was found (`*open_out`, `*close_out` populated),
 *   0 if no brace group exists,
 *  -1 if a syntax error (unmatched '}' or unclosed '{'/'[') was encountered.
 */
static int glob_find_first_brace(facet_slice_t pat, size_t *open_out, size_t *close_out) {
    size_t i = 0;
    while (i < pat.len) {
        uint8_t c = pat.ptr[i];
        if (c == (uint8_t)'\\') {
            if (i + 1 >= pat.len) {
                return -1;
            }
            i += 2;
            continue;
        }
        if (c == (uint8_t)'[') {
            size_t class_end = 0;
            if (!glob_skip_char_class(pat, i, &class_end)) {
                return -1;
            }
            i = class_end;
            continue;
        }
        if (c == (uint8_t)'}') {
            return -1;
        }
        if (c == (uint8_t)'{') {
            size_t open_pos = i;
            size_t depth = 1;
            i++;
            while (i < pat.len && depth > 0) {
                uint8_t ic = pat.ptr[i];
                if (ic == (uint8_t)'\\') {
                    if (i + 1 >= pat.len) {
                        return -1;
                    }
                    i += 2;
                    continue;
                }
                if (ic == (uint8_t)'[') {
                    size_t class_end = 0;
                    if (!glob_skip_char_class(pat, i, &class_end)) {
                        return -1;
                    }
                    i = class_end;
                    continue;
                }
                if (ic == (uint8_t)'{') {
                    depth++;
                } else if (ic == (uint8_t)'}') {
                    depth--;
                    if (depth == 0) {
                        *open_out = open_pos;
                        *close_out = i;
                        return 1;
                    }
                }
                i++;
            }
            return -1;
        }
        i++;
    }
    return 0;
}

static bool glob_expand_and_match(glob_expand_ctx_t *ctx,
                                  size_t pat_offset,
                                  size_t pat_len,
                                  size_t expand_depth) {
    if (ctx->budget_exceeded || ctx->steps >= FACET_GLOB_MAX_STEPS) {
        ctx->budget_exceeded = true;
        return false;
    }

    facet_slice_t pat = {ctx->scratch.data + pat_offset, pat_len};
    size_t open_pos = 0;
    size_t close_pos = 0;
    int brace_rc = glob_find_first_brace(pat, &open_pos, &close_pos);
    if (brace_rc < 0) {
        return false;
    }

    if (brace_rc == 0) {
        ctx->expansions++;
        if (ctx->expansions > FACET_GLOB_MAX_EXPANSIONS) {
            ctx->budget_exceeded = true;
            return false;
        }
        return glob_match_nobrace(pat, ctx->subject, &ctx->steps);
    }

    if (expand_depth >= FACET_GLOB_MAX_BRACE_GROUPS) {
        ctx->budget_exceeded = true;
        return false;
    }

    /* Iterate top-level comma-separated alternatives inside [open_pos + 1, close_pos). */
    size_t alt_start = open_pos + 1;
    size_t cursor = alt_start;
    size_t nested_depth = 0;

    for (;;) {
        bool at_end = (cursor == close_pos);
        bool is_split = false;

        if (!at_end) {
            /* Re-read from scratch.data by offset because recursive calls may reallocate. */
            const uint8_t *p = ctx->scratch.data + pat_offset;
            uint8_t c = p[cursor];
            if (c == (uint8_t)'\\') {
                if (cursor + 1 >= close_pos) {
                    return false;
                }
                cursor += 2;
                continue;
            }
            if (c == (uint8_t)'[') {
                facet_slice_t cur_pat = {p, pat_len};
                size_t class_end = 0;
                if (!glob_skip_char_class(cur_pat, cursor, &class_end) ||
                    class_end > close_pos) {
                    return false;
                }
                cursor = class_end;
                continue;
            }
            if (c == (uint8_t)'{') {
                nested_depth++;
                cursor++;
                continue;
            }
            if (c == (uint8_t)'}') {
                if (nested_depth == 0) {
                    return false;
                }
                nested_depth--;
                cursor++;
                continue;
            }
            if (c == (uint8_t)',' && nested_depth == 0) {
                is_split = true;
            } else {
                cursor++;
                continue;
            }
        }

        /* Build prefix + alternative + suffix at the end of ctx->scratch. */
        size_t alt_len = cursor - alt_start;
        size_t suffix_offset = close_pos + 1;
        size_t suffix_len = pat_len - suffix_offset;
        size_t next_len = 0;
        if (!facet_add_size(open_pos, alt_len, &next_len) ||
            !facet_add_size(next_len, suffix_len, &next_len) ||
            next_len > FACET_GLOB_MAX_PATTERN_LEN) {
            ctx->budget_exceeded = true;
            return false;
        }

        size_t saved_len = ctx->scratch.len;
        if (!facet_buf_reserve(&ctx->scratch, next_len)) {
            ctx->budget_exceeded = true;
            return false;
        }

        /* Buffer capacity is now guaranteed; copy prefix, alt, and suffix. */
        const uint8_t *src = ctx->scratch.data + pat_offset;
        uint8_t *dst = ctx->scratch.data + saved_len;
        if (open_pos > 0) {
            memcpy(dst, src, open_pos);
            dst += open_pos;
        }
        if (alt_len > 0) {
            memcpy(dst, src + alt_start, alt_len);
            dst += alt_len;
        }
        if (suffix_len > 0) {
            memcpy(dst, src + suffix_offset, suffix_len);
        }
        ctx->scratch.len = saved_len + next_len;

        bool matched = glob_expand_and_match(ctx, saved_len, next_len, expand_depth + 1);
        ctx->scratch.len = saved_len;

        if (matched) {
            return true;
        }
        if (ctx->budget_exceeded) {
            return false;
        }

        if (at_end) {
            break;
        }

        /* Advance past ',' to next alternative. */
        cursor++;
        alt_start = cursor;
        (void)is_split;
    }

    return false;
}

bool facet_glob_match(facet_slice_t pattern, facet_slice_t subject) {
    if (subject.ptr == NULL && subject.len > 0) {
        return false;
    }

    if (facet_glob_validate(pattern, NULL) != FACET_OK) {
        return false;
    }

    /* Fast path: no braces at all -> zero heap allocations. */
    if (memchr(pattern.ptr, '{', pattern.len) == NULL) {
        size_t steps = 0;
        return glob_match_nobrace(pattern, subject, &steps);
    }

    glob_expand_ctx_t ctx;
    facet_buf_init(&ctx.scratch);
    ctx.subject = subject;
    ctx.expansions = 0;
    ctx.steps = 0;
    ctx.budget_exceeded = false;

    bool matched = false;
    if (facet_buf_append_slice(&ctx.scratch, pattern)) {
        matched = glob_expand_and_match(&ctx, 0, pattern.len, 0);
    }

    facet_buf_free(&ctx.scratch);
    return matched;
}
