#include "disc_boot.h"
#include "gdemu.h"

#include <arch/exec.h>
#include <dc/cdrom.h>
#include <dc/flashrom.h>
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
#define BIOS_BOOT_STATUS_ADDR 0xac000048u
#define DIRECT_BOOT_LOAD_PHYS 0x0c00b800u
#define DIRECT_BOOT_STACK_MARGIN 4096u

#ifdef DISC_BOOT_HOST_TEST
extern bool disc_boot_test_bios_reentry_available(void);
extern void disc_boot_test_bios_boot(void) __attribute__((noreturn));
extern void disc_boot_test_direct_boot(const uint8_t ip_prefix[BOOTSTRAP_OFFSET],
                                       const uint8_t *image, uint32_t image_size) __attribute__((noreturn));

static bool bios_reentry_available(void) {
    return disc_boot_test_bios_reentry_available();
}

static void bios_boot_disc(void) __attribute__((noreturn));
static void bios_boot_disc(void) {
    disc_boot_test_bios_boot();
}
#else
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
#endif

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

/* Read the console's factory region byte from flash partition 0 (offset 2:
   '0' = Japan, '1' = US, '2' = Europe), falling back to flashrom_get_region().
   Checking byte 2 directly handles Asian/variant consoles whose language or
   broadcast bytes differ from the three standard 5-byte strings. */
static char console_region_symbol(void) {
    int start = 0, size = 0;
    if(flashrom_info(FLASHROM_PT_SYSTEM, &start, &size) == 0 && size >= 5) {
        uint8_t header[5] = {0};
        int read = flashrom_read(start, header, sizeof(header));
        if(read == 0 || read == (int)sizeof(header)) {
            if(header[2] == '0')
                return 'J';
            if(header[2] == '1')
                return 'U';
            if(header[2] == '2')
                return 'E';
        }
    }
    switch(flashrom_get_region()) {
        case FLASHROM_REGION_JAPAN: return 'J';
        case FLASHROM_REGION_US: return 'U';
        case FLASHROM_REGION_EUROPE: return 'E';
        default: return 0;
    }
}

static bool ip_matches_region(const uint8_t ip[IP_SIZE], char region) {
    if(!region)
        return true;
    return memchr(ip + 0x30, (unsigned char)region, 8) != NULL;
}

/* Populate both the Area Symbols field (0x30..0x37) and the three 32-byte
   Area Protection slots (0x3700..0x375F) for J/U/E so any resident code or
   IP.BIN bootstrap inspecting either location sees all regions enabled. */
static void ip_enable_all_regions(uint8_t ip[IP_SIZE]) {
    static const uint8_t bra_skip[4] = {0x0e, 0xa0, 0x09, 0x00};
    static const char *const area_strings[3] = {
        "For JAPAN,TAIWAN,PHILIPINES.",
        "For USA and CANADA.         ",
        "For EUROPE.                 ",
    };
    memcpy(ip + 0x30, "JUE     ", 8);
    for(size_t i = 0; i < 3; ++i) {
        uint8_t *slot = ip + 0x3700 + i * 32;
        memcpy(slot, bra_skip, 4);
        memcpy(slot + 4, area_strings[i], 28);
    }
}

static bool direct_boot_memory_safe(const void *image, uint32_t image_size) {
#ifdef DISC_BOOT_HOST_TEST
    (void)image;
    (void)image_size;
    return true;
#else
    volatile uint8_t stack_probe = 0;
    uintptr_t src_phys = (uintptr_t)image & 0x1fffffffu;
    uintptr_t sp_phys = (uintptr_t)&stack_probe & 0x1fffffffu;
    uintptr_t dst_end = DIRECT_BOOT_LOAD_PHYS + image_size;
    /* KOS's arch_exec_at copies forward to 0xac00b800 from a stack trampoline.
       Require src >= dst (safe forward overlap) and keep the trampoline above
       the destination range with headroom. */
    if(src_phys < DIRECT_BOOT_LOAD_PHYS)
        return false;
    if(sp_phys <= dst_end + DIRECT_BOOT_STACK_MARGIN)
        return false;
    return true;
#endif
}

const char *disc_boot_prepare(bool force_vga, bool fast_boot,
                              char *message, size_t message_size,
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

    bool is_wince = type == CD_GDROM &&
                    (ip_bin[0x3e] == '1' || !strcmp(filename, "0WINCEOS.BIN"));
    bool need_vga_patch = force_vga && vid_check_cable() == CT_VGA && !ip_has_vga(ip_bin);
    char console_region = console_region_symbol();
    bool need_region_patch = !ip_matches_region(ip_bin, console_region);
    bool has_bios_reentry = bios_reentry_available();

    /* Windows CE GD-ROMs require the retail BIOS boot path (MMU/OS loader
       handoff). Force VGA on a non-VGA WinCE disc cannot be patched here, but
       Fast Boot and region-free gracefully fall back to BIOS boot. */
    if(is_wince) {
        if(need_vga_patch)
            return "Force VGA is not supported for Windows CE GD-ROM discs yet.";
        if(!has_bios_reentry)
            return "Windows CE GD-ROM boot is not supported without a retail BIOS.";
        if(progress)
            progress("Launching Windows CE disc via BIOS...");
        boot_via_bios = true;
        return NULL;
    }

    /* Let the BIOS initialize the selected disc and load its own executable
       when no in-RAM IP.BIN patch or Fast Boot is requested and retail BIOS
       re-entry is available. */
    if(!need_vga_patch && !need_region_patch && !fast_boot && has_bios_reentry) {
        boot_via_bios = true;
        return NULL;
    }

    if(need_region_patch) {
        if(progress)
            progress("Patching IP.BIN for region-free boot...");
        ip_enable_all_regions(ip_bin);
    }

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
    if(!direct_boot_memory_safe(boot_image, boot_image_size)) {
        disc_boot_cancel();
        return "Not enough safe memory headroom for direct boot.";
    }
    memcpy(boot_image, ip_bin + BOOTSTRAP_OFFSET, bootstrap_size);

    uint8_t *executable = boot_image + bootstrap_size;
    const char *error = NULL;
    if(progress)
        progress(fast_boot && !need_vga_patch && !need_region_patch ?
                 "Fast-loading Dreamcast boot file..." :
                 "Loading Dreamcast boot file...");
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

#ifdef DISC_BOOT_HOST_TEST
    disc_boot_test_direct_boot(ip_bin, boot_image, boot_image_size);
#else
    /* IP.BIN Bootstrap 1 inspects 0x8c000048 and jumps back to the BIOS menu
       if it sees an error/open-lid status (6, 7, or 9). Normalize it cleanly
       before handing control over. */
    volatile uint32_t *boot_status = (volatile uint32_t *)BIOS_BOOT_STATUS_ADDR;
    uint32_t status = *boot_status;
    if(status == 6u || status == 7u || status == 9u)
        *boot_status = 0u;

    /* arch_exec_at copies and enters the image at 0xac00b800 (IP.BIN Bootstrap
       1 -> Bootstrap 2 -> 1ST_READ.BIN), skipping the BIOS swirl and Sega
       license screen while running the disc's own hardware initialization.
       Install the preceding IP.BIN header bytes (0x8c008000..0x8c00b7ff) first. */
    memcpy((void *)0x8c008000, ip_bin, BOOTSTRAP_OFFSET);
    dcache_wback_range(0x8c008000, BOOTSTRAP_OFFSET);
    arch_exec_at(boot_image, boot_image_size, 0xac00b800);
#endif
}
