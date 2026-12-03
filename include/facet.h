#ifndef FACET_H
#define FACET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FACET_VERSION_MAJOR 0
#define FACET_VERSION_MINOR 2
#define FACET_VERSION_PATCH 0
#ifndef FACET_VERSION_STRING
#define FACET_VERSION_STRING "0.2.0"
#endif

/* CLI process exit codes. */
#define FACET_EXIT_OK    0
#define FACET_EXIT_ERR   1
#define FACET_EXIT_USAGE 2

/* Library and pipeline status codes. */
typedef enum facet_status {
    FACET_OK = 0,
    FACET_ERR_USAGE = 1,
    FACET_ERR_IO = 2,
    FACET_ERR_NOMEM = 3,
    FACET_ERR_OVERFLOW = 4,
    FACET_ERR_CONFIG = 5,
    FACET_ERR_MANIFEST = 6,
    FACET_ERR_URL = 7,
    FACET_ERR_ROUTE = 8,
    FACET_ERR_COLLISION = 9,
    FACET_ERR_SAFETY = 10,
    FACET_ERR_STRICT = 11,
    FACET_ERR_INTERNAL = 12
} facet_status_t;

/* Forward declarations for core pipeline components. */
struct facet_config;
struct facet_manifest;
struct facet_scanner;

#ifdef __cplusplus
}
#endif

#endif /* FACET_H */
