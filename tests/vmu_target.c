#include "vmu_target.h"
#include <dc/maple.h>
#include <dc/maple/vmu.h>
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
    assert(target_catalog_read(0, card + 1, generation(card), &catalog, message, sizeof(message)));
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

int main(void) {
    target_init();
    test_catalog_details_and_copy();
    test_artwork_formats();
    test_invalid_artwork();
    test_batch_preflight();
    test_game_first_and_stale_selection();
    test_partial_move_and_delete();
    test_remote_install();
    puts("VMU target tests passed.");
}
