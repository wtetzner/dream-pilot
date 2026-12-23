#ifndef TEST_VMU_H
#define TEST_VMU_H
#include <dc/maple.h>
int vmu_block_read(maple_device_t *device, unsigned block, void *out);
int vmu_block_write(maple_device_t *device, unsigned block, const void *in);
#endif
