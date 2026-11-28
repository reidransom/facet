#ifndef PREMAP_H
#define PREMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PREMAP_VERSION_MAJOR 0
#define PREMAP_VERSION_MINOR 1
#define PREMAP_VERSION_PATCH 0
#ifndef PREMAP_VERSION_STRING
#define PREMAP_VERSION_STRING "0.1.0"
#endif

/* CLI process exit codes. */
#define PM_EXIT_OK    0
#define PM_EXIT_ERR   1
#define PM_EXIT_USAGE 2

/* Library and pipeline status codes. */
typedef enum pm_status {
    PM_OK = 0,
    PM_ERR_USAGE = 1,
    PM_ERR_IO = 2,
    PM_ERR_NOMEM = 3,
    PM_ERR_OVERFLOW = 4,
    PM_ERR_CONFIG = 5,
    PM_ERR_MANIFEST = 6,
    PM_ERR_URL = 7,
    PM_ERR_ROUTE = 8,
    PM_ERR_COLLISION = 9,
    PM_ERR_SAFETY = 10,
    PM_ERR_STRICT = 11,
    PM_ERR_INTERNAL = 12
} pm_status_t;

/* Forward declarations for core pipeline components. */
struct pm_config;
struct pm_manifest;
struct pm_scanner;

#ifdef __cplusplus
}
#endif

#endif /* PREMAP_H */
