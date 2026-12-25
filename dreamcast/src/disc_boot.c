#include "disc_boot.h"
#include "gdemu.h"

#include <arch/exec.h>
#include <dc/cdrom.h>
#include <dc/fs_dcload.h>
#include <dc/video.h>
#include <kos/cache.h>
#include <kos/irq.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* On a retail BIOS, re-enter the BIOS initialization routine with boot mode
   -3, which boots the mounted disc. A normal system reset can make GDEMU
   select slot 01 again when reset_goto is enabled.

   The fallback for BIOSes without this entry loads IP.BIN at 8c008000 and
   its boot file at 8c010000, then runs the disc's first bootstrap. */
enum {
    SECTOR_SIZE = 2048,
    IP_SIZE = 16 * SECTOR_SIZE,
    BOOTSTRAP_OFFSET = 0x3800,
    BOOT_FILENAME_OFFSET = 0x60,
    BOOT_FILENAME_SIZE = 16,
    READ_BATCH_SECTORS = 32,
    SCRAMBLE_MAX_CHUNK = 2 * 1024 * 1024,
    SCRAMBLE_SLICE_SIZE = 32,
    MAX_EXECUTABLE_SIZE = 12 * 1024 * 1024,
};

static uint8_t ip_bin[IP_SIZE] __attribute__((aligned(32)));
static uint8_t *boot_image;
static uint32_t boot_image_size;
static bool boot_via_bios;

/* The retail BIOS's RAM re-entry routine restores the BIOS code from ROM,
   initializes the CPU and hardware, and dispatches the requested boot mode.
   It is distinct from the hardware reset path (the write to a05f6890).
   The entry and its prologue are shared by stock BIOS 1.011 and 1.01d.

   Check the resident code before using this undocumented entry so another
   BIOS or an emulator's HLE BIOS can continue to use the manual loader. */
#define BIOS_REENTRY_ADDRESS 0xac0002c8u
#define BIOS_BOOT_DISC (-3)

static bool bios_reentry_available(void) {
    const volatile uint16_t *entry = (const volatile uint16_t *)BIOS_REENTRY_ADDRESS;
    const uint16_t load_address = entry[0];
    if((load_address & 0xff00) != 0xd100 ||
       entry[1] != 0x3100 || entry[2] != 0x8902 ||
       entry[3] != 0x6013 || entry[4] != 0x402b ||
       entry[5] != 0x0009 || entry[6] != 0x6e43)
        return false;

    /* The first instruction loads the routine's uncached address via a
       PC-relative literal, and the prologue compares/jumps to that alias. */
    uintptr_t literal = ((BIOS_REENTRY_ADDRESS + 4) & ~3u) +
                        (load_address & 0xffu) * 4;
    return *(const volatile uint32_t *)literal == BIOS_REENTRY_ADDRESS;
}

/* KOS's own arch_exec_at uses this shutdown routine before transferring
   control. The BIOS re-entry routine installs its own stack and CPU state. */
extern void arch_shutdown(void);

static void bios_boot_disc(void) __attribute__((noreturn));
static void bios_boot_disc(void) {
    irq_disable();
    arch_shutdown();
    irq_disable();

    typedef void (*bios_entry_t)(int) __attribute__((noreturn));
    bios_entry_t entry = (bios_entry_t)BIOS_REENTRY_ADDRESS;
    entry(BIOS_BOOT_DISC);
}

void disc_boot_cancel(void) {
    free(boot_image);
    boot_image = NULL;
    boot_image_size = 0;
    boot_via_bios = false;
}

static bool read_file_sectors(uint8_t *destination, uint32_t fad, size_t count) {
    while(count) {
        size_t batch = count < READ_BATCH_SECTORS ? count : READ_BATCH_SECTORS;
        if(gdemu_read_sectors(destination, fad, batch) != ERR_OK)
            return false;
        fad += (uint32_t)batch;
        count -= batch;
        destination += batch * SECTOR_SIZE;
    }
    return true;
}

/* MIL-CD executables use a permutation of 32-byte slices, in descending
   power-of-two chunks up to 2 MiB. The sequence is seeded by the full file
   size, and its state continues across chunk boundaries. See Marcus
   Comstedt's scramble utility in KallistiOS (utils/scramble). */
