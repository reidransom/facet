#ifndef FACET_ATOMIC_H
#define FACET_ATOMIC_H

#if defined(__arm__) && __ARM_ARCH < 6
/* ARMv5 lacks native atomic RMW instructions. Share one mutex across all
 * translation units, including the scanner and its callers. */
#include <pthread.h>
extern pthread_mutex_t facet_atomic_mutex;
#define FACET_ATOMIC(T) T
#define facet_atomic_init(p, v) ((void)(*(p) = (v)))
#define FACET_LOCKED_VALUE(p, update) __extension__ ({ \
    pthread_mutex_lock(&facet_atomic_mutex); \
    __typeof__(*(p)) facet_prior = *(p); \
    update; \
    pthread_mutex_unlock(&facet_atomic_mutex); \
    facet_prior; \
})
#define facet_atomic_load(p) FACET_LOCKED_VALUE(p, (void)0)
#define facet_atomic_load_explicit(p, order) facet_atomic_load(p)
#define facet_atomic_exchange_explicit(p, v, order) FACET_LOCKED_VALUE(p, *(p) = (v))
#define facet_atomic_fetch_add_explicit(p, v, order) FACET_LOCKED_VALUE(p, *(p) += (v))
#define facet_atomic_store_explicit(p, v, order) do { \
    pthread_mutex_lock(&facet_atomic_mutex); \
    *(p) = (v); \
    pthread_mutex_unlock(&facet_atomic_mutex); \
} while (0)
#else
#include <stdatomic.h>
#define FACET_ATOMIC(T) _Atomic(T)
#define facet_atomic_init atomic_init
#define facet_atomic_load atomic_load
#define facet_atomic_load_explicit atomic_load_explicit
#define facet_atomic_exchange_explicit atomic_exchange_explicit
#define facet_atomic_fetch_add_explicit atomic_fetch_add_explicit
#define facet_atomic_store_explicit atomic_store_explicit
#endif
#endif
