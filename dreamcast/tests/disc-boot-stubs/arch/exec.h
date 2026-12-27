#ifndef ARCH_EXEC_H
#define ARCH_EXEC_H
#include <stdint.h>
void arch_exec_at(const void *image, uint32_t length, uint32_t address) __attribute__((noreturn));
#endif
