#ifndef MOCK_KOS_THREAD_H
#define MOCK_KOS_THREAD_H
int thd_poll(int (*callback)(void *), void *data, unsigned long timeout_ms);
#endif
