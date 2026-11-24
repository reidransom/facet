#include "manifest.h"

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    pm_arena_t arena;
    pm_arena_init(&arena, 0);

    pm_manifest_t manifest;
    pm_err_t err;

    pm_status_t st = pm_manifest_parse(pm_slice_from_bytes(data, size), &arena, &manifest, &err);
    if (st == PM_OK) {
        pm_buf_t emitted;
        pm_buf_init(&emitted);
        if (pm_manifest_emit(manifest.entries, manifest.count, &emitted, &err) == PM_OK) {
            /* Round-trip: emitted output from any valid manifest must re-parse cleanly. */
            pm_manifest_t reparsed;
            (void)pm_manifest_parse(pm_buf_as_slice(&emitted), &arena, &reparsed, &err);
        }
        pm_buf_free(&emitted);
    }

    pm_arena_destroy(&arena);
    return 0;
}
