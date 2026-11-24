#include "config.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) {
        return 0;
    }

    pm_config_format_t fmt = (pm_config_format_t)(data[0] % 3u);
    const uint8_t *payload = data + 1;
    size_t payload_len = size - 1;

    pm_cli_overrides_t cli;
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
            cli.path_layout = (pm_path_layout_t)((flags >> 3) % 3u);
        }
    }

    pm_arena_t arena;
    pm_arena_init(&arena, 0);

    pm_config_t cfg;
    pm_err_t err;
    (void)pm_config_parse_bytes(pm_slice_from_bytes(payload, payload_len),
                                fmt,
                                "fuzz.cfg",
                                &cli,
                                &arena,
                                &cfg,
                                &err);

    pm_arena_destroy(&arena);
    return 0;
}
