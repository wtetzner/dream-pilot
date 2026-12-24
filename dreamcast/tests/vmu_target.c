#include "vmu_target.h"
#include <dc/biosfont.h>
#include <dc/maple.h>
#include <dc/maple/vmu.h>
#include <dc/syscalls.h>
#include <dc/vmu_pkg.h>
#include <dc/vmufs.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { SOURCE = 0, DESTINATION = 1, ROOT = 255, FAT = 254, DIRECTORY = 253 };
union block {
    uint8_t data[VMU_BLOCK_SIZE];
    vmu_root_t root;
    uint16_t fat[256];
    vmu_dir_t entries[16];
};
static union block media[2][256];
static maple_device_t controller = {0, 0, {MAPLE_FUNC_CONTROLLER}};
static maple_device_t devices[2] = {
    {0, 1, {MAPLE_FUNC_MEMCARD | MAPLE_FUNC_LCD | MAPLE_FUNC_CLOCK}},
    {0, 2, {MAPLE_FUNC_MEMCARD | MAPLE_FUNC_LCD | MAPLE_FUNC_CLOCK}},
};
static bool present[2] = {true, true}, locked;
static maple_callback_t attach, detach;
static int fail_card = -1, fail_block = -1;
static unsigned writes[2], write_log[2][1024];
static unsigned reads[2][256];
static uint8_t fake_bios_icons[TARGET_ICON_SHAPES][TARGET_ICON_MONO_BYTES];
static bool font_locked;
static int lcd_status = MAPLE_EOK;
static unsigned lcd_calls[2];
static uint8_t last_lcd[2][TARGET_LCD_BYTES];
static char message[256];
static struct target_catalog catalog;
static struct target_file_details details;
static struct target_file selection[TARGET_MAX_FILES];

maple_device_t *maple_enum_dev(unsigned port, unsigned unit) {
    if(port || unit > 2)
        return NULL;
    if(unit == 0)
        return &controller;
    return present[unit - 1] ? &devices[unit - 1] : NULL;
}
void maple_attach_callback(uint32_t functions, maple_callback_t callback, void *data) {
    (void)functions;
    assert(data == NULL);
    attach = callback;
}
void maple_detach_callback(uint32_t functions, maple_callback_t callback, void *data) {
    (void)functions;
    assert(data == NULL);
    detach = callback;
}
int vmufs_mutex_lock(void) {
    assert(!locked);
    locked = true;
    return 0;
}
void vmufs_mutex_unlock(void) {
    assert(locked);
    locked = false;
}
void vmufs_dir_fill_time(vmu_dir_t *entry) {
    entry->timestamp = (vmu_timestamp_t){0x20, 0x25, 0x01, 0x02, 0, 0, 0, 0};
}
int vmu_block_read(maple_device_t *device, unsigned block, void *out) {
    assert(locked && block <= ROOT && device->unit >= 1 && device->unit <= 2);
    ++reads[device->unit - 1][block];
    memcpy(out, media[device->unit - 1][block].data, VMU_BLOCK_SIZE);
    return MAPLE_EOK;
}
int vmu_block_write(maple_device_t *device, unsigned block, const void *in) {
    unsigned card = device->unit - 1;
    assert(locked && block <= ROOT && card <= DESTINATION && writes[card] < 1024);
    write_log[card][writes[card]++] = block;
    if(fail_card == (int)card && fail_block == (int)block)
        return -1;
    memcpy(media[card][block].data, in, VMU_BLOCK_SIZE);
    return MAPLE_EOK;
}
int vmu_draw_lcd_rotated(maple_device_t *device, const void *bitmap) {
    unsigned card = device->unit - 1;
    assert(card <= DESTINATION && ((uintptr_t)bitmap % 4) == 0);
    ++lcd_calls[card];
    if(lcd_status == MAPLE_EOK)
        memcpy(last_lcd[card], bitmap, TARGET_LCD_BYTES);
    return lcd_status;
}
int syscall_font_lock(void) {
    assert(!font_locked);
    font_locked = true;
    return 0;
}
void syscall_font_unlock(void) {
    assert(font_locked);
    font_locked = false;
}
uint8_t *bfont_find_icon(bfont_vmu_icon_t icon) {
    assert(font_locked);
    if(icon < BFONT_ICON_VMUICON || icon > BFONT_ICON_EMBROIDERY)
        return NULL;
    return fake_bios_icons[icon - BFONT_ICON_VMUICON];
}

static unsigned generation(unsigned card) {
    return target_generation(0, card + 1);
}

static void format_card(unsigned card, unsigned blocks) {
    memset(media[card], 0, sizeof(media[card]));
    vmu_root_t *root = &media[card][ROOT].root;
    memset(root->magic, 0x55, sizeof(root->magic));
    root->fat_loc = FAT;
    root->fat_size = 1;
    root->dir_loc = DIRECTORY;
    root->dir_size = 1;
    root->blk_cnt = blocks;
    for(unsigned b = 0; b < blocks; ++b)
        media[card][FAT].fat[b] = VMU_FAT_UNALLOCATED;
    writes[card] = 0;
    memset(reads[card], 0, sizeof(reads[card]));
    fail_card = fail_block = -1;
    attach(&devices[card], NULL);
}

