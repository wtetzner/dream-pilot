#ifndef DISC_BOOT_H
#define DISC_BOOT_H

#include <stddef.h>

/* Prepare a bootable Dreamcast disc already mounted in the drive. */
const char *disc_boot_prepare(char *message, size_t message_size,
                              void (*progress)(const char *));
void disc_boot_cancel(void);
void disc_boot_execute(void) __attribute__((noreturn));

#endif
