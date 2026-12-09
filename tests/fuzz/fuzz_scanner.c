#include "scanner.h"

#include "facet_atomic.h"
#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/*
 * Fuzzes Aho-Corasick compilation (including dense/sparse promotion, failure
 * links, dictionary-suffix chains, duplicate deduplication) and binary-safe
 * leftmost-longest scanning over arbitrary input bytes.
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) {
        return 0;
    }

    facet_arena_t arena;
    facet_arena_init(&arena, 0);
    facet_err_t err;
    facet_buf_t out;
    facet_buf_init(&out);
    facet_scan_scratch_t scratch;
    facet_scan_scratch_init(&scratch);

    /* Extract up to 24 dynamic rules from the leading bytes of the fuzz input. */
    size_t pos = 0;
    size_t max_rules = (size_t)(data[pos++] % 25u);
    facet_scan_rule_t rules[24];
    size_t rule_count = 0;

    while (rule_count < max_rules && pos + 2u <= size) {
        size_t tok_len = (size_t)(data[pos++] % 16u);
        size_t repl_len = (size_t)(data[pos++] % 20u);
        if (pos + tok_len + repl_len > size) {
            break;
        }
        if (tok_len > 0) {
            rules[rule_count].token = facet_slice_from_bytes(data + pos, tok_len);
            rules[rule_count].replacement = facet_slice_from_bytes(data + pos + tok_len, repl_len);
            rules[rule_count].manifest_entry_idx = rule_count;
            rule_count++;
        }
        pos += tok_len + repl_len;
    }

    facet_scanner_t *sc = NULL;
    if (facet_scanner_compile(rules, rule_count, &arena, &sc, &err) == FACET_OK && sc != NULL) {
        FACET_ATOMIC(uint_least8_t) used[24];
        for (size_t i = 0; i < 24u; i++) {
            facet_atomic_init(&used[i], 0);
        }

        /* Scan remaining bytes as binary payload. */
        facet_slice_t payload = facet_slice_from_bytes(data + pos, size - pos);
        bool changed = false;
        (void)facet_scanner_rewrite(sc, payload, &out, &scratch, used, rule_count, &changed, &err);

        /* Also scan the full raw input buffer reusing the same scratch buffer. */
        facet_slice_t full = facet_slice_from_bytes(data, size);
        (void)facet_scanner_rewrite(sc, full, &out, &scratch, used, rule_count, &changed, &err);
    }

    facet_scan_scratch_free(&scratch);
    facet_buf_free(&out);
    facet_arena_destroy(&arena);
    return 0;
}