static vmu_dir_t *make_file(unsigned card, unsigned index, uint8_t type, const char *filename,
                            const unsigned *chain, unsigned blocks, unsigned header_offset) {
    vmu_dir_t *entry = &media[card][DIRECTORY].entries[index];
    *entry = (vmu_dir_t){.filetype = type, .firstblk = chain[0], .filesize = blocks, .hdroff = header_offset};
    memset(entry->filename, ' ', sizeof(entry->filename));
    memcpy(entry->filename, filename, strlen(filename));
    entry->timestamp = (vmu_timestamp_t){0x20, 0x24, 0x12, 0x30, 0x21, 0x23, 0x45, 1};
    for(unsigned i = 0; i < blocks; ++i) {
        media[card][FAT].fat[chain[i]] = i + 1 < blocks ? chain[i + 1] : VMU_FAT_LAST_IN_FILE;
        memset(media[card][chain[i]].data, 0x20 + i, VMU_BLOCK_SIZE);
    }
    return entry;
}

static void list_card(unsigned card) {
    assert(target_catalog_read(0, card + 1, generation(card), &catalog, true, message, sizeof(message)));
}

static bool manage(enum target_operation op, size_t count, bool replace, size_t *completed, unsigned *after) {
    return target_manage(0, SOURCE + 1, generation(SOURCE), 0, DESTINATION + 1, generation(DESTINATION),
                         op, selection, count, replace, completed, after, message, sizeof(message));
}

static void test_catalog_details_and_copy(void) {
    format_card(SOURCE, 200);
    format_card(DESTINATION, 200);
    const unsigned chain[] = {180, 43, 199};
    vmu_dir_t *original = make_file(SOURCE, 5, VMU_FILE_DATA, "FRAGMENT", chain, 3, 0);
    original->copyprotect = VMU_FILE_PROTECTED;
    original->pad1[1] = 0x8a;
    vmu_hdr_t header = {0};
    memcpy(header.desc_short, "Short description", sizeof(header.desc_short));
    memcpy(header.desc_long, "Long description", 16);
    memcpy(header.app_id, "Sample game", 11);
    header.icon_cnt = 1;
    header.icon_pal[1] = 0xf123;
    header.icon_pal[2] = 0x0abc;
    memcpy(media[SOURCE][chain[0]].data, &header, sizeof(header));
    memset(media[SOURCE][chain[0]].data + sizeof(header), 0x12, VMU_BLOCK_SIZE - sizeof(header));
    memset(media[SOURCE][chain[1]].data, 0x21, sizeof(header));
    list_card(SOURCE);
    assert(catalog.count == 1 && catalog.total_blocks == 200 && catalog.free_blocks == 197);
    assert(catalog.files[0].protected_file && catalog.files[0].directory_index == 5);
    assert(!strcmp(catalog.files[0].display_name, "FRAGMENT"));
    assert(!strcmp(catalog.files[0].modified, "2024-12-30 21:23:45"));
    selection[0] = catalog.files[0];
    assert(target_details_read(0, 1, generation(SOURCE), &selection[0], &details, message, sizeof(message)));
    assert(!strcmp(details.short_description, "Short descriptio"));
    assert(!strcmp(details.long_description, "Long description"));
    assert(!strcmp(details.application, "Sample game"));
    assert(details.has_header && details.has_icon && details.icon_count == 1 && !details.has_eyecatch);
    assert(!details.artwork_truncated && details.icon[0][0] == 0xff112233 && details.icon[0][1] == 0x00aabbcc);
    assert(details.icon[0][768] == 0x00aabbcc && details.icon[0][769] == 0xff112233);

    unsigned before = generation(SOURCE), after;
    size_t completed;
    assert(manage(TARGET_COPY, 1, false, &completed, &after));
    assert(completed == 1 && before == after && after == generation(SOURCE));
    assert(writes[SOURCE] == 0);
    list_card(DESTINATION);
    assert(catalog.count == 1 && catalog.free_blocks == 197);
    vmu_dir_t copy = media[DESTINATION][DIRECTORY].entries[0];
    unsigned block = copy.firstblk;
    for(unsigned i = 0; i < 3; ++i) {
        assert(!memcmp(media[DESTINATION][block].data, media[SOURCE][chain[i]].data, VMU_BLOCK_SIZE));
        block = media[DESTINATION][FAT].fat[block];
    }
    assert(block == VMU_FAT_LAST_IN_FILE);
    copy.firstblk = original->firstblk;
    assert(!memcmp(&copy, original, sizeof(copy)));

    struct target_info info;
    target_scan(0, 2, &info);
    assert(info.readable && info.capacity_known && info.generation == generation(DESTINATION));
    assert(info.free_blocks == 197);
    media[DESTINATION][FAT].fat[media[DESTINATION][DIRECTORY].entries[0].firstblk] = VMU_FAT_UNALLOCATED;
    target_scan(0, 2, &info);
    assert(!info.readable && !info.capacity_known);
}

static void put_word(uint8_t *bytes, uint16_t word) {
    bytes[0] = word & 0xff;
    bytes[1] = word >> 8;
}

