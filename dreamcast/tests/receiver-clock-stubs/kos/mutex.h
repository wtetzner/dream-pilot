#ifndef TEST_CLOCK_MUTEX_H
#define TEST_CLOCK_MUTEX_H
#include <assert.h>
#include <stdbool.h>
typedef struct { bool held; } mutex_t;
#define MUTEX_INITIALIZER {false}
static inline void mutex_lock(mutex_t *mutex) {
    assert(!mutex->held);
    mutex->held = true;
}
static inline void mutex_unlock(mutex_t *mutex) {
    assert(mutex->held);
    mutex->held = false;
}
#endif
