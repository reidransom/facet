#include "glob.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    facet_err_t err;

    /* 1. Exercise validation and key normalization on full input. */
    facet_slice_t full = facet_slice_from_bytes(data, size);
    (void)facet_glob_validate(full, &err);
    facet_slice_t norm = facet_glob_normalize_key(full);
    (void)facet_glob_match(facet_slice_from_cstr("**/*.{jp{,e}g,webp,png}"), norm);

    /* 2. Split input into arbitrary pattern + subject using first byte as split index. */
    if (size >= 1) {
        size_t rest_len = size - 1;
        size_t pat_len = rest_len > 0 ? ((size_t)data[0] % (rest_len + 1)) : 0;
        facet_slice_t pat = facet_slice_from_bytes(data + 1, pat_len);
        facet_slice_t subj = facet_slice_from_bytes(data + 1 + pat_len, rest_len - pat_len);

        facet_status_t st = facet_glob_validate(pat, &err);
        bool matched = facet_glob_match(pat, subj);

        /* Invariant: invalid patterns must never match. */
        if (st != FACET_OK && matched) {
            __builtin_trap();
        }

        /* Also test against normalized subject. */
        (void)facet_glob_match(pat, facet_glob_normalize_key(subj));
    }

    return 0;
}