static void test_artwork_formats(void) {
    static const uint16_t colors[] = {0xf123, 0x4abc, 0x0135, 0x9fed};
    static const uint32_t expected[] = {0xff112233, 0x44aabbcc, 0x00113355, 0x99ffeedd};
    static const uint8_t indices[] = {0, 13, 128, 255};
    enum { PIXELS = 72 * 56 };
    static const size_t sizes[] = {0, PIXELS * 2, 512 + PIXELS, 32 + PIXELS / 2};
    for(unsigned type = VMUPKG_EC_NONE; type <= VMUPKG_EC_16COL; ++type) {
        format_card(SOURCE, 200);
        vmu_hdr_t header = {0};
        memcpy(header.desc_short, "VMU desc", 8);
        memcpy(header.desc_long, "Dreamcast desc", 14);
        memcpy(header.app_id, "App", 3);
        header.icon_cnt = type == VMUPKG_EC_16BIT ? 0 : 3;
        header.icon_anim_speed = 16;
        header.eyecatch_type = type;
        header.crc = 0x9a86;
        header.data_len = 0x12345678;
        header.reserved[0] = 0x12;
        header.reserved[19] = 0x89;
        for(unsigned i = 0; i < 16; ++i)
            header.icon_pal[i] = colors[i % 4];

        /* GAME header is not at the beginning of its file. Test fragmented
           data files too, so physical adjacency cannot mask offset errors. */
        unsigned offset = type == VMUPKG_EC_16BIT ? 1 : 0;
        size_t artwork_bytes = sizeof(header) + header.icon_cnt * 512 + sizes[type];
        unsigned end = offset + (artwork_bytes + 511) / 512;
        unsigned blocks = end + 1; /* Leave an unread payload block after artwork. */
        unsigned chain[24];
        assert(blocks <= sizeof(chain) / sizeof(*chain));
        for(unsigned i = 0; i < blocks; ++i)
            chain[i] = offset ? i : (i * 7 + 13) % 200;
        make_file(SOURCE, 0, offset ? VMU_FILE_GAME : VMU_FILE_DATA, "ARTWORK", chain, blocks, offset);

        uint8_t artwork[24 * VMU_BLOCK_SIZE] = {0};
        memcpy(artwork, &header, sizeof(header));
        for(unsigned i = 0; i < header.icon_cnt; ++i) {
            uint8_t *pixels = artwork + sizeof(header) + 512 * i;
            for(size_t j = 0; j < 512; ++j)
                pixels[j] = (((j + i) % 4) << 4) | ((j + i + 1) % 4);
        }
        uint8_t *eye = artwork + sizeof(header) + header.icon_cnt * 512;
        switch(type) {
            case VMUPKG_EC_16BIT:
                for(size_t i = 0; i < PIXELS; ++i)
                    put_word(eye + i * 2, colors[i % 4]);
                break;
            case VMUPKG_EC_256COL:
                for(size_t i = 0; i < 4; ++i)
                    put_word(eye + indices[i] * 2, colors[i]);
                for(size_t i = 0; i < PIXELS; ++i)
                    eye[512 + i] = indices[i % 4];
                break;
            case VMUPKG_EC_16COL:
                for(size_t i = 0; i < 4; ++i)
                    put_word(eye + i * 2, colors[i]);
                for(size_t i = 0; i < PIXELS / 2; ++i)
                    eye[32 + i] = ((i * 2) % 4) << 4 | ((i * 2 + 1) % 4);
                break;
        }
        for(unsigned i = offset; i < end; ++i)
            memcpy(media[SOURCE][chain[i]].data, artwork + (i - offset) * 512, 512);

        list_card(SOURCE);
        assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
        assert(details.has_header && !details.artwork_truncated && details.header_offset == offset);
        assert(!strcmp(details.short_description, "VMU desc"));
        assert(!strcmp(details.long_description, "Dreamcast desc"));
        assert(!strcmp(details.application, "App"));
        assert(details.icon_count == header.icon_cnt && details.icon_anim_speed == 16);
        assert(details.eyecatch_type == type && details.crc == 0x9a86 && details.data_length == 0x12345678);
        assert(!memcmp(details.reserved, header.reserved, sizeof(header.reserved)));
        assert(!memcmp(details.icon_palette, header.icon_pal, sizeof(header.icon_pal)));
        assert(details.has_icon == (header.icon_cnt != 0));
        assert(details.has_eyecatch == (type != VMUPKG_EC_NONE));
        for(unsigned i = 0; i < header.icon_cnt; ++i)
            for(size_t j = 0; j < 512; ++j) {
                assert(details.icon[i][j * 2] == expected[(j + i) % 4]);
                assert(details.icon[i][j * 2 + 1] == expected[(j + i + 1) % 4]);
            }
        for(size_t i = 0; i < PIXELS; ++i)
            assert(details.eyecatch[i] == (type ? expected[i % 4] : 0));
        assert(reads[SOURCE][chain[end]] == 0);
        if(offset)
            assert(reads[SOURCE][chain[0]] == 0);
        assert(writes[SOURCE] == 0);
    }
}

static void test_invalid_artwork(void) {
    format_card(SOURCE, 200);
    const unsigned chain[] = {53, 112};
    vmu_dir_t *entry = make_file(SOURCE, 0, VMU_FILE_DATA, "DAMAGED", chain, 2, 0);
    vmu_hdr_t header = {0};
    header.icon_cnt = 1;
    header.icon_pal[0] = 0xf123;
    header.eyecatch_type = VMUPKG_EC_16COL;
    memset(media[SOURCE][chain[0]].data, 0, 512);
    memset(media[SOURCE][chain[1]].data, 0, 512);
    memcpy(media[SOURCE][chain[0]].data, &header, sizeof(header));
    list_card(SOURCE);
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(details.has_header && details.has_icon && details.artwork_truncated && !details.has_eyecatch);
    assert(details.eyecatch_type == VMUPKG_EC_16COL && details.icon[0][1023] == 0xff112233);

    header.eyecatch_type = UINT16_MAX;
    memcpy(media[SOURCE][chain[0]].data, &header, sizeof(header));
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(details.has_header && details.has_icon && !details.has_eyecatch && details.artwork_truncated);
    assert(details.eyecatch_type == UINT16_MAX);

    unsigned reads_before = reads[SOURCE][chain[1]];
    header.icon_cnt = UINT16_MAX;
    memcpy(media[SOURCE][chain[0]].data, &header, sizeof(header));
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(details.has_header && details.icon_count == UINT16_MAX && details.artwork_truncated);
    assert(!details.has_icon && !details.has_eyecatch && reads[SOURCE][chain[1]] == reads_before);

    header.icon_cnt = 2;
    header.eyecatch_type = VMUPKG_EC_NONE;
    memcpy(media[SOURCE][chain[0]].data, &header, sizeof(header));
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(details.has_header && !details.has_icon && !details.has_eyecatch && details.artwork_truncated);
    assert(reads[SOURCE][chain[1]] == reads_before);

    entry->hdroff = entry->filesize;
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(!details.has_header && details.header_offset == entry->filesize);

    entry->hdroff = 0;
    memcpy(entry->filename, "ICONDATA_VMS", 12);
    list_card(SOURCE);
    assert(target_details_read(0, 1, generation(SOURCE), &catalog.files[0], &details, message, sizeof(message)));
    assert(!details.has_header && !details.has_icon && !details.has_eyecatch);
}

