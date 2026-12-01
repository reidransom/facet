#include "url.h"

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    facet_slice_t full = facet_slice_from_bytes(data, size);
    facet_err_t err;
    facet_buf_t out;
    facet_buf_init(&out);

    /* 1. Validate base_url under both allow_http modes. */
    (void)facet_validate_base_url(full, false, &err);
    (void)facet_validate_base_url(full, true, &err);

    /* 2. Encode arbitrary bytes via RFC 3986 path encoder. */
    (void)facet_encode_rfc3986_path(full, &out);

    /* 3. Normalize arbitrary bytes as a relative path. */
    (void)facet_normalize_rel_path(full, &out, &err);

    /* 4. Split input to exercise facet_build_dest_url and flatten collision tracker. */
    if (size >= 3) {
        uint8_t flags = data[0];
        facet_path_layout_t layout = (facet_path_layout_t)(flags % 3u);
        bool encode_paths = (flags & 0x08u) != 0;

        const uint8_t *rest = data + 1;
        size_t rest_len = size - 1;
        size_t split1 = rest_len / 3;
        size_t split2 = (rest_len * 2) / 3;

        facet_slice_t base_part = facet_slice_from_bytes(rest, split1);
        facet_slice_t prefix_part = facet_slice_from_bytes(rest + split1, split2 - split1);
        facet_slice_t rev_part = facet_slice_from_bytes(rest + split2, rest_len - split2);

        (void)facet_build_dest_url(base_part, layout, prefix_part, encode_paths,
                                rev_part, &out, &err);

        /* Also exercise with a known-valid base_url so layout branches execute deeply. */
        facet_slice_t valid_base = facet_slice_from_cstr("https://cdn.example.com/prod/");
        (void)facet_build_dest_url(valid_base, layout, prefix_part, encode_paths,
                                rev_part, &out, &err);

        facet_flatten_tracker_t tracker;
        facet_flatten_tracker_init(&tracker);
        (void)facet_flatten_collision_check(&tracker, (size_t)(flags & 0x03u), rev_part, &err);
        (void)facet_flatten_collision_check(&tracker, (size_t)(flags & 0x03u), prefix_part, &err);
        facet_flatten_tracker_free(&tracker);
    }

    facet_buf_free(&out);
    return 0;
}
