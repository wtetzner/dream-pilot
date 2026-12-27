#include "disc_boot.h"
#include "gdemu.h"

#include <arch/exec.h>
#include <dc/cdrom.h>
#include <dc/flashrom.h>
#include <dc/fs_dcload.h>
#include <dc/video.h>

#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TEST_SECTOR_SIZE = 2048,
    TEST_IP_SIZE = 16 * TEST_SECTOR_SIZE,
    TEST_BOOTSTRAP_OFFSET = 0x3800,
    TEST_SESSION_FAD = 45150,
    TEST_FILE_FAD = 45200,
};

int dcload_type = DCLOAD_TYPE_NONE;

static int stub_disc_type = CD_GDROM;
static int8_t stub_cable = CT_VGA;
static bool stub_bios_reentry = true;
static uint8_t stub_flash_header[5] = {'0', '0', '1', '1', '0'}; /* US */
static bool stub_flash_ok = true;
static int stub_fallback_region = FLASHROM_REGION_UNKNOWN;

static uint8_t stub_ip[TEST_IP_SIZE];
static uint8_t stub_file_data[4096];
static uint32_t stub_file_size = 2048;
static char stub_expected_filename[32] = "1ST_READ.BIN";

static jmp_buf exec_jmp;
static int exec_kind; /* 1 = bios, 2 = direct */
static uint8_t captured_ip_prefix[TEST_BOOTSTRAP_OFFSET];
static uint8_t captured_image[TEST_IP_SIZE + sizeof(stub_file_data)];
static uint32_t captured_image_size;

int cdrom_get_status(int *status, int *disc_type) {
    if(status)
        *status = 0;
    if(disc_type)
        *disc_type = stub_disc_type;
    return ERR_OK;
}

int8_t vid_check_cable(void) {
    return stub_cable;
}

int flashrom_info(int part, int *start_out, int *size_out) {
    if(!stub_flash_ok || part != FLASHROM_PT_SYSTEM)
        return -1;
    *start_out = 0x1a000;
    *size_out = 8192;
    return 0;
}

int flashrom_read(int offset, void *buffer_out, int bytes) {
    if(!stub_flash_ok || offset != 0x1a000 || bytes != 5)
        return -1;
    memcpy(buffer_out, stub_flash_header, 5);
    return 5;
}

int flashrom_get_region(void) {
    return stub_fallback_region;
}

int gdemu_disc_session(uint32_t *fad) {
    *fad = TEST_SESSION_FAD;
    return ERR_OK;
}

int gdemu_read_sectors(void *buffer, uint32_t fad, size_t count) {
    if(fad == TEST_SESSION_FAD && count == TEST_IP_SIZE / TEST_SECTOR_SIZE) {
        memcpy(buffer, stub_ip, TEST_IP_SIZE);
        return ERR_OK;
    }
    if(fad >= TEST_FILE_FAD) {
        size_t offset = (size_t)(fad - TEST_FILE_FAD) * TEST_SECTOR_SIZE;
        size_t bytes = count * TEST_SECTOR_SIZE;
        if(offset + bytes <= sizeof(stub_file_data)) {
            memcpy(buffer, stub_file_data + offset, bytes);
            return ERR_OK;
        }
    }
    return -1;
}

bool gdemu_disc_file(const char *name, uint32_t *fad, uint32_t *size) {
    if(strcmp(name, stub_expected_filename) != 0)
        return false;
    *fad = TEST_FILE_FAD;
    *size = stub_file_size;
    return true;
}

void arch_exec_at(const void *image, uint32_t length, uint32_t address) {
    (void)image;
    (void)length;
    (void)address;
    abort();
}

bool disc_boot_test_bios_reentry_available(void) {
    return stub_bios_reentry;
}

void disc_boot_test_bios_boot(void) {
    exec_kind = 1;
    longjmp(exec_jmp, 1);
}

void disc_boot_test_direct_boot(const uint8_t ip_prefix[TEST_BOOTSTRAP_OFFSET],
                                const uint8_t *image, uint32_t image_size) {
    exec_kind = 2;
    memcpy(captured_ip_prefix, ip_prefix, TEST_BOOTSTRAP_OFFSET);
    assert(image_size <= sizeof(captured_image));
    memcpy(captured_image, image, image_size);
    captured_image_size = image_size;
    longjmp(exec_jmp, 2);
}

static void make_ip(const char *area, const char *periph, const char *bootfile) {
    memset(stub_ip, ' ', TEST_IP_SIZE);
    memcpy(stub_ip, "SEGA SEGAKATANA ", 16);
    memcpy(stub_ip + 0x30, area, strlen(area));
    memcpy(stub_ip + 0x38, periph, strlen(periph));
    memcpy(stub_ip + 0x60, bootfile, strlen(bootfile));
    memset(stub_ip + 0x3700, 0, 0x100);
    /* Mark Bootstrap 1 bytes so direct-boot copy can be verified. */
    stub_ip[TEST_BOOTSTRAP_OFFSET] = 0x55;
    stub_ip[TEST_BOOTSTRAP_OFFSET + 1] = 0xAA;
}

static int run_execute(void) {
    exec_kind = 0;
    if(setjmp(exec_jmp) == 0)
        disc_boot_execute();
    return exec_kind;
}