static void test_batch_preflight(void) {
    format_card(SOURCE, 16);
    format_card(DESTINATION, 5);
    const unsigned one[] = {15, 14}, two[] = {13, 12, 11, 10};
    make_file(SOURCE, 0, VMU_FILE_DATA, "ONE", one, 2, 0);
    make_file(SOURCE, 1, VMU_FILE_DATA, "TWO", two, 4, 0);
    list_card(SOURCE);
    memcpy(selection, catalog.files, catalog.count * sizeof(*selection));
    size_t completed;
    unsigned after;
    assert(!manage(TARGET_COPY, 2, false, &completed, &after));
    assert(completed == 0 && writes[SOURCE] == 0 && writes[DESTINATION] == 0);

    format_card(DESTINATION, 16);
    make_file(DESTINATION, 0, VMU_FILE_DATA, "TWO", one, 2, 0);
    assert(!manage(TARGET_MOVE, 2, false, &completed, &after));
    assert(completed == 0 && writes[SOURCE] == 0 && writes[DESTINATION] == 0);
    assert(manage(TARGET_COPY, 2, true, &completed, &after));
    assert(completed == 2);
    list_card(DESTINATION);
    assert(catalog.count == 2 && catalog.free_blocks == 10);
}

static void test_game_first_and_stale_selection(void) {
    format_card(SOURCE, 16);
    format_card(DESTINATION, 4);
    const unsigned data[] = {15, 10}, game[] = {0, 1};
    make_file(SOURCE, 0, VMU_FILE_DATA, "DATA", data, 2, 0);
    make_file(SOURCE, 1, VMU_FILE_GAME, "GAME", game, 2, 1);
    list_card(SOURCE);
    memcpy(selection, catalog.files, 2 * sizeof(*selection));
    unsigned after;
    size_t completed;
    unsigned stale = generation(DESTINATION);
    present[DESTINATION] = false;
    detach(&devices[DESTINATION], NULL);
    present[DESTINATION] = true;
    attach(&devices[DESTINATION], NULL);
    assert(!target_manage(0, 1, generation(SOURCE), 0, 2, stale, TARGET_COPY, selection, 2,
                          false, &completed, &after, message, sizeof(message)));
    assert(completed == 0 && writes[DESTINATION] == 0);
    stale = generation(SOURCE);
    attach(&devices[SOURCE], NULL);
    assert(!target_manage(0, 1, stale, 0, 2, generation(DESTINATION), TARGET_COPY, selection, 2,
                          false, &completed, &after, message, sizeof(message)));
    assert(completed == 0 && writes[DESTINATION] == 0);
    assert(manage(TARGET_COPY, 2, false, &completed, &after));
    assert(completed == 2);
    vmu_dir_t *entry = media[DESTINATION][DIRECTORY].entries;
    assert(entry[0].filetype == VMU_FILE_GAME && entry[0].firstblk == 0 && entry[0].hdroff == 1);
    assert(entry[1].filetype == VMU_FILE_DATA && entry[1].firstblk == 3);
}

static void test_partial_move_and_delete(void) {
    format_card(SOURCE, 16);
    format_card(DESTINATION, 16);
    const unsigned one[] = {12}, two[] = {13};
    make_file(SOURCE, 0, VMU_FILE_DATA, "ONE", one, 1, 0);
    make_file(SOURCE, 1, VMU_FILE_DATA, "TWO", two, 1, 0);
    list_card(SOURCE);
    memcpy(selection, catalog.files, 2 * sizeof(*selection));
    unsigned before = generation(SOURCE), after;
    size_t completed;
    fail_card = DESTINATION;
    fail_block = 14; /* Second copy, after first copy and deletion. */
    assert(!manage(TARGET_MOVE, 2, false, &completed, &after));
    assert(completed == 1 && after == before + 1 && after == generation(SOURCE));
    assert(media[SOURCE][DIRECTORY].entries[0].filetype == 0);
    assert(media[SOURCE][FAT].fat[one[0]] == VMU_FAT_UNALLOCATED);
    assert(media[SOURCE][DIRECTORY].entries[1].filetype == VMU_FILE_DATA);
    assert(media[SOURCE][FAT].fat[two[0]] == VMU_FAT_LAST_IN_FILE);
    assert(media[DESTINATION][DIRECTORY].entries[0].filetype == VMU_FILE_DATA);
    assert(media[DESTINATION][DIRECTORY].entries[1].filetype == 0);
    assert(writes[SOURCE] == 2 && write_log[SOURCE][0] == DIRECTORY && write_log[SOURCE][1] == FAT);

    /* A failed directory update must never free the underlying file blocks. */
    selection[0] = selection[1];
    fail_card = SOURCE;
    fail_block = DIRECTORY;
    before = generation(SOURCE);
    assert(!manage(TARGET_DELETE, 1, false, &completed, &after));
    assert(completed == 0 && after == before + 1);
    assert(writes[SOURCE] == 3 && media[SOURCE][FAT].fat[two[0]] == VMU_FAT_LAST_IN_FILE);
    fail_card = -1;
    assert(manage(TARGET_DELETE, 1, false, &completed, &after));
    assert(completed == 1 && media[SOURCE][FAT].fat[two[0]] == VMU_FAT_UNALLOCATED);
    list_card(SOURCE);
    assert(catalog.count == 0 && catalog.free_blocks == 16);
}

