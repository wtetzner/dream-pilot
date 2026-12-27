#ifndef DISC_BOOT_H
#define DISC_BOOT_H

#include <stdbool.h>
#include <stddef.h>

/* Prepare a bootable Dreamcast disc already mounted in the drive.
   - Automatic region-free: if the disc's IP.BIN area symbols do not match the
     console's hardware region, bypasses the retail BIOS region check via the
     direct loader and patches IP.BIN in RAM to JUE.
   - Force VGA: when force_vga is true, a VGA cable is attached, and IP.BIN
     omits the VGA flag, patches IP.BIN in RAM and uses the direct loader.
   - Fast boot: when fast_boot is true (non-WinCE discs), uses the direct
     loader (IP.BIN Bootstrap 1 + 2 at 0xac00b800), skipping both the BIOS
     swirl and the Sega license screen.
   Windows CE GD-ROMs gracefully fall back to retail BIOS boot (unless Force
   VGA is needed on a non-VGA WinCE disc, which is not supported). */
const char *disc_boot_prepare(bool force_vga, bool fast_boot,
                              char *message, size_t message_size,
                              void (*progress)(const char *));
void disc_boot_cancel(void);
void disc_boot_execute(void) __attribute__((noreturn));

#endif