int main(void) {
    char msg[128];

    for(size_t i = 0; i < sizeof(stub_file_data); ++i)
        stub_file_data[i] = (uint8_t)((i * 37u + 11u) & 0xffu);

    /* 1. Same-region VGA-capable GD-ROM without Fast Boot -> retail BIOS boot. */
    stub_disc_type = CD_GDROM;
    stub_cable = CT_VGA;
    stub_bios_reentry = true;
    stub_flash_ok = true;
    memcpy(stub_flash_header, "00110", 5); /* US */
    strcpy(stub_expected_filename, "1ST_READ.BIN");
    stub_file_size = 2048;
    make_ip("U       ", "0799A10", "1ST_READ.BIN");
    assert(disc_boot_prepare(true, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 1);

    /* 2. Same-region VGA-capable GD-ROM with Fast Boot -> direct boot, unpatched IP.BIN. */
    assert(disc_boot_prepare(true, true, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 2);
    assert(memcmp(captured_ip_prefix + 0x30, "U       ", 8) == 0);
    assert(captured_ip_prefix[0x3d] == '1');
    assert(captured_image_size == (TEST_IP_SIZE - TEST_BOOTSTRAP_OFFSET) + 2048u);
    assert(captured_image[0] == 0x55 && captured_image[1] == 0xAA);
    assert(memcmp(captured_image + (TEST_IP_SIZE - TEST_BOOTSTRAP_OFFSET),
                  stub_file_data, 2048) == 0);

    /* 3. Out-of-region JP GD-ROM on US console without Fast Boot -> automatic
       region-free direct boot + JUE area symbols + 0x3700 area protection slots. */
    make_ip("J       ", "0799A10", "1ST_READ.BIN");
    assert(disc_boot_prepare(false, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 2);
    assert(memcmp(captured_ip_prefix + 0x30, "JUE     ", 8) == 0);
    assert(memcmp(captured_ip_prefix + 0x3704, "For JAPAN,TAIWAN,PHILIPINES.", 28) == 0);
    assert(memcmp(captured_ip_prefix + 0x3724, "For USA and CANADA.         ", 28) == 0);
    assert(memcmp(captured_ip_prefix + 0x3744, "For EUROPE.                 ", 28) == 0);
    assert(captured_ip_prefix[0x3700] == 0x0e && captured_ip_prefix[0x3701] == 0xa0);

    /* 4. Asian NTSC-J variant ("00010", byte 2 = '0') matches 'J' disc via BIOS
       boot, and patches an 'E' disc automatically. */
    memcpy(stub_flash_header, "00010", 5);
    make_ip("J       ", "0799A10", "1ST_READ.BIN");
    assert(disc_boot_prepare(false, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 1);
    make_ip("E       ", "0799A10", "1ST_READ.BIN");
    assert(disc_boot_prepare(false, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 2);
    assert(memcmp(captured_ip_prefix + 0x30, "JUE     ", 8) == 0);

    /* 5. Out-of-region + non-VGA GD-ROM on VGA cable with Force VGA -> patches both. */
    memcpy(stub_flash_header, "00110", 5); /* US */
    make_ip("E       ", "0799A00", "1ST_READ.BIN");
    assert(disc_boot_prepare(true, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 2);
    assert(memcmp(captured_ip_prefix + 0x30, "JUE     ", 8) == 0);
    assert(captured_ip_prefix[0x3d] == '1');

    /* 6. Non-VGA GD-ROM on non-VGA cable with Force VGA + no Fast Boot -> BIOS boot. */
    stub_cable = CT_COMPOSITE;
    make_ip("U       ", "0799A00", "1ST_READ.BIN");
    assert(disc_boot_prepare(true, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 1);
    stub_cable = CT_VGA;

    /* 7. WinCE GD-ROM: Fast Boot / region mismatch gracefully falls back to BIOS,
       while Force VGA on non-VGA WinCE disc is rejected cleanly. */
    strcpy(stub_expected_filename, "0WINCEOS.BIN");
    make_ip("J       ", "0799A11", "0WINCEOS.BIN");
    assert(disc_boot_prepare(true, true, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 1);

    make_ip("U       ", "0799A01", "0WINCEOS.BIN");
    const char *wince_err = disc_boot_prepare(true, true, msg, sizeof(msg), NULL);
    assert(wince_err != NULL && strstr(wince_err, "Windows CE") != NULL);
    /* With Force VGA off, WinCE falls back to BIOS cleanly even when Fast Boot is on. */
    assert(disc_boot_prepare(false, true, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 1);

    /* 8. Without retail BIOS re-entry (e.g. HLE BIOS), WinCE reports clear error
       and normal Katana disc still direct-boots. */
    stub_bios_reentry = false;
    assert(disc_boot_prepare(false, false, msg, sizeof(msg), NULL) != NULL);
    strcpy(stub_expected_filename, "1ST_READ.BIN");
    make_ip("U       ", "0799A10", "1ST_READ.BIN");
    assert(disc_boot_prepare(false, false, msg, sizeof(msg), NULL) == NULL);
    assert(run_execute() == 2);

    disc_boot_cancel();
    puts("disc_boot tests passed");
    return 0;
}
