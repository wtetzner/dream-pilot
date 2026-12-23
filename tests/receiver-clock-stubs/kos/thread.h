#ifndef TEST_CLOCK_THREAD_H
#define TEST_CLOCK_THREAD_H
#include <stdbool.h>
typedef struct { int unused; } kthread_t;
kthread_t *thd_create(bool detach, void *(*entry)(void *), void *arg);
void thd_sleep(int milliseconds);
#endif
