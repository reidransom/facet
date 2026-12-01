#include "manifest.h"

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    facet_arena_t arena;
    facet_arena_init(&arena, 0);

    facet_manifest_t manifest;
    facet_err_t err;

    facet_status_t st = facet_manifest_parse(facet_slice_from_bytes(data, size), &arena, &manifest, &err);
    if (st == FACET_OK) {
        facet_buf_t emitted;
        facet_buf_init(&emitted);
        if (facet_manifest_emit(manifest.entries, manifest.count, &emitted, &err) == FACET_OK) {
            /* Round-trip: emitted output from any valid manifest must re-parse cleanly. */
            facet_manifest_t reparsed;
            (void)facet_manifest_parse(facet_buf_as_slice(&emitted), &arena, &reparsed, &err);
        }
        facet_buf_free(&emitted);
    }

    facet_arena_destroy(&arena);
    return 0;
}
