#ifndef TEST_MAPLE_H
#define TEST_MAPLE_H
#include <stdint.h>
#define MAPLE_PORT_COUNT 4
#define MAPLE_FUNC_CONTROLLER (1u << 0)
#define MAPLE_FUNC_MEMCARD (1u << 1)
#define MAPLE_FUNC_LCD (1u << 2)
#define MAPLE_FUNC_CLOCK (1u << 3)
#define MAPLE_EOK 0
#define MAPLE_EAGAIN -1
#define MAPLE_EINVALID -2
typedef struct {
    unsigned port, unit;
    struct { uint32_t functions; } info;
} maple_device_t;
typedef void (*maple_callback_t)(maple_device_t *, void *);
maple_device_t *maple_enum_dev(unsigned port, unsigned unit);
void maple_attach_callback(uint32_t functions, maple_callback_t callback, void *data);
void maple_detach_callback(uint32_t functions, maple_callback_t callback, void *data);
#endif
