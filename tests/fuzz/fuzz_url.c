#include "url.h"

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    pm_slice_t full = pm_slice_from_bytes(data, size);
    pm_err_t err;
    pm_buf_t out;
    pm_buf_init(&out);

    /* 1. Validate base_url under both allow_http modes. */
    (void)pm_validate_base_url(full, false, &err);
    (void)pm_validate_base_url(full, true, &err);

    /* 2. Encode arbitrary bytes via RFC 3986 path encoder. */
    (void)pm_encode_rfc3986_path(full, &out);

    /* 3. Normalize arbitrary bytes as a relative path. */
    (void)pm_normalize_rel_path(full, &out, &err);

    /* 4. Split input to exercise pm_build_dest_url and flatten collision tracker. */
    if (size >= 3) {
        uint8_t flags = data[0];
        pm_path_layout_t layout = (pm_path_layout_t)(flags % 3u);
        bool encode_paths = (flags & 0x08u) != 0;

        const uint8_t *rest = data + 1;
        size_t rest_len = size - 1;
        size_t split1 = rest_len / 3;
        size_t split2 = (rest_len * 2) / 3;

        pm_slice_t base_part = pm_slice_from_bytes(rest, split1);
        pm_slice_t prefix_part = pm_slice_from_bytes(rest + split1, split2 - split1);
        pm_slice_t rev_part = pm_slice_from_bytes(rest + split2, rest_len - split2);

        (void)pm_build_dest_url(base_part, layout, prefix_part, encode_paths,
                                rev_part, &out, &err);

        /* Also exercise with a known-valid base_url so layout branches execute deeply. */
        pm_slice_t valid_base = pm_slice_from_cstr("https://cdn.example.com/prod/");
        (void)pm_build_dest_url(valid_base, layout, prefix_part, encode_paths,
                                rev_part, &out, &err);

        pm_flatten_tracker_t tracker;
        pm_flatten_tracker_init(&tracker);
        (void)pm_flatten_collision_check(&tracker, (size_t)(flags & 0x03u), rev_part, &err);
        (void)pm_flatten_collision_check(&tracker, (size_t)(flags & 0x03u), prefix_part, &err);
        pm_flatten_tracker_free(&tracker);
    }

    pm_buf_free(&out);
    return 0;
}
