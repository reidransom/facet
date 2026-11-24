#include "scanner.h"

#include <stdatomic.h>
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

    pm_arena_t arena;
    pm_arena_init(&arena, 0);
    pm_err_t err;
    pm_buf_t out;
    pm_buf_init(&out);
    pm_scan_scratch_t scratch;
    pm_scan_scratch_init(&scratch);

    /* Extract up to 24 dynamic rules from the leading bytes of the fuzz input. */
    size_t pos = 0;
    size_t max_rules = (size_t)(data[pos++] % 25u);
    pm_scan_rule_t rules[24];
    size_t rule_count = 0;

    while (rule_count < max_rules && pos + 2u <= size) {
        size_t tok_len = (size_t)(data[pos++] % 16u);
        size_t repl_len = (size_t)(data[pos++] % 20u);
        if (pos + tok_len + repl_len > size) {
            break;
        }
        if (tok_len > 0) {
            rules[rule_count].token = pm_slice_from_bytes(data + pos, tok_len);
            rules[rule_count].replacement = pm_slice_from_bytes(data + pos + tok_len, repl_len);
            rules[rule_count].manifest_entry_idx = rule_count;
            rule_count++;
        }
        pos += tok_len + repl_len;
    }

    pm_scanner_t *sc = NULL;
    if (pm_scanner_compile(rules, rule_count, &arena, &sc, &err) == PM_OK && sc != NULL) {
        _Atomic uint_least8_t used[24];
        for (size_t i = 0; i < 24u; i++) {
            atomic_init(&used[i], 0);
        }

        /* Scan remaining bytes as binary payload. */
        pm_slice_t payload = pm_slice_from_bytes(data + pos, size - pos);
        bool changed = false;
        (void)pm_scanner_rewrite(sc, payload, &out, &scratch, used, rule_count, &changed, &err);

        /* Also scan the full raw input buffer reusing the same scratch buffer. */
        pm_slice_t full = pm_slice_from_bytes(data, size);
        (void)pm_scanner_rewrite(sc, full, &out, &scratch, used, rule_count, &changed, &err);
    }

    pm_scan_scratch_free(&scratch);
    pm_buf_free(&out);
    pm_arena_destroy(&arena);
    return 0;
}
