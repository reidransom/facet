#include "glob.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    pm_err_t err;

    /* 1. Exercise validation and key normalization on full input. */
    pm_slice_t full = pm_slice_from_bytes(data, size);
    (void)pm_glob_validate(full, &err);
    pm_slice_t norm = pm_glob_normalize_key(full);
    (void)pm_glob_match(pm_slice_from_cstr("**/*.{jp{,e}g,webp,png}"), norm);

    /* 2. Split input into arbitrary pattern + subject using first byte as split index. */
    if (size >= 1) {
        size_t rest_len = size - 1;
        size_t pat_len = rest_len > 0 ? ((size_t)data[0] % (rest_len + 1)) : 0;
        pm_slice_t pat = pm_slice_from_bytes(data + 1, pat_len);
        pm_slice_t subj = pm_slice_from_bytes(data + 1 + pat_len, rest_len - pat_len);

        pm_status_t st = pm_glob_validate(pat, &err);
        bool matched = pm_glob_match(pat, subj);

        /* Invariant: invalid patterns must never match. */
        if (st != PM_OK && matched) {
            __builtin_trap();
        }

        /* Also test against normalized subject. */
        (void)pm_glob_match(pat, pm_glob_normalize_key(subj));
    }

    return 0;
}
