#ifndef FACET_GLOB_H
#define FACET_GLOB_H

#include "arena.h"
#include "facet.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FACET_GLOB_MAX_PATTERN_LEN  ((size_t)4096)
#define FACET_GLOB_MAX_BRACE_DEPTH  ((size_t)8)
#define FACET_GLOB_MAX_BRACE_GROUPS ((size_t)32)
#define FACET_GLOB_MAX_EXPANSIONS   ((size_t)1024)
#define FACET_GLOB_MAX_STEPS        ((size_t)500000)

/*
 * Validates a doublestar glob pattern before matching or config acceptance.
 *
 * Rejects:
 *   - Empty patterns or patterns exceeding FACET_GLOB_MAX_PATTERN_LEN.
 *   - Embedded NUL or ASCII control bytes (< 0x20 or 0x7F).
 *   - Trailing unescaped backslash ('\').
 *   - Malformed character classes (unclosed '[', inverted range such as 'z-a').
 *   - Unclosed '{', unmatched '}', excessive brace nesting depth (> 8), or
 *     excessive brace expansion complexity (> 1024 combinations / > 32 groups).
 *
 * Secret redaction: error messages written to `err` NEVER echo raw bytes from
 * `pattern`. Returns FACET_OK on success or FACET_ERR_ROUTE on validation failure.
 */
facet_status_t facet_glob_validate(facet_slice_t pattern, facet_err_t *err);

/*
 * Matches `subject` against doublestar glob `pattern` using ASCII
 * case-insensitive comparison ('A'-'Z' folded to 'a'-'z', including inside
 * character classes).
 *
 * Supported syntax:
 *   - '*'         : zero or more non-'/' characters
 *   - '**'        : zero or more path segments (including '/', handling
 *                   leading/interior/trailing doublestar segments and bare '**')
 *   - '?'         : any single non-'/' character
 *   - '[...]'     : character classes ([abc], [a-z], [!a-z], [^a-z]), never
 *                   matching '/', supporting leading ']' and escaped '\]'
 *   - '{a,b,c}'   : brace alternation, including nested braces and empty
 *                   alternatives (e.g. doublestar + '.{jp{,e}g,png}')
 *   - '\x'        : backslash escape for literal metacharacters
 *
 * Guaranteed bounded worst-case runtime (no ReDoS). Invalid patterns return
 * false safely.
 */
bool facet_glob_match(facet_slice_t pattern, facet_slice_t subject);

/*
 * Normalizes a manifest source key for route glob matching:
 *   - Strips a single leading '/' from local keys
 *     (e.g. "/assets/images/hero.webp" -> "assets/images/hero.webp").
 *   - Preserves external keys (e.g. "https://fonts.googleapis.com/...") and
 *     already-normalized keys verbatim.
 */
facet_slice_t facet_glob_normalize_key(facet_slice_t source_key);

#endif /* FACET_GLOB_H */