static void test_remote_install(void) {
    format_card(DESTINATION, 16);
    uint8_t game[2 * VMU_BLOCK_SIZE], save[VMU_BLOCK_SIZE];
    memset(game, 0x77, sizeof(game));
    memset(save, 0x33, sizeof(save));
    unsigned before = generation(DESTINATION);
    assert(target_install(0, 2, before, "GAME", game, sizeof(game), false, false,
                          message, sizeof(message)));
    assert(generation(DESTINATION) == before + 1);
    vmu_dir_t *entries = media[DESTINATION][DIRECTORY].entries;
    assert(entries[0].filetype == VMU_FILE_GAME && entries[0].firstblk == 0 && entries[0].hdroff == 1);
    assert(!memcmp(entries[0].filename, "GAME\0\0\0\0\0\0\0\0", 12));
    assert(entries[0].copyprotect == VMU_FILE_COPYABLE && entries[0].timestamp.year == 0x25);
    assert(!memcmp(media[DESTINATION][0].data, game, VMU_BLOCK_SIZE));
    assert(!memcmp(media[DESTINATION][1].data, game + VMU_BLOCK_SIZE, VMU_BLOCK_SIZE));

    before = generation(DESTINATION);
    unsigned written = writes[DESTINATION];
    assert(!target_install(0, 2, before, "ANOTHER", game, sizeof(game), false, false,
                           message, sizeof(message)));
    assert(strstr(message, "Use --replace to overwrite it.") && generation(DESTINATION) == before);
    assert(writes[DESTINATION] == written);
    assert(target_install(0, 2, before, "SAVE", save, sizeof(save), false, true,
                          message, sizeof(message)));
    assert(entries[1].filetype == VMU_FILE_DATA && entries[1].firstblk == 15 && entries[1].hdroff == 0);
    assert(entries[1].copyprotect == VMU_FILE_COPYABLE && entries[1].timestamp.year == 0x25);
    assert(!memcmp(media[DESTINATION][15].data, save, sizeof(save)));
    before = generation(DESTINATION);
    written = writes[DESTINATION];
    assert(!target_install(0, 2, before, "SAVE", save, sizeof(save), false, true,
                           message, sizeof(message)));
    assert(strstr(message, "Use --replace to overwrite it.") && generation(DESTINATION) == before);
    assert(writes[DESTINATION] == written);
    memset(save, 0x83, sizeof(save));
    assert(target_install(0, 2, before, "SAVE", save, sizeof(save), true, true,
                          message, sizeof(message)));
    assert(entries[1].firstblk == 14 && media[DESTINATION][FAT].fat[15] == VMU_FAT_UNALLOCATED);
    assert(!memcmp(media[DESTINATION][14].data, save, sizeof(save)));
    assert(target_install(0, 2, generation(DESTINATION), "ANOTHER", game, sizeof(game), true, false,
                          message, sizeof(message)));
    list_card(DESTINATION);
    assert(catalog.count == 2 && catalog.free_blocks == 13);
    assert(!strcmp(catalog.files[0].display_name, "ANOTHER"));
}

static void test_format_vmu(void) {
    /* Formatting an unformatted / corrupted card writes directory, FAT, and root in order. */
    memset(media[SOURCE], 0xaa, sizeof(media[SOURCE]));
    writes[SOURCE] = 0;
    fail_card = fail_block = -1;
    attach(&devices[SOURCE], NULL);

    struct target_info info;
    target_scan(0, 1, &info);
    assert(info.presence == TARGET_READY && !info.readable);

    /* Stale generation is rejected without touching flash. */
    unsigned gen = generation(SOURCE), after = 0;
    assert(!target_format(0, 1, gen - 1, &after, message, sizeof(message)));
    assert(writes[SOURCE] == 0 && generation(SOURCE) == gen);

    /* A write failure before the root block leaves the card unformatted and bumps generation. */
    fail_card = SOURCE;
    fail_block = FAT;
    assert(!target_format(0, 1, gen, &after, message, sizeof(message)));
    assert(after == gen + 1 && generation(SOURCE) == gen + 1);
    assert(media[SOURCE][ROOT].root.magic[0] == 0xaa);
    fail_card = fail_block = -1;

    /* Clean format produces a standard 200-block BIOS-compatible filesystem. */
    gen = generation(SOURCE);
    writes[SOURCE] = 0;
    assert(target_format(0, 1, gen, &after, message, sizeof(message)));
    assert(after == gen + 1 && generation(SOURCE) == gen + 1);
    assert(writes[SOURCE] == 15); /* 13 dir + 1 FAT + 1 root */
    assert(write_log[SOURCE][13] == FAT && write_log[SOURCE][14] == ROOT);
    const vmu_root_t *root = &media[SOURCE][ROOT].root;
    for(size_t i = 0; i < sizeof(root->magic); ++i)
        assert(root->magic[i] == 0x55);
    assert(root->fat_loc == 254 && root->fat_size == 1);
    assert(root->dir_loc == 253 && root->dir_size == 13);
    assert(root->blk_cnt == 200 && root->timestamp.year == 0x25);
    assert(root->unk1[4] == 255 && root->unk2[0] == 31);
    for(unsigned b = 0; b <= 240; ++b)
        assert(media[SOURCE][FAT].fat[b] == VMU_FAT_UNALLOCATED);
    assert(media[SOURCE][FAT].fat[241] == VMU_FAT_LAST_IN_FILE);
    for(unsigned b = 242; b <= 253; ++b)
        assert(media[SOURCE][FAT].fat[b] == b - 1);
    assert(media[SOURCE][FAT].fat[254] == VMU_FAT_LAST_IN_FILE);
    assert(media[SOURCE][FAT].fat[255] == VMU_FAT_LAST_IN_FILE);
    for(unsigned b = 241; b <= 253; ++b)
        for(unsigned byte = 0; byte < VMU_BLOCK_SIZE; ++byte)
            assert(media[SOURCE][b].data[byte] == 0);

    target_scan(0, 1, &info);
    assert(info.presence == TARGET_READY && info.readable && info.capacity_known);
    assert(info.total_blocks == 200 && info.free_blocks == 200);
    list_card(SOURCE);
    assert(catalog.count == 0 && catalog.total_blocks == 200 && catalog.free_blocks == 200);

    /* Formatting a populated card wipes all files cleanly. */
    uint8_t save[VMU_BLOCK_SIZE] = {0x42};
    assert(target_install(0, 1, generation(SOURCE), "SAVE", save, sizeof(save), false, true,
                          message, sizeof(message)));
    list_card(SOURCE);
    assert(catalog.count == 1 && catalog.free_blocks == 199);
    assert(target_format(0, 1, generation(SOURCE), &after, message, sizeof(message)));
    list_card(SOURCE);
    assert(catalog.count == 0 && catalog.free_blocks == 200);

    /* Missing VMU is rejected cleanly. */
    present[SOURCE] = false;
    assert(!target_format(0, 1, generation(SOURCE), &after, message, sizeof(message)));
    present[SOURCE] = true;
}

