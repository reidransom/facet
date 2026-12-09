#include "facet_atomic.h"
#if defined(__arm__) && __ARM_ARCH < 6
pthread_mutex_t facet_atomic_mutex = PTHREAD_MUTEX_INITIALIZER;
#endif
