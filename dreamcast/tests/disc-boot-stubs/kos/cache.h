#ifndef KOS_CACHE_H
#define KOS_CACHE_H
#include <stddef.h>
#include <stdint.h>
static inline void dcache_wback_range(uintptr_t start, size_t count) {
    (void)start;
    (void)count;
}
#endif
