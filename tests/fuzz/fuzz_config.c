#include "config.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) {
        return 0;
    }

    facet_config_format_t fmt = (facet_config_format_t)(data[0] % 3u);
    const uint8_t *payload = data + 1;
    size_t payload_len = size - 1;

    facet_cli_overrides_t cli;
    memset(&cli, 0, sizeof(cli));
    if (payload_len > 0) {
        uint8_t flags = payload[0];
        payload++;
        payload_len--;

        cli.allow_http = (flags & 0x01u) != 0;
        if ((flags & 0x02u) != 0) {
            cli.target_name = "prod";
        }
        if ((flags & 0x04u) != 0) {
            cli.has_path_layout = true;
            cli.path_layout = (facet_path_layout_t)((flags >> 3) % 3u);
        }
    }

    facet_arena_t arena;
    facet_arena_init(&arena, 0);

    facet_config_t cfg;
    facet_err_t err;
    (void)facet_config_parse_bytes(facet_slice_from_bytes(payload, payload_len),
                                fmt,
                                "fuzz.cfg",
                                &cli,
                                &arena,
                                &cfg,
                                &err);

    facet_arena_destroy(&arena);
    return 0;
}