static void test_appearance_icondata_game_icon_and_lcd(void) {
    /* Verify BIOS icons are copied upright without rotation (MSB-first top-to-bottom). */
    const uint8_t *bios0 = target_bios_icon(0);
    assert(bios0 != NULL);
    assert((bios0[0] & 0x80) != 0);
    assert((bios0[31 * 4 + 3] & 0x01) == 0);
    assert(target_bios_icon(TARGET_ICON_SHAPES) == NULL);

    format_card(SOURCE, 200);
    unsigned gen = generation(SOURCE), after = 0;

    /* Default appearance read. */
    struct target_appearance app;
    bool has_icondata = true;
    assert(target_read_appearance(0, 1, gen, &app, &has_icondata, message, sizeof(message)));
    assert(!app.use_custom_color && app.icon_shape == 0 && !has_icondata);

    /* Reject out-of-range icon shapes and stale generations without writing. */
    writes[SOURCE] = 0;
    struct target_appearance bad = {.use_custom_color = true, .red = 10, .green = 20, .blue = 30, .alpha = 200, .icon_shape = 124};
    assert(!target_set_appearance(0, 1, gen, &bad, false, &after, message, sizeof(message)));
    assert(writes[SOURCE] == 0);
    struct target_appearance custom = {.use_custom_color = true, .red = 0x1e, .green = 0x90, .blue = 0xff, .alpha = 0xc8, .icon_shape = 16};
    assert(!target_set_appearance(0, 1, gen - 1, &custom, false, &after, message, sizeof(message)));
    assert(writes[SOURCE] == 0);

    /* Write custom color (BGRA in root block) and built-in icon shape. */
    assert(target_set_appearance(0, 1, gen, &custom, false, &after, message, sizeof(message)));
    assert(writes[SOURCE] == 1 && write_log[SOURCE][0] == ROOT && after == gen + 1);
    const vmu_root_t *root = &media[SOURCE][ROOT].root;
    assert(root->use_custom == 1 && root->custom_color[0] == 0xff &&
           root->custom_color[1] == 0x90 && root->custom_color[2] == 0x1e &&
           root->custom_color[3] == 0xc8 && root->icon_shape == 16);

    /* Saving identical appearance skips writing. */
    gen = generation(SOURCE);
    writes[SOURCE] = 0;
    assert(target_set_appearance(0, 1, gen, &custom, false, &after, message, sizeof(message)));
    assert(writes[SOURCE] == 0 && after == gen);

    /* Install a 2-block ICONDATA_VMS with both monochrome and 16-color icons. */
    uint8_t icondata[2 * VMU_BLOCK_SIZE] = {0};
    memcpy(icondata, "My Custom Icon  ", 16);
    icondata[16] = 24; /* mono_offset = 0x18 */
    icondata[20] = 152; /* color_offset = 0x98 */
    icondata[24] = 0xa5; /* upright mono top-left byte */
    icondata[24 + 127] = 0x5a; /* upright mono bottom-right byte */
    /* Palette entry 1 = ARGB4444 0xF123, entry 2 = 0xFABC */
    icondata[152 + 2] = 0x23;
    icondata[152 + 3] = 0xf1;
    icondata[152 + 4] = 0xbc;
    icondata[152 + 5] = 0xfa;
    icondata[152 + 32] = 0x12; /* pixel (0,0)=1, pixel (1,0)=2 */
    assert(target_install(0, 1, generation(SOURCE), "ICONDATA_VMS", icondata, sizeof(icondata),
                          true, true, message, sizeof(message)));

    /* Also install a VMU game with a 2-frame animated icon. */
    uint8_t game[4 * VMU_BLOCK_SIZE] = {0};
    vmu_hdr_t *hdr = (vmu_hdr_t *)(game + VMU_BLOCK_SIZE);
    memcpy(hdr->desc_short, "CHAO ADVENTURE  ", 16);
    hdr->icon_cnt = 2;
    hdr->icon_anim_speed = 6;
    hdr->icon_pal[1] = 0xf0f0;
    hdr->icon_pal[2] = 0xf00f;
    game[VMU_BLOCK_SIZE + sizeof(vmu_hdr_t)] = 0x10;
    game[VMU_BLOCK_SIZE + sizeof(vmu_hdr_t) + TARGET_ICON_COLOR_PIXELS] = 0x20;
    assert(target_install(0, 1, generation(SOURCE), "CHAOADV", game, sizeof(game),
                          true, false, message, sizeof(message)));

    struct target_info info;
    target_scan(0, 1, &info);
    assert(info.readable && info.appearance.use_custom_color);
    assert(info.appearance.red == 0x1e && info.appearance.green == 0x90 &&
           info.appearance.blue == 0xff && info.appearance.alpha == 0xc8);
    assert(info.appearance.icon_shape == 16);
    assert(info.has_icondata && info.has_custom_mono_icon && info.has_custom_color_icon);
    assert(info.custom_mono_icon[0] == 0xa5 && info.custom_mono_icon[127] == 0x5a);
    assert(info.custom_color_palette[1] == 0xf123 && info.custom_color_palette[2] == 0xfabc);
    assert(info.custom_color_pixels[0] == 0x12);
    assert(!strcmp(info.title, "CHAO ADVENTURE"));
    assert(info.game_icon_count == 2 && info.game_icon_anim_speed == 6);
    assert(info.game_icon_palette[1] == 0xf0f0 && info.game_icon_pixels[0][0] == 0x10 &&
           info.game_icon_pixels[1][0] == 0x20);

    /* Inspecting ICONDATA_VMS in file details decodes its header and 16-color icon. */
    list_card(SOURCE);
    const struct target_file *icon_file = NULL;
    for(size_t i = 0; i < catalog.count; ++i)
        if(!strcmp(catalog.files[i].display_name, "ICONDATA_VMS"))
            icon_file = &catalog.files[i];
    assert(icon_file != NULL);
    assert(target_details_read(0, 1, catalog.generation, icon_file, &details, message, sizeof(message)));
    assert(!details.has_header && details.has_icon && details.icon_count == 1);
    assert(!strcmp(details.short_description, "My Custom Icon"));
    assert(details.icon_palette[1] == 0xf123 && details.icon[0][0] == 0xff112233u);

    /* Raw details helper reads ICONDATA_VMS and minimal VMS header+icons without trailing data. */
    uint8_t raw_buf[16384];
    size_t raw_size = 0;
    struct target_file raw_file;
    enum target_details_kind kind = TARGET_DETAILS_NONE;
    unsigned hdroff = 0;
    uint8_t icon_name[12] = {'I','C','O','N','D','A','T','A','_','V','M','S'};
    assert(target_read_details_raw(0, 1, catalog.generation, icon_name, true,
                                   &raw_file, &kind, &hdroff, raw_buf, sizeof(raw_buf),
                                   &raw_size, message, sizeof(message)));
    assert(kind == TARGET_DETAILS_ICONDATA && raw_size == 2 * VMU_BLOCK_SIZE &&
           !strcmp(raw_file.display_name, "ICONDATA_VMS"));
    uint8_t empty_name[12] = {0};
    assert(target_read_details_raw(0, 1, catalog.generation, empty_name, false,
                                   &raw_file, &kind, &hdroff, raw_buf, sizeof(raw_buf),
                                   &raw_size, message, sizeof(message)));
    assert(kind == TARGET_DETAILS_VMS && hdroff == 1 &&
           raw_size == sizeof(vmu_hdr_t) + 2 * TARGET_ICON_COLOR_PIXELS &&
           !strcmp(raw_file.display_name, "CHAOADV"));
    uint8_t missing_name[12] = {'N','O','P','E',0};
    assert(!target_read_details_raw(0, 1, catalog.generation, missing_name, true,
                                    &raw_file, &kind, &hdroff, raw_buf, sizeof(raw_buf),
                                    &raw_size, message, sizeof(message)));

    /* LCD composition prefers ICONDATA_VMS mono icon centered (cols 8..39). */
    lcd_calls[SOURCE] = 0;
    lcd_status = MAPLE_EAGAIN;
    assert(!target_draw_lcd(0, 1, &info));
    assert(lcd_calls[SOURCE] == 1);
    lcd_status = MAPLE_EOK;
    assert(target_draw_lcd(0, 1, &info));
    assert(lcd_calls[SOURCE] == 2);
    assert(last_lcd[SOURCE][0] == 0 && last_lcd[SOURCE][1] == 0xa5 && last_lcd[SOURCE][5] == 0);
    assert(last_lcd[SOURCE][31 * 6 + 4] == 0x5a);

    /* Clearing ICONDATA_VMS via target_set_appearance deletes it and switches LCD to BIOS icon. */
    struct target_appearance reset_app = {.use_custom_color = false, .icon_shape = 0};
    assert(target_set_appearance(0, 1, generation(SOURCE), &reset_app, true, &after,
                                 message, sizeof(message)));
    target_scan(0, 1, &info);
    assert(!info.appearance.use_custom_color && info.appearance.icon_shape == 0 && !info.has_icondata);
    assert(target_draw_lcd(0, 1, &info));
    assert(last_lcd[SOURCE][1] == bios0[0]);

    /* Unformatted card produces a non-empty fallback slot badge on the LCD. */
    struct target_info unreadable = {.presence = TARGET_READY, .readable = false};
    uint8_t fallback[TARGET_LCD_BYTES];
    target_compose_lcd(&unreadable, 0, 1, fallback);
    unsigned lit = 0;
    for(unsigned i = 0; i < TARGET_LCD_BYTES; ++i)
        if(fallback[i])
            ++lit;
    assert(lit > 20);
}