static void descramble_chunk(uint8_t *output, const uint8_t *input, size_t bytes,
                             uint16_t *indices, uint32_t *seed) {
    size_t slices = bytes / SCRAMBLE_SLICE_SIZE;
    for(size_t i = 0; i < slices; ++i)
        indices[i] = (uint16_t)i;
    for(size_t i = slices; i > 0; --i) {
        size_t last = i - 1;
        *seed = (*seed * 2109 + 9273) & 0x7fff;
        uint32_t random = (*seed + 0xc000) & 0xffff;
        size_t chosen = (random * last) >> 16;
        uint16_t index = indices[chosen];
        indices[chosen] = indices[last];
        indices[last] = index;
        memcpy(output + (size_t)index * SCRAMBLE_SLICE_SIZE, input,
               SCRAMBLE_SLICE_SIZE);
        input += SCRAMBLE_SLICE_SIZE;
    }
}

static const char *read_scrambled_file(uint8_t *output, uint32_t fad, size_t size) {
    size_t scratch_size = ((size + SECTOR_SIZE - 1) / SECTOR_SIZE) * SECTOR_SIZE;
    if(scratch_size > SCRAMBLE_MAX_CHUNK)
        scratch_size = SCRAMBLE_MAX_CHUNK;
    uint8_t *scratch = malloc(scratch_size);
    uint16_t *indices = malloc(scratch_size / SCRAMBLE_SLICE_SIZE * sizeof(*indices));
    if(!scratch || !indices) {
        free(scratch);
        free(indices);
        return "Not enough memory to descramble the boot file.";
    }

    uint32_t seed = (uint32_t)size & 0xffff;
    const char *error = NULL;
    while(size) {
        size_t batch = size < SCRAMBLE_MAX_CHUNK ? size : SCRAMBLE_MAX_CHUNK;
        size_t sectors = (batch + SECTOR_SIZE - 1) / SECTOR_SIZE;
        if(!read_file_sectors(scratch, fad, sectors)) {
            error = "Could not read the MIL-CD boot file.";
            break;
        }
        size_t remaining = batch;
        const uint8_t *input = scratch;
        for(size_t chunk = SCRAMBLE_MAX_CHUNK; chunk >= SCRAMBLE_SLICE_SIZE; chunk >>= 1) {
            if(remaining >= chunk) {
                descramble_chunk(output, input, chunk, indices, &seed);
                remaining -= chunk;
                input += chunk;
                output += chunk;
            }
        }
        memcpy(output, input, remaining);
        output += remaining;
        size -= batch;
        fad += (uint32_t)sectors;
    }
    free(indices);
    free(scratch);
    return error;
}

