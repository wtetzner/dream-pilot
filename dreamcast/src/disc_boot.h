#ifndef DISC_BOOT_H
#define DISC_BOOT_H

#include <stdbool.h>
#include <stddef.h>

/* Prepare a bootable Dreamcast disc already mounted in the drive.
   When force_vga is true, a VGA cable is attached, and the disc's IP.BIN omits
   the VGA flag, bypasses the retail BIOS IP.BIN check by patching the in-RAM
   copy of IP.BIN and booting through the direct loader. */
const char *disc_boot_prepare(bool force_vga, char *message, size_t message_size,
                              void (*progress)(const char *));
void disc_boot_cancel(void);
void disc_boot_execute(void) __attribute__((noreturn));

#endif