static void test_catalog_inline_icons(void) {
    format_card(SOURCE, 200);

    /* 1. Fragmented 2-block VMS save with a valid frame-0 icon. */
    const unsigned save_chain[] = {170, 55};
    make_file(SOURCE, 0, VMU_FILE_DATA, "SAVEICON", save_chain, 2, 0);
    vmu_hdr_t save_hdr = {0};
    save_hdr.icon_cnt = 1;
    save_hdr.icon_pal[1] = 0xf123;
    save_hdr.icon_pal[2] = 0xf456;
    memset(media[SOURCE][save_chain[0]].data, 0, VMU_BLOCK_SIZE);
    memset(media[SOURCE][save_chain[1]].data, 0, VMU_BLOCK_SIZE);
    memcpy(media[SOURCE][save_chain[0]].data, &save_hdr, sizeof(save_hdr));
    media[SOURCE][save_chain[0]].data[sizeof(save_hdr)] = 0x12;
    media[SOURCE][save_chain[1]].data[0] = 0x21;

    /* 2. Multi-frame VMS game (hdroff = 1) - frame 0 extracted without touching block 0. */
    const unsigned game_chain[] = {0, 1, 2, 3};
    make_file(SOURCE, 1, VMU_FILE_GAME, "GAMEICON", game_chain, 4, 1);
    vmu_hdr_t game_hdr = {0};
    game_hdr.icon_cnt = 2;
    game_hdr.icon_pal[3] = 0xf0f0;
    memset(media[SOURCE][1].data, 0, VMU_BLOCK_SIZE);
    memset(media[SOURCE][2].data, 0, VMU_BLOCK_SIZE);
    memcpy(media[SOURCE][1].data, &game_hdr, sizeof(game_hdr));
    media[SOURCE][1].data[sizeof(game_hdr)] = 0x30;

    /* 3. Headerless 1-block data file - no valid icon. */
    const unsigned tiny_chain[] = {90};
    make_file(SOURCE, 2, VMU_FILE_DATA, "TINYFILE", tiny_chain, 1, 0);

    /* 4. 16-color ICONDATA_VMS. */
    const unsigned icondata_chain[] = {120, 121};
    make_file(SOURCE, 3, VMU_FILE_DATA, "ICONDATA_VMS", icondata_chain, 2, 0);
    memset(media[SOURCE][120].data, 0, VMU_BLOCK_SIZE);
    memset(media[SOURCE][121].data, 0, VMU_BLOCK_SIZE);
    media[SOURCE][120].data[16] = 24;
    media[SOURCE][120].data[20] = 152;
    media[SOURCE][120].data[152 + 2] = 0x89;
    media[SOURCE][120].data[152 + 3] = 0xf7;
    media[SOURCE][120].data[152 + 32] = 0x10;

    /* include_icons = false skips reading all user data blocks. */
    memset(reads[SOURCE], 0, sizeof(reads[SOURCE]));
    assert(target_catalog_read(0, 1, generation(SOURCE), &catalog, false, message, sizeof(message)));
    assert(catalog.count == 4);
    for(size_t i = 0; i < catalog.count; ++i)
        assert(!catalog.icons[i].valid);
    assert(reads[SOURCE][170] == 0 && reads[SOURCE][0] == 0 && reads[SOURCE][1] == 0 &&
           reads[SOURCE][90] == 0 && reads[SOURCE][120] == 0);

    /* include_icons = true populates frame 0 for VMS files and ICONDATA_VMS. */
    memset(reads[SOURCE], 0, sizeof(reads[SOURCE]));
    assert(target_catalog_read(0, 1, generation(SOURCE), &catalog, true, message, sizeof(message)));
    assert(catalog.count == 4);
    assert(catalog.icons[0].valid && catalog.icons[0].palette[1] == 0xf123 &&
           catalog.icons[0].pixels[0] == 0x12 &&
           catalog.icons[0].pixels[VMU_BLOCK_SIZE - sizeof(vmu_hdr_t)] == 0x21);
    assert(catalog.icons[1].valid && catalog.icons[1].palette[3] == 0xf0f0 &&
           catalog.icons[1].pixels[0] == 0x30);
    assert(reads[SOURCE][0] == 0 && reads[SOURCE][3] == 0);
    assert(!catalog.icons[2].valid && reads[SOURCE][90] == 0);
    assert(catalog.icons[3].valid && catalog.icons[3].palette[1] == 0xf789 &&
           catalog.icons[3].pixels[0] == 0x10);

    /* Mono-only ICONDATA_VMS synthesizes a 4bpp icon with palette[0]=0, palette[1]=0xFDEF. */
    media[SOURCE][120].data[20] = 0; /* clear color_offset */
    media[SOURCE][120].data[24] = 0x80; /* top-left pixel set */
    assert(target_catalog_read(0, 1, generation(SOURCE), &catalog, true, message, sizeof(message)));
    assert(catalog.icons[3].valid && catalog.icons[3].palette[0] == 0x0000 &&
           catalog.icons[3].palette[1] == 0xFDEF && catalog.icons[3].pixels[0] == 0x10);
}

int main(void) {
    /* Place a marker at top-left (0, 0) of BIOS icon 0 and verify it stays upright. */
    fake_bios_icons[0][0] = 0x80;
    target_init();
    test_catalog_details_and_copy();
    test_artwork_formats();
    test_invalid_artwork();
    test_batch_preflight();
    test_game_first_and_stale_selection();
    test_partial_move_and_delete();
    test_remote_install();
    test_format_vmu();
    test_appearance_icondata_game_icon_and_lcd();
    test_catalog_inline_icons();
    puts("VMU target tests passed.");
}