static int ip_hex_nibble(uint8_t c) {
    if(c >= '0' && c <= '9')
        return c - '0';
    if(c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if(c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool ip_has_vga(const uint8_t ip[IP_SIZE]) {
    /* Bit 4 of the 28-bit Peripherals mask (0x38..0x3E) is the LSB of nibble 0x3D. */
    int nibble = ip_hex_nibble(ip[0x3d]);
    return nibble >= 0 && (nibble & 1) != 0;
}

static void ip_enable_vga(uint8_t ip[IP_SIZE]) {
    static const char hex[] = "0123456789ABCDEF";
    int nibble = ip_hex_nibble(ip[0x3d]);
    ip[0x3d] = (uint8_t)hex[(nibble >= 0 ? nibble : 0) | 1];
}

const char *disc_boot_prepare(bool force_vga, char *message, size_t message_size,
                              void (*progress)(const char *)) {
    disc_boot_cancel();
    /* Installing the IP.BIN header would overwrite a resident dcload. */
    if(dcload_type != DCLOAD_TYPE_NONE)
        return "Boot DreamPilot from a disc image before launching games.";
    if(progress)
        progress("Reading disc type...");
    int type;
    if(cdrom_get_status(NULL, &type) != ERR_OK)
        return "Could not read the disc type.";
    if(type != CD_GDROM && type != CD_CDROM && type != CD_CDROM_XA)
        return "The selected disc is not a bootable Dreamcast disc.";

    if(progress)
        progress("Reading disc table of contents...");
    uint32_t session_fad;
    int result = gdemu_disc_session(&session_fad);
    if(result != ERR_OK) {
        snprintf(message, message_size, "Could not read disc table of contents (error=%d).", result);
        return message;
    }
    if(progress)
        progress("Reading Dreamcast boot sector...");
    result = gdemu_read_sectors(ip_bin, session_fad, IP_SIZE / SECTOR_SIZE);
    if(result != ERR_OK) {
        snprintf(message, message_size, "Could not read boot sector at FAD %lu (error=%d).",
                 (unsigned long)session_fad, result);
        return message;
    }
    if(memcmp(ip_bin, "SEGA SEGAKATANA ", 16) != 0)
        return "The disc does not contain a Dreamcast boot sector.";

    char filename[BOOT_FILENAME_SIZE + 1];
    memcpy(filename, ip_bin + BOOT_FILENAME_OFFSET, BOOT_FILENAME_SIZE);
    filename[BOOT_FILENAME_SIZE] = '\0';
    size_t length = strlen(filename);
    while(length && filename[length - 1] == ' ')
        filename[--length] = '\0';
    if(!length)
        return "The disc has no boot filename.";

    /* If Force VGA is requested on a VGA cable for a disc whose IP.BIN omits
       the VGA flag, bypass the retail BIOS (which reads IP.BIN from disc and
       rejects VGA) and boot through our direct loader with an in-RAM patch. */
    bool need_vga_patch = force_vga && vid_check_cable() == CT_VGA && !ip_has_vga(ip_bin);

    /* Let the BIOS initialize the selected disc and load its own executable
       when the retail boot entry is available and no IP.BIN patch is needed.
       The full boot also handles Windows CE and other formats which need
       additional BIOS work. */
    if(!need_vga_patch && bios_reentry_available()) {
        boot_via_bios = true;
        return NULL;
    }

    /* Windows CE GD-ROMs require another BIOS boot step: their first file
       sector must be loaded at a different address. Refuse that format
       until its handoff is implemented and verified. */
    if(type == CD_GDROM && (ip_bin[0x3e] == '1' || !strcmp(filename, "0WINCEOS.BIN")))
        return need_vga_patch ?
            "Force VGA is not supported for Windows CE GD-ROM discs yet." :
            "Windows CE GD-ROM boot is not supported yet.";

    if(need_vga_patch) {
        if(progress)
            progress("Patching IP.BIN for VGA output...");
        ip_enable_vga(ip_bin);
    }

    if(progress)
        progress("Locating Dreamcast boot file...");
    uint32_t file_fad, file_size;
    if(!gdemu_disc_file(filename, &file_fad, &file_size))
        return "Could not locate the disc's boot file.";
    if(!file_size || file_size > MAX_EXECUTABLE_SIZE)
        return "The disc's boot file has an unsupported size.";

    size_t sectors = (file_size + SECTOR_SIZE - 1) / SECTOR_SIZE;
    size_t bootstrap_size = IP_SIZE - BOOTSTRAP_OFFSET;
    boot_image_size = (uint32_t)(bootstrap_size + sectors * SECTOR_SIZE);
    boot_image = malloc(boot_image_size);
    if(!boot_image) {
        disc_boot_cancel();
        return "Not enough memory for the disc's boot file.";
    }
    memcpy(boot_image, ip_bin + BOOTSTRAP_OFFSET, bootstrap_size);

    uint8_t *executable = boot_image + bootstrap_size;
    const char *error = NULL;
    if(progress)
        progress("Loading Dreamcast boot file...");
    if(type == CD_GDROM) {
        if(!read_file_sectors(executable, file_fad, sectors))
            error = "Could not read the GD-ROM boot file.";
    } else {
        error = read_scrambled_file(executable, file_fad, file_size);
    }
    memset(executable + file_size, 0, sectors * SECTOR_SIZE - file_size);
    if(error)
        disc_boot_cancel();
    return error;
}

void disc_boot_execute(void) {
    if(boot_via_bios)
        bios_boot_disc();

    /* arch_exec_at copies and enters the image. Its entry address is also
       the destination address, so install the preceding IP.BIN bytes here
       in low RAM, below the running KOS program. */
    memcpy((void *)0x8c008000, ip_bin, BOOTSTRAP_OFFSET);
    dcache_wback_range(0x8c008000, BOOTSTRAP_OFFSET);
    arch_exec_at(boot_image, boot_image_size, 0xac00b800);
}
