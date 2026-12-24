#include "vmu_target.h"

#include <arch/irq.h>
#include <dc/biosfont.h>
#include <dc/maple.h>
#include <dc/maple/vmu.h>
#include <dc/syscalls.h>
#include <dc/vmufs.h>
#include <dc/vmu_pkg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    SLOT_COUNT = 2,
    ROOT_BLOCK = 255,
    FORMAT_FAT_LOC = 254,
    FORMAT_DIR_LOC = 253,
    FORMAT_DIR_SIZE = 13,
    FORMAT_USER_BLOCKS = 200,
    GAME_MAX_BLOCKS = 128,
    ICONDATA_HEADER_BYTES = 24,
    ICONDATA_MAX_BLOCKS = 8,
    ENTRIES_PER_BLOCK = VMU_BLOCK_SIZE / sizeof(vmu_dir_t)
};

_Static_assert(TARGET_MAX_FILES == ROOT_BLOCK - 1, "One directory entry per user block");
_Static_assert(TARGET_DATA_FILE == VMU_FILE_DATA && TARGET_GAME_FILE == VMU_FILE_GAME, "File types");
_Static_assert(TARGET_FILE_MAX == (ROOT_BLOCK - 1) * VMU_BLOCK_SIZE, "File must fit the user area");
_Static_assert(TARGET_LIST_ENTRY_SIZE == 1 + VMU_FILENAME_SIZE + 2, "Directory entry wire width");

struct mounted_vmu {
    unsigned port;
    unsigned slot;
    unsigned generation;
    maple_device_t *device;
};

struct filesystem {
    vmu_root_t root;
    vmu_dir_t *directory;
    uint16_t fat[ROOT_BLOCK + 1];
};

static volatile unsigned generations[MAPLE_PORT_COUNT][SLOT_COUNT];
static uint8_t bios_icons[TARGET_ICON_SHAPES][TARGET_ICON_MONO_BYTES];
static bool bios_icons_loaded;

static void load_bios_icons(void) {
    bios_icons_loaded = false;
    memset(bios_icons, 0, sizeof(bios_icons));
    bool locked = false;
    for(unsigned attempt = 0; attempt < 64; ++attempt) {
        if(syscall_font_lock() == 0) {
            locked = true;
            break;
        }
    }
    if(!locked)
        return;

    bool any_nonzero = false;
    for(unsigned i = 0; i < TARGET_ICON_SHAPES; ++i) {
        const uint8_t *raw = bfont_find_icon((bfont_vmu_icon_t)(BFONT_ICON_VMUICON + i));
        if(!raw)
            continue;
        /* BIOS VMU icons are already stored upright (32x32 MSB-first, top-to-bottom).
           KOS's biosfont.h docstring claiming they are flipped both vertically and
           horizontally does not match real Dreamcast BIOS ROM data. */
        memcpy(bios_icons[i], raw, TARGET_ICON_MONO_BYTES);
        for(unsigned byte = 0; byte < TARGET_ICON_MONO_BYTES; ++byte) {
            if(bios_icons[i][byte]) {
                any_nonzero = true;
                break;
            }
        }
    }
    syscall_font_unlock();
    bios_icons_loaded = any_nonzero;
}

const uint8_t *target_bios_icon(unsigned shape) {
    if(!bios_icons_loaded || shape >= TARGET_ICON_SHAPES)
        return NULL;
    return bios_icons[shape];
}

static void target_changed(maple_device_t *device, void *user_data) {
    (void)user_data;
    if(device->unit == 0) {
        for(unsigned slot = 0; slot < SLOT_COUNT; ++slot)
            ++generations[device->port][slot];
    } else if(device->unit <= SLOT_COUNT) {
        ++generations[device->port][device->unit - 1];
    }
}

void target_init(void) {
    load_bios_icons();
    irq_mask_t irq = arch_irq_disable();
    maple_attach_callback(MAPLE_FUNC_CONTROLLER | MAPLE_FUNC_MEMCARD, target_changed, NULL);
    maple_detach_callback(MAPLE_FUNC_CONTROLLER | MAPLE_FUNC_MEMCARD, target_changed, NULL);
    arch_irq_restore(irq);
}

unsigned target_generation(unsigned port, unsigned slot) {
    if(port >= MAPLE_PORT_COUNT || slot < 1 || slot > SLOT_COUNT)
        return 0;
    return generations[port][slot - 1];
}

static enum target_presence get_target(unsigned port, unsigned slot,
                                       struct mounted_vmu *target) {
    if(port >= MAPLE_PORT_COUNT || slot < 1 || slot > SLOT_COUNT)
        return TARGET_NO_CONTROLLER;

    irq_mask_t irq = arch_irq_disable();
    maple_device_t *controller = maple_enum_dev(port, 0);
    maple_device_t *device = maple_enum_dev(port, slot);
    enum target_presence presence = TARGET_NO_CONTROLLER;
    if(controller && (controller->info.functions & MAPLE_FUNC_CONTROLLER)) {
        presence = TARGET_NO_VMU;
        const uint32_t required = MAPLE_FUNC_MEMCARD | MAPLE_FUNC_LCD | MAPLE_FUNC_CLOCK;
        if(device && (device->info.functions & required) == required) {
            *target = (struct mounted_vmu){port, slot, target_generation(port, slot), device};
            presence = TARGET_READY;
        }
    }
    arch_irq_restore(irq);
    return presence;
}

uint8_t target_slot_mask(void) {
    irq_mask_t irq = arch_irq_disable();
    uint8_t mask = 0;
    for(unsigned port = 0; port < MAPLE_PORT_COUNT; ++port) {
        for(unsigned slot = 1; slot <= SLOT_COUNT; ++slot) {
            struct mounted_vmu target;
            if(get_target(port, slot, &target) == TARGET_READY)
                mask |= 1u << (port * SLOT_COUNT + slot - 1);
        }
    }
    arch_irq_restore(irq);
    return mask;
}

static bool still_mounted(const struct mounted_vmu *target) {
    struct mounted_vmu current;
    return get_target(target->port, target->slot, &current) == TARGET_READY &&
           current.generation == target->generation && current.device == target->device;
}

static bool read_block(const struct mounted_vmu *target, unsigned block, void *data) {
    return still_mounted(target) && vmu_block_read(target->device, block, data) == MAPLE_EOK &&
           still_mounted(target);
}

static bool write_verified(const struct mounted_vmu *target, unsigned block, const void *data) {
    if(!still_mounted(target) || vmu_block_write(target->device, block, data) != MAPLE_EOK)
        return false;

    uint8_t check[VMU_BLOCK_SIZE];
    /* A short read must not accidentally compare equal to the expected block. */
    for(size_t i = 0; i < sizeof(check); ++i)
        check[i] = (uint8_t)~((const uint8_t *)data)[i];
    return read_block(target, block, check) && memcmp(check, data, sizeof(check)) == 0;
}

static const char *read_directory(const struct mounted_vmu *target, struct filesystem *fs) {
    if(!read_block(target, ROOT_BLOCK, &fs->root))
        return "Could not read the VMU root block.";

    const vmu_root_t *root = &fs->root;
    for(size_t i = 0; i < sizeof(root->magic); ++i) {
        if(root->magic[i] != 0x55)
            return "VMU is unformatted or has an invalid root block.";
    }

    /* The directory descends from dir_loc. All metadata must be out of the user
       area, and the directory, FAT and root blocks must be disjoint. */
    if(root->blk_cnt < 2 || root->blk_cnt >= ROOT_BLOCK ||
       root->fat_size != 1 || root->fat_loc < root->blk_cnt || root->fat_loc >= ROOT_BLOCK ||
       root->dir_size == 0 || root->dir_loc >= ROOT_BLOCK || root->dir_loc < root->blk_cnt ||
       root->dir_size > root->dir_loc - root->blk_cnt + 1)
        return "Unsupported or invalid VMU filesystem layout.";

    unsigned dir_first = root->dir_loc + 1 - root->dir_size;
    if(root->fat_loc >= dir_first && root->fat_loc <= root->dir_loc)
        return "VMU directory overlaps the FAT.";

    fs->directory = calloc(root->dir_size, VMU_BLOCK_SIZE);
    if(!fs->directory)
        return "Out of memory reading the VMU directory.";

    for(unsigned i = 0; i < root->dir_size; ++i) {
        if(!read_block(target, root->dir_loc - i, fs->directory + i * ENTRIES_PER_BLOCK))
            return "Could not read the VMU directory.";
    }
    return NULL;
}

static void display_text(char *out, const void *source, size_t width) {
    const uint8_t *bytes = source;
    size_t end = 0;
    while(end < width && bytes[end]) {
        out[end] = bytes[end] >= 0x20 && bytes[end] <= 0x7e ? (char)bytes[end] : '?';
        ++end;
    }
    while(end && out[end - 1] == ' ')
        --end;
    out[end] = '\0';
}

static bool collect_owners(const struct filesystem *fs, int *owner);
static unsigned file_block(const struct filesystem *fs, const vmu_dir_t *entry, unsigned offset);
static uint16_t artwork_word(const uint8_t *bytes);

static uint32_t read_le32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static bool is_icondata_entry(const vmu_dir_t *entry) {
    return entry->filetype == VMU_FILE_DATA &&
           !memcmp(entry->filename, "ICONDATA_VMS", VMU_FILENAME_SIZE);
}

static void appearance_from_root(const vmu_root_t *root, struct target_appearance *out) {
    *out = (struct target_appearance){
        .use_custom_color = root->use_custom != 0,
        .red = root->custom_color[2],
        .green = root->custom_color[1],
        .blue = root->custom_color[0],
        .alpha = root->custom_color[3],
        .icon_shape = root->icon_shape < TARGET_ICON_SHAPES ? (uint8_t)root->icon_shape : 0,
    };
}

static bool parse_icondata(const struct mounted_vmu *target, const struct filesystem *fs,
                           const vmu_dir_t *entry, char description[17],
                           bool *has_mono, uint8_t mono[TARGET_ICON_MONO_BYTES],
                           bool *has_color, uint16_t palette[16],
                           uint8_t pixels[TARGET_ICON_COLOR_PIXELS]) {
    if(description)
        description[0] = '\0';
    if(has_mono)
        *has_mono = false;
    if(has_color)
        *has_color = false;
    if(!entry->filesize)
        return false;

    uint8_t first[VMU_BLOCK_SIZE] = {0};
    unsigned block = entry->firstblk;
    if(!read_block(target, block, first))
        return false;
    if(description)
        display_text(description, first, 16);

    size_t file_bytes = (size_t)entry->filesize * VMU_BLOCK_SIZE;
    size_t max_bytes = (size_t)ICONDATA_MAX_BLOCKS * VMU_BLOCK_SIZE;
    uint32_t mono_offset = read_le32(first + 16);
    uint32_t color_offset = read_le32(first + 20);
    bool want_mono = mono && mono_offset >= ICONDATA_HEADER_BYTES &&
                     mono_offset <= file_bytes &&
                     file_bytes - mono_offset >= TARGET_ICON_MONO_BYTES &&
                     mono_offset <= max_bytes - TARGET_ICON_MONO_BYTES;
    bool want_color = palette && pixels && color_offset >= ICONDATA_HEADER_BYTES &&
                      color_offset <= file_bytes &&
                      file_bytes - color_offset >= 32 + TARGET_ICON_COLOR_PIXELS &&
                      color_offset <= max_bytes - (32 + TARGET_ICON_COLOR_PIXELS);
    if(!want_mono && !want_color)
        return true;

    size_t needed = ICONDATA_HEADER_BYTES;
    if(want_mono && (size_t)mono_offset + TARGET_ICON_MONO_BYTES > needed)
        needed = (size_t)mono_offset + TARGET_ICON_MONO_BYTES;
    if(want_color && (size_t)color_offset + 32 + TARGET_ICON_COLOR_PIXELS > needed)
        needed = (size_t)color_offset + 32 + TARGET_ICON_COLOR_PIXELS;

    size_t blocks = (needed + VMU_BLOCK_SIZE - 1) / VMU_BLOCK_SIZE;
    uint8_t *buffer = calloc(blocks, VMU_BLOCK_SIZE);
    if(!buffer)
        return false;
    memcpy(buffer, first, VMU_BLOCK_SIZE);
    for(size_t i = 1; i < blocks; ++i) {
        block = fs->fat[block];
        if(!read_block(target, block, buffer + i * VMU_BLOCK_SIZE)) {
            free(buffer);
            return false;
        }
    }
    if(want_mono) {
        memcpy(mono, buffer + mono_offset, TARGET_ICON_MONO_BYTES);
        if(has_mono)
            *has_mono = true;
    }
    if(want_color) {
        for(unsigned i = 0; i < 16; ++i)
            palette[i] = artwork_word(buffer + color_offset + i * 2);
        memcpy(pixels, buffer + color_offset + 32, TARGET_ICON_COLOR_PIXELS);
        if(has_color)
            *has_color = true;
    }
    free(buffer);
    return true;
}

static void scan_game_icon(const struct mounted_vmu *target, const struct filesystem *fs,
                           const vmu_dir_t *entry, struct target_info *out) {
    unsigned hdr_off = entry->hdroff;
    if(hdr_off >= entry->filesize)
        return;
    unsigned block = file_block(fs, entry, hdr_off);
    uint8_t header_block[VMU_BLOCK_SIZE] = {0};
    if(!read_block(target, block, header_block))
        return;
    vmu_hdr_t header;
    memcpy(&header, header_block, sizeof(header));
    display_text(out->title, header.desc_short, sizeof(header.desc_short));
    if(header.icon_cnt == 0 || header.icon_cnt > 3)
        return;
    size_t available = (size_t)(entry->filesize - hdr_off) * VMU_BLOCK_SIZE;
    size_t icon_end = sizeof(header) + (size_t)header.icon_cnt * TARGET_ICON_COLOR_PIXELS;
    if(icon_end > available)
        return;

    size_t blocks = (icon_end + VMU_BLOCK_SIZE - 1) / VMU_BLOCK_SIZE;
    uint8_t buffer[4 * VMU_BLOCK_SIZE];
    if(blocks > 4)
        return;
    memcpy(buffer, header_block, VMU_BLOCK_SIZE);
    for(size_t i = 1; i < blocks; ++i) {
        block = fs->fat[block];
        if(!read_block(target, block, buffer + i * VMU_BLOCK_SIZE))
            return;
    }
    out->game_icon_count = (uint8_t)header.icon_cnt;
    out->game_icon_anim_speed = header.icon_anim_speed;
    memcpy(out->game_icon_palette, header.icon_pal, sizeof(out->game_icon_palette));
    for(unsigned i = 0; i < header.icon_cnt; ++i)
        memcpy(out->game_icon_pixels[i],
               buffer + sizeof(header) + (size_t)i * TARGET_ICON_COLOR_PIXELS,
               TARGET_ICON_COLOR_PIXELS);
}

static unsigned free_blocks(const struct filesystem *fs) {
    unsigned count = 0;
    for(unsigned block = 0; block < fs->root.blk_cnt; ++block)
        if(fs->fat[block] == VMU_FAT_UNALLOCATED)
            ++count;
    return count;
}

void target_scan(unsigned port, unsigned slot, struct target_info *out) {
    struct mounted_vmu target;
    *out = (struct target_info){.presence = get_target(port, slot, &target)};
    out->generation = out->presence == TARGET_READY ? target.generation : target_generation(port, slot);
    if(out->presence != TARGET_READY || vmufs_mutex_lock() != 0)
        return;

    struct filesystem fs = {0};
    if(!read_directory(&target, &fs)) {
        appearance_from_root(&fs.root, &out->appearance);
        int owner[ROOT_BLOCK + 1];
        if(read_block(&target, fs.root.fat_loc, fs.fat) && collect_owners(&fs, owner)) {
            out->total_blocks = fs.root.blk_cnt;
            out->free_blocks = free_blocks(&fs);
            out->capacity_known = true;
        }
        unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
        bool found_game = false;
        for(unsigned i = 0; i < entries; ++i) {
            const vmu_dir_t *entry = &fs.directory[i];
            if(!found_game && entry->filetype == VMU_FILE_GAME) {
                found_game = true;
                display_text(out->game, entry->filename, sizeof(entry->filename));
                if(out->capacity_known) {
                    scan_game_icon(&target, &fs, entry, out);
                } else {
                    uint8_t header[VMU_BLOCK_SIZE] = {0};
                    /* Standalone games begin at block zero. Their VMS header is the next block. */
                    if(entry->firstblk == 0 && entry->filesize >= 2 && read_block(&target, 1, header))
                        display_text(out->title, header, sizeof(out->title) - 1);
                }
            }
            if(out->capacity_known && !out->has_icondata && is_icondata_entry(entry)) {
                out->has_icondata = true;
                parse_icondata(&target, &fs, entry, NULL,
                               &out->has_custom_mono_icon, out->custom_mono_icon,
                               &out->has_custom_color_icon, out->custom_color_palette,
                               out->custom_color_pixels);
            }
        }
        out->readable = out->capacity_known && still_mounted(&target);
    }
    free(fs.directory);
    vmufs_mutex_unlock();

    if(!still_mounted(&target)) {
        *out = (struct target_info){.presence = get_target(port, slot, &target)};
        out->generation = out->presence == TARGET_READY ? target.generation : target_generation(port, slot);
    }
}

/* Validate every live chain before treating any block as safe to overwrite.
   An allocated block without a directory owner is still unavailable. */
static bool collect_owners(const struct filesystem *fs, int *owner) {
    for(unsigned block = 0; block < fs->root.blk_cnt; ++block)
        owner[block] = -1;

    unsigned entries = fs->root.dir_size * ENTRIES_PER_BLOCK;
    for(unsigned i = 0; i < entries; ++i) {
        const vmu_dir_t *entry = &fs->directory[i];
        if(!entry->filetype)
            continue;
        if(entry->filesize == 0 || entry->filesize > fs->root.blk_cnt)
            return false;
        unsigned block = entry->firstblk;
        for(unsigned j = 0; j < entry->filesize; ++j) {
            if(block >= fs->root.blk_cnt || owner[block] != -1)
                return false;
            owner[block] = i;
            block = fs->fat[block];
        }
        if(block != VMU_FAT_LAST_IN_FILE)
            return false;
    }
    return true;
}

/* The caller holds the VMU filesystem mutex. The captured generation ensures
   the card cannot be exchanged between selecting a slot and opening it. */
static const char *load_filesystem(unsigned port, unsigned slot, unsigned expected_generation,
                                  struct mounted_vmu *target, struct filesystem *fs, int *owner) {
    enum target_presence presence = get_target(port, slot, target);
    if(presence == TARGET_NO_CONTROLLER)
        return "No controller on that port.";
    if(presence == TARGET_NO_VMU)
        return "No VMU in that slot.";
    if(target->generation != expected_generation)
        return "The VMU changed during the request. Retry with the current card.";

    const char *error = read_directory(target, fs);
    if(error)
        return error;
    if(!read_block(target, fs->root.fat_loc, fs->fat))
        return "Could not read the VMU FAT.";
    if(!collect_owners(fs, owner))
        return "VMU has an inconsistent FAT or directory.";
    return NULL;
}

static bool is_vms_file(const vmu_dir_t *entry) {
    return entry->filetype == VMU_FILE_GAME || entry->filetype == VMU_FILE_DATA;
}

static void directory_name(const vmu_dir_t *entry, char name[VMU_FILENAME_SIZE + 1]) {
    memcpy(name, entry->filename, VMU_FILENAME_SIZE);
    name[VMU_FILENAME_SIZE] = '\0';
    size_t length = strlen(name);
    while(length && name[length - 1] == ' ')
        name[--length] = '\0';
}

static bool finish_read(const struct mounted_vmu *target, struct filesystem *fs,
                        const char *error, char *message, size_t message_size) {
    free(fs->directory);
    if(target->device && !still_mounted(target))
        error = "VMU disconnected during the read.";
    vmufs_mutex_unlock();
    if(error) {
        snprintf(message, message_size, "%s", error);
        return false;
    }
    snprintf(message, message_size, "%c%u: VMU read complete.", 'A' + target->port, target->slot);
    return true;
}

bool target_list_files(unsigned port, unsigned slot, unsigned expected_generation,
                       uint8_t *out, size_t capacity, size_t *size,
                       char *message, size_t message_size) {
    *size = 0;
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);

    size_t written = 0;
    unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
    for(unsigned i = 0; i < entries; ++i) {
        const vmu_dir_t *entry = &fs.directory[i];
        if(!is_vms_file(entry))
            continue;
        if(capacity - written < TARGET_LIST_ENTRY_SIZE)
            return finish_read(&target, &fs, "VMU directory is too large.", message, message_size);

        uint8_t *wire = out + written;
        wire[0] = entry->filetype;
        memcpy(wire + 1, entry->filename, VMU_FILENAME_SIZE);
        wire[1 + VMU_FILENAME_SIZE] = entry->filesize >> 8;
        wire[2 + VMU_FILENAME_SIZE] = entry->filesize & 0xff;
        written += TARGET_LIST_ENTRY_SIZE;
    }

    if(!finish_read(&target, &fs, NULL, message, message_size))
        return false;
    *size = written;
    return true;
}

static const char *read_payload(const struct mounted_vmu *target, const struct filesystem *fs,
                                const vmu_dir_t *entry, uint8_t *image) {
    unsigned block = entry->firstblk;
    memset(image, 0, (size_t)entry->filesize * VMU_BLOCK_SIZE);
    for(unsigned i = 0; i < entry->filesize; ++i) {
        if(!read_block(target, block, image + (size_t)i * VMU_BLOCK_SIZE))
            return "Could not read the source file.";
        block = fs->fat[block];
    }
    return NULL;
}

bool target_read_file(unsigned port, unsigned slot, unsigned expected_generation, const char *name,
                      uint8_t image[TARGET_FILE_MAX], size_t *size, uint8_t filename[12],
                      char *message, size_t message_size) {
    *size = 0;
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);

    const vmu_dir_t *match = NULL;
    unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
    for(unsigned i = 0; i < entries; ++i) {
        const vmu_dir_t *entry = &fs.directory[i];
        if(!is_vms_file(entry))
            continue;
        char candidate[VMU_FILENAME_SIZE + 1];
        directory_name(entry, candidate);
        if(*name ? strcmp(name, candidate) != 0 : entry->filetype != VMU_FILE_GAME)
            continue;
        if(match)
            return finish_read(&target, &fs, "The VMU has multiple matching files.", message, message_size);
        match = entry;
    }
    if(!match) {
        error = *name ? "File not found on the VMU." : "No game is installed on the VMU.";
        return finish_read(&target, &fs, error, message, message_size);
    }

    size_t length = (size_t)match->filesize * VMU_BLOCK_SIZE;
    /* load_filesystem validated the complete chain, including its terminator. */
    if(read_payload(&target, &fs, match, image))
        return finish_read(&target, &fs, "Could not read a VMU file block.", message, message_size);
    memcpy(filename, match->filename, VMU_FILENAME_SIZE);

    if(!finish_read(&target, &fs, NULL, message, message_size))
        return false;
    *size = length;
    return true;
}

static bool valid_filename(const char *name) {
    size_t length = strlen(name);
    if(!length || length > VMU_FILENAME_SIZE || name[length - 1] == ' ' ||
       !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    return strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.- ") == length;
}

/* Install preparation also runs against an in-memory destination during batch
   preflight, using the same allocation rules as the actual write. */
struct install_plan {
    int index, existing;
    unsigned blocks;
    uint16_t chain[ROOT_BLOCK + 1];
    bool retire_old_data;
};

static const char data_conflict[] = "VMU already has that data file. Replacement required.";
static const char game_conflict[] = "VMU already has a game. Replacement required.";

static const char *prepare_install(const struct filesystem *fs, const int *owner,
                                   const vmu_dir_t *metadata, bool replace,
                                   struct install_plan *plan) {
    char name[VMU_FILENAME_SIZE + 1];
    directory_name(metadata, name);
    bool data = metadata->filetype == VMU_FILE_DATA;
    unsigned blocks = metadata->filesize;
    if(!blocks || (!data && (blocks < 2 || blocks > GAME_MAX_BLOCKS)))
        return "Invalid VMU file size.";
    if(blocks > fs->root.blk_cnt)
        return "File exceeds the VMU user area.";

    int existing = -1, empty = -1;
    unsigned entries = fs->root.dir_size * ENTRIES_PER_BLOCK;
    for(unsigned i = 0; i < entries; ++i) {
        const vmu_dir_t *entry = &fs->directory[i];
        if(!entry->filetype) {
            if(empty < 0)
                empty = i;
            continue;
        }

        char candidate[VMU_FILENAME_SIZE + 1];
        directory_name(entry, candidate);
        bool matching_name = strcasecmp(candidate, name) == 0;
        bool replaceable = data ? entry->filetype == VMU_FILE_DATA && !strcmp(candidate, name)
                                : entry->filetype == VMU_FILE_GAME;
        if(replaceable) {
            if(existing >= 0)
                return "VMU contains multiple matching entries.";
            existing = i;
        } else if(matching_name)
            return "Another VMU file already uses that name.";
    }
    if(existing >= 0 && !replace)
        return data ? data_conflict : game_conflict;

    int index = existing >= 0 ? existing : empty;
    if(index < 0)
        return "VMU directory is full.";

    *plan = (struct install_plan){.index = index, .existing = existing, .blocks = blocks};
    if(data) {
        /* Allocate from the high end. If possible keep the previous file intact
           until the new payload and directory entry have been published. */
        unsigned found = 0;
        for(unsigned block = fs->root.blk_cnt; block-- && found < blocks;)
            if(fs->fat[block] == VMU_FAT_UNALLOCATED)
                plan->chain[found++] = block;
        plan->retire_old_data = existing >= 0 && found == blocks;
        if(existing >= 0) {
            for(unsigned block = fs->root.blk_cnt; block-- && found < blocks;)
                if(owner[block] == existing)
                    plan->chain[found++] = block;
        }
        if(found != blocks)
            return "VMU does not have enough free space for the data file.";
    } else {
        /* Games need block zero and consecutive blocks. */
        for(unsigned block = 0; block < blocks; ++block) {
            bool reclaimable = existing >= 0 && owner[block] == existing;
            if(!reclaimable && fs->fat[block] != VMU_FAT_UNALLOCATED)
                return "VMU needs contiguous free space from block 0. Back up and move data files.";
            plan->chain[block] = block;
        }
    }
    return NULL;
}

static void free_chain(struct filesystem *fs, const int *owner, int index) {
    for(unsigned block = 0; block < fs->root.blk_cnt; ++block)
        if(owner[block] == index)
            fs->fat[block] = VMU_FAT_UNALLOCATED;
}

static void stage_install(struct filesystem *fs, const int *owner,
                          const vmu_dir_t *metadata, const struct install_plan *plan) {
    if(plan->existing >= 0 && !plan->retire_old_data)
        free_chain(fs, owner, plan->existing);
    for(unsigned i = 0; i < plan->blocks; ++i)
        fs->fat[plan->chain[i]] = i + 1 < plan->blocks ? plan->chain[i + 1] : VMU_FAT_LAST_IN_FILE;

    vmu_dir_t *entry = &fs->directory[plan->index];
    *entry = *metadata;
    entry->firstblk = plan->chain[0];
    entry->dirty = 0;
}

static const char *commit_install(const struct mounted_vmu *target, struct filesystem *fs,
                                  const int *owner, const vmu_dir_t *metadata,
                                  const struct install_plan *plan, const uint8_t *image,
                                  bool *write_started) {
    uint16_t old_fat[ROOT_BLOCK + 1];
    memcpy(old_fat, fs->fat, sizeof(old_fat));
    stage_install(fs, owner, metadata, plan);

    /* Verify payload before publishing metadata. A replacement can reuse
       some of its existing blocks if a new chain is unavailable. */
    for(unsigned remaining = plan->blocks; remaining; --remaining) {
        unsigned i = remaining - 1;
        *write_started = true;
        if(!write_verified(target, plan->chain[i], image + i * VMU_BLOCK_SIZE))
            return "File block write or verification failed. Check the VMU before ejecting.";
    }
    if(memcmp(old_fat, fs->fat, sizeof(old_fat)) &&
       !write_verified(target, fs->root.fat_loc, fs->fat))
        return "VMU FAT write or verification failed. Check the VMU before ejecting.";

    unsigned group = plan->index / ENTRIES_PER_BLOCK;
    if(!write_verified(target, fs->root.dir_loc - group,
                       fs->directory + group * ENTRIES_PER_BLOCK))
        return "VMU directory write or verification failed. Check the VMU before ejecting.";

    if(plan->retire_old_data) {
        free_chain(fs, owner, plan->existing);
        if(!write_verified(target, fs->root.fat_loc, fs->fat))
            return "Data file installed, but cleanup of its old FAT chain failed.";
    }
    return NULL;
}

static void bump_generation(unsigned port, unsigned slot) {
    irq_mask_t irq = arch_irq_disable();
    ++generations[port][slot - 1];
    arch_irq_restore(irq);
}

bool target_install(unsigned port, unsigned slot, unsigned expected_generation, const char *name,
                    const uint8_t *image, size_t size, bool replace, bool data,
                    char *message, size_t message_size) {
    size_t minimum = data ? VMU_BLOCK_SIZE : 2 * VMU_BLOCK_SIZE;
    size_t maximum = data ? TARGET_FILE_MAX : GAME_MAX_BLOCKS * VMU_BLOCK_SIZE;
    if(!valid_filename(name) || size % VMU_BLOCK_SIZE || size < minimum || size > maximum) {
        snprintf(message, message_size, "Invalid VMU filename or VMS length.");
        return false;
    }

    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    bool write_started = false;
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        goto done;

    vmu_dir_t metadata = {0};
    metadata.filetype = data ? VMU_FILE_DATA : VMU_FILE_GAME;
    memcpy(metadata.filename, name, strlen(name));
    metadata.filesize = size / VMU_BLOCK_SIZE;
    metadata.hdroff = data ? 0 : 1;
    vmufs_dir_fill_time(&metadata);

    struct install_plan plan;
    error = prepare_install(&fs, owner, &metadata, replace, &plan);
    if(error == data_conflict)
        error = "VMU already has that data file. Use --replace to overwrite it.";
    else if(error == game_conflict)
        error = "VMU already has a game. Use --replace to overwrite it.";
    if(!error)
        error = commit_install(&target, &fs, owner, &metadata, &plan, image, &write_started);

done:
    free(fs.directory);
    if(target.device && !still_mounted(&target))
        error = write_started ? "VMU disconnected during the write. Check the card before use."
                              : "VMU disconnected before the write.";
    if(write_started)
        bump_generation(port, slot);
    vmufs_mutex_unlock();

    if(error) {
        snprintf(message, message_size, "%c%u: %s", 'A' + port, slot, error);
        return false;
    }
    snprintf(message, message_size, "%c%u: installed %s (%u blocks).",
             'A' + port, slot, name, (unsigned)(size / VMU_BLOCK_SIZE));
    return true;
}

static unsigned from_bcd(uint8_t value) {
    return 10 * (value >> 4) + (value & 15);
}

static void display_timestamp(char out[20], const vmu_timestamp_t *timestamp) {
    const uint8_t *bytes = (const uint8_t *)timestamp;
    for(unsigned i = 0; i < 7; ++i) {
        if((bytes[i] >> 4) > 9 || (bytes[i] & 15) > 9) {
            snprintf(out, 20, "Unknown");
            return;
        }
    }
    unsigned month = from_bcd(timestamp->month), day = from_bcd(timestamp->day);
    unsigned hour = from_bcd(timestamp->hour), minute = from_bcd(timestamp->min);
    unsigned second = from_bcd(timestamp->sec);
    if(month == 0 || month > 12 || day == 0 || day > 31 || hour > 23 || minute > 59 || second > 59) {
        snprintf(out, 20, "Unknown");
        return;
    }
    snprintf(out, 20, "%02x%02x-%02x-%02x %02x:%02x:%02x", timestamp->cent, timestamp->year,
             timestamp->month, timestamp->day, timestamp->hour, timestamp->min, timestamp->sec);
}

static void fill_target_file(struct target_file *file, const vmu_dir_t *entry, unsigned index) {
    memset(file, 0, sizeof(*file));
    memcpy(file->name, entry->filename, sizeof(file->name));
    display_text(file->display_name, entry->filename, sizeof(entry->filename));
    file->type = entry->filetype;
    file->protected_file = entry->copyprotect != VMU_FILE_COPYABLE;
    file->blocks = entry->filesize;
    file->directory_index = index;
    display_timestamp(file->modified, &entry->timestamp);
}

static void read_file_icon(const struct mounted_vmu *target, const struct filesystem *fs,
                           const vmu_dir_t *entry, struct target_file_icon *out) {
    memset(out, 0, sizeof(*out));
    if(is_icondata_entry(entry)) {
        bool has_mono = false, has_color = false;
        uint8_t mono[TARGET_ICON_MONO_BYTES];
        if(!parse_icondata(target, fs, entry, NULL, &has_mono, mono,
                           &has_color, out->palette, out->pixels))
            return;
        if(has_color) {
            out->valid = true;
            return;
        }
        if(has_mono) {
            memset(out->palette, 0, sizeof(out->palette));
            out->palette[0] = 0x0000;
            out->palette[1] = 0xFDEF;
            for(unsigned y = 0; y < 32; ++y) {
                for(unsigned x = 0; x < 32; x += 2) {
                    uint8_t left = (mono[y * 4 + (x >> 3)] & (0x80u >> (x & 7))) ? 1u : 0u;
                    uint8_t right = (mono[y * 4 + ((x + 1) >> 3)] & (0x80u >> ((x + 1) & 7))) ? 1u : 0u;
                    out->pixels[y * 16 + (x >> 1)] = (uint8_t)((left << 4) | right);
                }
            }
            out->valid = true;
        }
        return;
    }

    if(!is_vms_file(entry) || entry->hdroff >= entry->filesize)
        return;
    size_t available = (size_t)(entry->filesize - entry->hdroff) * VMU_BLOCK_SIZE;
    if(available < sizeof(vmu_hdr_t) + TARGET_ICON_COLOR_PIXELS)
        return;

    uint8_t header_block[VMU_BLOCK_SIZE] = {0};
    unsigned block = file_block(fs, entry, entry->hdroff);
    if(!read_block(target, block, header_block))
        return;
    vmu_hdr_t header;
    memcpy(&header, header_block, sizeof(header));
    if(header.icon_cnt == 0 || header.icon_cnt > 3 ||
       sizeof(header) + (size_t)header.icon_cnt * TARGET_ICON_COLOR_PIXELS > available)
        return;

    uint8_t next_block[VMU_BLOCK_SIZE] = {0};
    unsigned next = fs->fat[block];
    if(!read_block(target, next, next_block))
        return;

    memcpy(out->palette, header.icon_pal, sizeof(out->palette));
    size_t first_part = VMU_BLOCK_SIZE - sizeof(header);
    memcpy(out->pixels, header_block + sizeof(header), first_part);
    memcpy(out->pixels + first_part, next_block, TARGET_ICON_COLOR_PIXELS - first_part);
    out->valid = true;
}

bool target_catalog_read(unsigned port, unsigned slot, unsigned expected_generation,
                         struct target_catalog *out, bool include_icons,
                         char *message, size_t message_size) {
    memset(out, 0, sizeof(*out));
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);

    out->generation = target.generation;
    out->total_blocks = fs.root.blk_cnt;
    out->free_blocks = free_blocks(&fs);
    unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
    for(unsigned i = 0; i < entries; ++i) {
        const vmu_dir_t *entry = &fs.directory[i];
        if(!entry->filetype)
            continue;
        /* collect_owners established that each live entry owns at least one
           distinct user block, so all live entries fit in the catalog. */
        size_t idx = out->count++;
        fill_target_file(&out->files[idx], entry, i);
        if(include_icons)
            read_file_icon(&target, &fs, entry, &out->icons[idx]);
    }
    return finish_read(&target, &fs, NULL, message, message_size);
}

static const vmu_dir_t *selected_entry(const struct filesystem *fs, const struct target_file *file) {
    if(file->directory_index >= fs->root.dir_size * ENTRIES_PER_BLOCK)
        return NULL;
    const vmu_dir_t *entry = &fs->directory[file->directory_index];
    if(!entry->filetype || entry->filetype != file->type || entry->filesize != file->blocks ||
       (entry->copyprotect != VMU_FILE_COPYABLE) != file->protected_file ||
       memcmp(entry->filename, file->name, sizeof(file->name)))
        return NULL;
    return entry;
}

static unsigned file_block(const struct filesystem *fs, const vmu_dir_t *entry, unsigned offset) {
    unsigned block = entry->firstblk;
    for(unsigned i = 0; i < offset; ++i)
        block = fs->fat[block];
    return block;
}

static uint32_t artwork_color(uint16_t argb4444) {
    uint32_t a = ((argb4444 >> 12) & 15) * 17u;
    uint32_t r = ((argb4444 >> 8) & 15) * 17u;
    uint32_t g = ((argb4444 >> 4) & 15) * 17u;
    uint32_t b = (argb4444 & 15) * 17u;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

enum {
    ICON_BYTES = 32 * 32 / 2,
    EYECATCH_PIXELS = 72 * 56,
};

static int eyecatch_bytes(uint16_t type) {
    switch(type) {
        case VMUPKG_EC_NONE: return 0;
        case VMUPKG_EC_16BIT: return EYECATCH_PIXELS * 2;
        case VMUPKG_EC_256COL: return 256 * 2 + EYECATCH_PIXELS;
        case VMUPKG_EC_16COL: return 16 * 2 + EYECATCH_PIXELS / 2;
        default: return -1;
    }
}

static uint16_t artwork_word(const uint8_t *bytes) {
    return bytes[0] | (uint16_t)bytes[1] << 8;
}

static void decode_4bpp(uint32_t *out, const uint8_t *pixels, size_t count,
                         const uint16_t *palette) {
    for(size_t i = 0; i < count; ++i) {
        out[i * 2] = artwork_color(palette[pixels[i] >> 4]);
        out[i * 2 + 1] = artwork_color(palette[pixels[i] & 15]);
    }
}

static void decode_eyecatch(uint32_t *out, const uint8_t *data, uint16_t type) {
    switch(type) {
        case VMUPKG_EC_16BIT:
            for(size_t i = 0; i < EYECATCH_PIXELS; ++i)
                out[i] = artwork_color(artwork_word(data + i * 2));
            break;
        case VMUPKG_EC_256COL:
            for(size_t i = 0; i < EYECATCH_PIXELS; ++i)
                out[i] = artwork_color(artwork_word(data + data[512 + i] * 2));
            break;
        case VMUPKG_EC_16COL: {
            uint16_t palette[16];
            for(size_t i = 0; i < 16; ++i)
                palette[i] = artwork_word(data + i * 2);
            decode_4bpp(out, data + 32, EYECATCH_PIXELS / 2, palette);
            break;
        }
    }
}

bool target_details_read(unsigned port, unsigned slot, unsigned expected_generation,
                         const struct target_file *file, struct target_file_details *out,
                         char *message, size_t message_size) {
    memset(out, 0, sizeof(*out));
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);
    const vmu_dir_t *entry = selected_entry(&fs, file);
    if(!entry)
        return finish_read(&target, &fs, "The file changed since opening this VMU.", message, message_size);

    out->header_offset = entry->hdroff;
    if(is_icondata_entry(entry)) {
        bool has_mono = false, has_color = false;
        uint8_t mono[TARGET_ICON_MONO_BYTES];
        uint16_t palette[16];
        uint8_t pixels[TARGET_ICON_COLOR_PIXELS];
        char desc[17] = {0};
        if(!parse_icondata(&target, &fs, entry, desc,
                           &has_mono, mono, &has_color, palette, pixels))
            return finish_read(&target, &fs, "Could not read ICONDATA_VMS.", message, message_size);
        if(has_color || has_mono) {
            snprintf(out->short_description, sizeof(out->short_description), "%s", desc);
            snprintf(out->long_description, sizeof(out->long_description),
                     "Custom VMU icon (ICONDATA_VMS)");
            snprintf(out->application, sizeof(out->application), "Dreamcast BIOS");
            out->icon_count = 1;
            if(has_color) {
                memcpy(out->icon_palette, palette, sizeof(out->icon_palette));
                decode_4bpp(out->icon[0], pixels, ICON_BYTES, palette);
            } else {
                out->icon_palette[0] = 0x0000;
                out->icon_palette[1] = 0xFFFF;
                for(unsigned y = 0; y < 32; ++y)
                    for(unsigned x = 0; x < 32; ++x)
                        out->icon[0][y * 32 + x] =
                            (mono[y * 4 + (x >> 3)] & (0x80u >> (x & 7))) ? 0xFFE8EEF5u : 0x00000000u;
            }
            out->has_icon = true;
        }
        return finish_read(&target, &fs, NULL, message, message_size);
    }
    /* Some files have no VMS header. */
    if(!is_vms_file(entry) || entry->hdroff >= entry->filesize)
        return finish_read(&target, &fs, NULL, message, message_size);

    uint8_t header_block[VMU_BLOCK_SIZE] = {0};
    unsigned block = file_block(&fs, entry, entry->hdroff);
    if(!read_block(&target, block, header_block))
        return finish_read(&target, &fs, "Could not read the VMS header.", message, message_size);

    vmu_hdr_t header;
    memcpy(&header, header_block, sizeof(header));
    out->has_header = true;
    display_text(out->short_description, header.desc_short, sizeof(header.desc_short));
    display_text(out->long_description, header.desc_long, sizeof(header.desc_long));
    display_text(out->application, header.app_id, sizeof(header.app_id));
    out->icon_count = header.icon_cnt;
    out->icon_anim_speed = header.icon_anim_speed;
    out->eyecatch_type = header.eyecatch_type;
    out->crc = header.crc;
    out->data_length = header.data_len;
    memcpy(out->reserved, header.reserved, sizeof(out->reserved));
    memcpy(out->icon_palette, header.icon_pal, sizeof(out->icon_palette));

    size_t available = (size_t)(entry->filesize - entry->hdroff) * VMU_BLOCK_SIZE;
    size_t icon_end = sizeof(header) + (size_t)header.icon_cnt * ICON_BYTES;
    if(header.icon_cnt > 3 || icon_end > available) {
        out->artwork_truncated = true;
        return finish_read(&target, &fs, NULL, message, message_size);
    }
    int eye_size = eyecatch_bytes(header.eyecatch_type);
    if(eye_size < 0 || (size_t)eye_size > available - icon_end) {
        /* A damaged eyecatch should still allow complete icons to be shown. */
        out->artwork_truncated = true;
        eye_size = 0;
    }

    if(!header.icon_cnt && !eye_size)
        return finish_read(&target, &fs, NULL, message, message_size);

    /* Artwork follows the header and can cross fragmented FAT chains.
       Read only the blocks needed for complete, validated graphics. */
    size_t bytes = icon_end + (size_t)eye_size;
    size_t blocks = (bytes + VMU_BLOCK_SIZE - 1) / VMU_BLOCK_SIZE;
    uint8_t *artwork = calloc(blocks, VMU_BLOCK_SIZE);
    if(!artwork)
        return finish_read(&target, &fs, "Could not allocate VMS artwork.", message, message_size);
    memcpy(artwork, header_block, VMU_BLOCK_SIZE);
    for(size_t i = 1; i < blocks; ++i) {
        block = fs.fat[block];
        if(!read_block(&target, block, artwork + i * VMU_BLOCK_SIZE)) {
            free(artwork);
            return finish_read(&target, &fs, "Could not read the VMS artwork.", message, message_size);
        }
    }
    for(size_t i = 0; i < header.icon_cnt; ++i)
        decode_4bpp(out->icon[i], artwork + sizeof(header) + i * ICON_BYTES,
                    ICON_BYTES, header.icon_pal);
    out->has_icon = header.icon_cnt != 0;
    if(eye_size) {
        decode_eyecatch(out->eyecatch, artwork + icon_end, header.eyecatch_type);
        out->has_eyecatch = true;
    }
    free(artwork);
    return finish_read(&target, &fs, NULL, message, message_size);
}

bool target_read_details_raw(unsigned port, unsigned slot, unsigned expected_generation,
                             const uint8_t name[12], bool by_name,
                             struct target_file *file_out, enum target_details_kind *kind_out,
                             unsigned *header_offset_out, uint8_t *out, size_t capacity,
                             size_t *size_out, char *message, size_t message_size) {
    memset(file_out, 0, sizeof(*file_out));
    *kind_out = TARGET_DETAILS_NONE;
    *header_offset_out = 0;
    *size_out = 0;
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);

    unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
    const vmu_dir_t *match = NULL;
    unsigned match_index = 0;
    if(!by_name) {
        for(unsigned i = 0; i < entries; ++i) {
            const vmu_dir_t *entry = &fs.directory[i];
            if(entry->filetype == VMU_FILE_GAME) {
                match = entry;
                match_index = i;
                break;
            }
        }
    } else {
        for(unsigned i = 0; i < entries; ++i) {
            const vmu_dir_t *entry = &fs.directory[i];
            if(entry->filetype && memcmp(entry->filename, name, VMU_FILENAME_SIZE) == 0) {
                match = entry;
                match_index = i;
                break;
            }
        }
        if(!match) {
            char wanted[VMU_FILENAME_SIZE + 1];
            memcpy(wanted, name, VMU_FILENAME_SIZE);
            wanted[VMU_FILENAME_SIZE] = '\0';
            size_t len = strlen(wanted);
            while(len && wanted[len - 1] == ' ')
                wanted[--len] = '\0';
            for(unsigned i = 0; i < entries; ++i) {
                const vmu_dir_t *entry = &fs.directory[i];
                if(!entry->filetype)
                    continue;
                char candidate[VMU_FILENAME_SIZE + 1];
                directory_name(entry, candidate);
                if(strcmp(wanted, candidate) == 0) {
                    if(match)
                        return finish_read(&target, &fs, "The VMU has multiple matching files.",
                                           message, message_size);
                    match = entry;
                    match_index = i;
                }
            }
        }
    }
    if(!match) {
        error = by_name ? "File not found on the VMU." : "No game is installed on the VMU.";
        return finish_read(&target, &fs, error, message, message_size);
    }

    fill_target_file(file_out, match, match_index);
    *header_offset_out = match->hdroff;

    if(is_icondata_entry(match)) {
        size_t total = (size_t)match->filesize * VMU_BLOCK_SIZE;
        if(total > 8 * VMU_BLOCK_SIZE)
            total = 8 * VMU_BLOCK_SIZE;
        if(total > capacity)
            return finish_read(&target, &fs, "ICONDATA_VMS response too large.", message, message_size);
        unsigned block = match->firstblk;
        size_t blocks = total / VMU_BLOCK_SIZE;
        for(size_t i = 0; i < blocks; ++i) {
            if(!read_block(&target, block, out + i * VMU_BLOCK_SIZE))
                return finish_read(&target, &fs, "Could not read ICONDATA_VMS.", message, message_size);
            block = fs.fat[block];
        }
        *kind_out = TARGET_DETAILS_ICONDATA;
        *size_out = total;
        return finish_read(&target, &fs, NULL, message, message_size);
    }

    if(!is_vms_file(match) || match->hdroff >= match->filesize)
        return finish_read(&target, &fs, NULL, message, message_size);

    uint8_t header_block[VMU_BLOCK_SIZE] = {0};
    unsigned block = file_block(&fs, match, match->hdroff);
    if(!read_block(&target, block, header_block))
        return finish_read(&target, &fs, "Could not read the VMS header.", message, message_size);

    vmu_hdr_t header;
    memcpy(&header, header_block, sizeof(header));
    size_t available = (size_t)(match->filesize - match->hdroff) * VMU_BLOCK_SIZE;
    size_t bytes = sizeof(header);
    if(header.icon_cnt <= 3) {
        size_t icon_end = sizeof(header) + (size_t)header.icon_cnt * ICON_BYTES;
        if(icon_end <= available) {
            bytes = icon_end;
            int eye_size = eyecatch_bytes(header.eyecatch_type);
            if(eye_size > 0 && (size_t)eye_size <= available - icon_end)
                bytes += (size_t)eye_size;
        }
    }
    if(bytes > capacity)
        return finish_read(&target, &fs, "VMS details response too large.", message, message_size);

    size_t blocks = (bytes + VMU_BLOCK_SIZE - 1) / VMU_BLOCK_SIZE;
    if(blocks * VMU_BLOCK_SIZE > capacity) {
        /* Copy block-by-block into out without overflowing capacity. */
        size_t copied = bytes < VMU_BLOCK_SIZE ? bytes : VMU_BLOCK_SIZE;
        memcpy(out, header_block, copied);
        for(size_t i = 1; i < blocks; ++i) {
            block = fs.fat[block];
            uint8_t temp[VMU_BLOCK_SIZE];
            if(!read_block(&target, block, temp))
                return finish_read(&target, &fs, "Could not read the VMS artwork.", message, message_size);
            size_t rem = bytes - i * VMU_BLOCK_SIZE;
            memcpy(out + i * VMU_BLOCK_SIZE, temp, rem < VMU_BLOCK_SIZE ? rem : VMU_BLOCK_SIZE);
        }
    } else {
        memcpy(out, header_block, VMU_BLOCK_SIZE);
        for(size_t i = 1; i < blocks; ++i) {
            block = fs.fat[block];
            if(!read_block(&target, block, out + i * VMU_BLOCK_SIZE))
                return finish_read(&target, &fs, "Could not read the VMS artwork.", message, message_size);
        }
    }
    *kind_out = TARGET_DETAILS_VMS;
    *size_out = bytes;
    return finish_read(&target, &fs, NULL, message, message_size);
}


static const char *delete_entry(const struct mounted_vmu *target, struct filesystem *fs,
                                const int *owner, unsigned index, bool *write_started) {
    /* Remove the directory reference before freeing its blocks. An interrupted
       deletion can strand allocated blocks, but never publishes a live entry
       referring to blocks that can be allocated to another file. */
    memset(&fs->directory[index], 0, sizeof(fs->directory[index]));
    unsigned group = index / ENTRIES_PER_BLOCK;
    *write_started = true;
    if(!write_verified(target, fs->root.dir_loc - group, fs->directory + group * ENTRIES_PER_BLOCK))
        return "Could not remove the source directory entry. Check the VMU.";
    free_chain(fs, owner, index);
    if(!write_verified(target, fs->root.fat_loc, fs->fat))
        return "File removed, but freeing its blocks failed. Check the VMU.";
    return NULL;
}

static const char *validate_selection(const struct filesystem *source, enum target_operation operation,
                                      const struct target_file *files, size_t count, unsigned *order) {
    unsigned games = 0;
    for(size_t i = 0; i < count; ++i) {
        const vmu_dir_t *entry = selected_entry(source, &files[i]);
        if(!entry)
            return "A selected file changed since opening this VMU.";
        if(operation != TARGET_DELETE && !is_vms_file(entry))
            return "A selected file has an unsupported file type.";
        if(entry->filetype == VMU_FILE_GAME)
            ++games;
        for(size_t j = 0; j < i; ++j) {
            if(files[i].directory_index == files[j].directory_index)
                return "The same file was selected more than once.";
            if(operation != TARGET_DELETE) {
                const vmu_dir_t *previous = &source->directory[files[j].directory_index];
                char first[VMU_FILENAME_SIZE + 1], second[VMU_FILENAME_SIZE + 1];
                directory_name(entry, first);
                directory_name(previous, second);
                if(!strcasecmp(first, second))
                    return "Selected files have conflicting names.";
            }
        }
    }
    if(operation != TARGET_DELETE && games > 1)
        return "Only one VMU game can be installed on a card.";

    /* A game requires contiguous blocks starting at block zero. Copy it
       before allocating saves, which are allocated from the high end. */
    size_t game_index = 0, data_index = games;
    for(size_t i = 0; i < count; ++i) {
        if(files[i].type == VMU_FILE_GAME)
            order[game_index++] = files[i].directory_index;
        else
            order[data_index++] = files[i].directory_index;
    }
    return NULL;
}

static const char *preflight_copy(const struct filesystem *source, const struct filesystem *destination,
                                  const unsigned *order, size_t count, bool replace) {
    struct filesystem simulated = *destination;
    size_t directory_bytes = (size_t)destination->root.dir_size * VMU_BLOCK_SIZE;
    simulated.directory = malloc(directory_bytes);
    if(!simulated.directory)
        return "Out of memory checking destination space.";
    memcpy(simulated.directory, destination->directory, directory_bytes);
    const char *error = NULL;
    for(size_t i = 0; i < count; ++i) {
        const vmu_dir_t *entry = &source->directory[order[i]];
        int owner[ROOT_BLOCK + 1];
        struct install_plan plan;
        if(!collect_owners(&simulated, owner)) {
            error = "Destination has an inconsistent FAT or directory.";
            break;
        }
        error = prepare_install(&simulated, owner, entry, replace, &plan);
        if(error)
            break;
        stage_install(&simulated, owner, entry, &plan);
        if(plan.retire_old_data)
            free_chain(&simulated, owner, plan.existing);
    }
    free(simulated.directory);
    return error;
}

bool target_manage(unsigned source_port, unsigned source_slot, unsigned source_generation,
                   unsigned destination_port, unsigned destination_slot, unsigned destination_generation,
                   enum target_operation operation, const struct target_file *files, size_t count,
                   bool replace, size_t *completed, unsigned *source_after_generation,
                   char *message, size_t message_size) {
    *completed = 0;
    *source_after_generation = source_generation;
    if(!count || count > TARGET_MAX_FILES ||
       (operation != TARGET_COPY && operation != TARGET_MOVE && operation != TARGET_DELETE) ||
       (operation != TARGET_DELETE && source_port == destination_port && source_slot == destination_slot)) {
        snprintf(message, message_size, "Invalid VMU file selection or destination.");
        return false;
    }
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu source = {0}, destination = {0};
    struct filesystem src = {0}, dst = {0};
    int source_owner[ROOT_BLOCK + 1], destination_owner[ROOT_BLOCK + 1];
    bool source_write = false, destination_write = false;
    uint8_t *image = NULL;
    unsigned order[TARGET_MAX_FILES];
    const char *error = load_filesystem(source_port, source_slot, source_generation, &source, &src, source_owner);
    if(error)
        goto done;
    error = validate_selection(&src, operation, files, count, order);
    if(error)
        goto done;

    if(operation != TARGET_DELETE) {
        error = load_filesystem(destination_port, destination_slot, destination_generation,
                                &destination, &dst, destination_owner);
        if(error)
            goto done;
        error = preflight_copy(&src, &dst, order, count, replace);
        if(error)
            goto done;
        image = malloc(TARGET_FILE_MAX);
        if(!image) {
            error = "Out of memory copying VMU files.";
            goto done;
        }
    }

    for(size_t i = 0; i < count; ++i) {
        if(!still_mounted(&source)) {
            error = "The source VMU was disconnected.";
            break;
        }
        unsigned index = order[i];
        const vmu_dir_t *entry = &src.directory[index];
        if(operation != TARGET_DELETE) {
            if(!still_mounted(&destination)) {
                error = "The destination VMU was disconnected.";
                break;
            }
            struct install_plan plan;
            error = prepare_install(&dst, destination_owner, entry, replace, &plan);
            if(!error)
                error = read_payload(&source, &src, entry, image);
            if(!error)
                error = commit_install(&destination, &dst, destination_owner, entry, &plan, image, &destination_write);
            if(error)
                break;
            if(!collect_owners(&dst, destination_owner)) {
                error = "Destination filesystem became inconsistent after installation.";
                break;
            }
        }
        if(operation != TARGET_COPY) {
            /* Do not remove the original when the verified destination has
               disappeared before deletion. */
            if(operation == TARGET_MOVE && !still_mounted(&destination)) {
                error = "Copy verified, but destination disconnected before moving the original.";
                break;
            }
            error = delete_entry(&source, &src, source_owner, index, &source_write);
            if(error)
                break;
            if(!collect_owners(&src, source_owner)) {
                error = "Source filesystem became inconsistent after deletion.";
                break;
            }
        }
        ++*completed;
    }

done:
    if(source_write) {
        bump_generation(source_port, source_slot);
        ++*source_after_generation;
    }
    if(destination_write)
        bump_generation(destination_port, destination_slot);
    free(src.directory);
    free(dst.directory);
    free(image);
    vmufs_mutex_unlock();

    if(error) {
        snprintf(message, message_size, "%u/%u complete. %s", (unsigned)*completed, (unsigned)count, error);
        return false;
    }
    const char *verb = operation == TARGET_COPY ? "Copied" : operation == TARGET_MOVE ? "Moved" : "Deleted";
    snprintf(message, message_size, "%s %u file%s.", verb, (unsigned)*completed, *completed == 1 ? "" : "s");
    return true;
}

bool target_format(unsigned port, unsigned slot, unsigned expected_generation,
                   unsigned *after_generation, char *message, size_t message_size) {
    if(after_generation)
        *after_generation = expected_generation;
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    bool write_started = false;
    const char *error = NULL;
    enum target_presence presence = get_target(port, slot, &target);
    if(presence == TARGET_NO_CONTROLLER)
        error = "No controller connected.";
    else if(presence == TARGET_NO_VMU)
        error = "No VMU connected in that slot.";
    else if(target.generation != expected_generation)
        error = "The VMU changed before formatting started.";

    if(!error) {
        uint8_t empty[VMU_BLOCK_SIZE] = {0};
        uint16_t fat[ROOT_BLOCK + 1];
        unsigned dir_first = FORMAT_DIR_LOC + 1 - FORMAT_DIR_SIZE;
        for(unsigned block = 0; block < dir_first; ++block)
            fat[block] = VMU_FAT_UNALLOCATED;
        fat[dir_first] = VMU_FAT_LAST_IN_FILE;
        for(unsigned block = dir_first + 1; block <= FORMAT_DIR_LOC; ++block)
            fat[block] = (uint16_t)(block - 1);
        fat[FORMAT_FAT_LOC] = VMU_FAT_LAST_IN_FILE;
        fat[ROOT_BLOCK] = VMU_FAT_LAST_IN_FILE;

        vmu_root_t root = {0};
        memset(root.magic, 0x55, sizeof(root.magic));
        vmu_dir_t stamp = {0};
        vmufs_dir_fill_time(&stamp);
        root.timestamp = stamp.timestamp;
        root.unk1[4] = ROOT_BLOCK;
        root.fat_loc = FORMAT_FAT_LOC;
        root.fat_size = 1;
        root.dir_loc = FORMAT_DIR_LOC;
        root.dir_size = FORMAT_DIR_SIZE;
        root.icon_shape = 0;
        root.blk_cnt = FORMAT_USER_BLOCKS;
        root.unk2[0] = 31;

        /* Write directory and FAT before the root block so an interrupted
           format of an unformatted card never publishes a half-built root. */
        write_started = true;
        for(unsigned i = 0; i < FORMAT_DIR_SIZE && !error; ++i) {
            if(!write_verified(&target, FORMAT_DIR_LOC - i, empty))
                error = "Could not clear the VMU directory.";
        }
        if(!error && !write_verified(&target, FORMAT_FAT_LOC, fat))
            error = "Could not write the VMU FAT.";
        if(!error && !write_verified(&target, ROOT_BLOCK, &root))
            error = "Could not write the VMU root block.";
    }

    if(target.device && !still_mounted(&target))
        error = write_started ? "VMU disconnected during formatting. Check the card before use."
                              : "VMU disconnected before formatting.";
    if(write_started) {
        bump_generation(port, slot);
        if(after_generation)
            ++*after_generation;
    }
    vmufs_mutex_unlock();

    if(error) {
        snprintf(message, message_size, "%c%u: %s", 'A' + port, slot, error);
        return false;
    }
    snprintf(message, message_size, "%c%u: formatted VMU (%u blocks free).",
             'A' + port, slot, FORMAT_USER_BLOCKS);
    return true;
}

bool target_read_appearance(unsigned port, unsigned slot, unsigned expected_generation,
                            struct target_appearance *out, bool *has_icondata,
                            char *message, size_t message_size) {
    if(out)
        memset(out, 0, sizeof(*out));
    if(has_icondata)
        *has_icondata = false;
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(error)
        return finish_read(&target, &fs, error, message, message_size);

    if(out)
        appearance_from_root(&fs.root, out);
    if(has_icondata) {
        unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
        for(unsigned i = 0; i < entries; ++i) {
            if(is_icondata_entry(&fs.directory[i])) {
                *has_icondata = true;
                break;
            }
        }
    }
    return finish_read(&target, &fs, NULL, message, message_size);
}

bool target_set_appearance(unsigned port, unsigned slot, unsigned expected_generation,
                           const struct target_appearance *appearance, bool clear_icondata,
                           unsigned *after_generation, char *message, size_t message_size) {
    if(after_generation)
        *after_generation = expected_generation;
    if(!appearance || appearance->icon_shape >= TARGET_ICON_SHAPES) {
        snprintf(message, message_size, "Invalid VMU icon shape.");
        return false;
    }
    if(vmufs_mutex_lock() != 0) {
        snprintf(message, message_size, "VMU filesystem is busy.");
        return false;
    }

    struct mounted_vmu target = {0};
    struct filesystem fs = {0};
    int owner[ROOT_BLOCK + 1];
    bool write_started = false;
    const char *error = load_filesystem(port, slot, expected_generation, &target, &fs, owner);
    if(!error) {
        vmu_root_t updated = fs.root;
        updated.use_custom = appearance->use_custom_color ? 1 : 0;
        if(appearance->use_custom_color) {
            updated.custom_color[0] = appearance->blue;
            updated.custom_color[1] = appearance->green;
            updated.custom_color[2] = appearance->red;
            updated.custom_color[3] = appearance->alpha;
        } else {
            memset(updated.custom_color, 0, sizeof(updated.custom_color));
        }
        updated.icon_shape = appearance->icon_shape;

        if(memcmp(&updated, &fs.root, sizeof(updated)) != 0) {
            write_started = true;
            if(!write_verified(&target, ROOT_BLOCK, &updated))
                error = "Could not write the VMU root block.";
            else
                fs.root = updated;
        }
    }
    if(!error && clear_icondata) {
        unsigned entries = fs.root.dir_size * ENTRIES_PER_BLOCK;
        for(unsigned i = 0; i < entries; ++i) {
            if(is_icondata_entry(&fs.directory[i])) {
                error = delete_entry(&target, &fs, owner, i, &write_started);
                break;
            }
        }
    }

    if(target.device && !still_mounted(&target))
        error = write_started ? "VMU disconnected during update. Check the card before use."
                              : "VMU disconnected before update.";
    if(write_started) {
        bump_generation(port, slot);
        if(after_generation)
            ++*after_generation;
    }
    free(fs.directory);
    vmufs_mutex_unlock();

    if(error) {
        snprintf(message, message_size, "%c%u: %s", 'A' + port, slot, error);
        return false;
    }
    snprintf(message, message_size, "%c%u: VMU appearance saved.", 'A' + port, slot);
    return true;
}

/* Minimal 5x7 pixel glyphs for fallback LCD slot badges (A-D, 1-2, ?). */
static const uint8_t *lcd_glyph(char ch) {
    static const uint8_t glyph_a[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    static const uint8_t glyph_b[7] = {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
    static const uint8_t glyph_c[7] = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    static const uint8_t glyph_d[7] = {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E};
    static const uint8_t glyph_1[7] = {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
    static const uint8_t glyph_2[7] = {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F};
    static const uint8_t glyph_q[7] = {0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04};
    switch(ch) {
        case 'A': return glyph_a;
        case 'B': return glyph_b;
        case 'C': return glyph_c;
        case 'D': return glyph_d;
        case '1': return glyph_1;
        case '2': return glyph_2;
        default: return glyph_q;
    }
}

static void lcd_set_pixel(uint8_t lcd[TARGET_LCD_BYTES], unsigned x, unsigned y) {
    if(x < 48 && y < 32)
        lcd[y * 6 + (x >> 3)] |= (uint8_t)(0x80u >> (x & 7));
}

static void lcd_draw_glyph_2x(uint8_t lcd[TARGET_LCD_BYTES], unsigned ox, unsigned oy, char ch) {
    const uint8_t *rows = lcd_glyph(ch);
    for(unsigned r = 0; r < 7; ++r)
        for(unsigned c = 0; c < 5; ++c)
            if(rows[r] & (0x10u >> c)) {
                lcd_set_pixel(lcd, ox + c * 2, oy + r * 2);
                lcd_set_pixel(lcd, ox + c * 2 + 1, oy + r * 2);
                lcd_set_pixel(lcd, ox + c * 2, oy + r * 2 + 1);
                lcd_set_pixel(lcd, ox + c * 2 + 1, oy + r * 2 + 1);
            }
}

void target_compose_lcd(const struct target_info *info, unsigned port, unsigned slot,
                        uint8_t lcd[TARGET_LCD_BYTES]) {
    memset(lcd, 0, TARGET_LCD_BYTES);
    const uint8_t *icon = NULL;
    if(info && info->readable) {
        if(info->has_custom_mono_icon)
            icon = info->custom_mono_icon;
        else
            icon = target_bios_icon(info->appearance.icon_shape);
    }
    if(icon) {
        /* Center the upright 32x32 icon inside the 48x32 LCD (8 px left/right margins). */
        for(unsigned y = 0; y < 32; ++y)
            memcpy(lcd + y * 6 + 1, icon + y * 4, 4);
        return;
    }

    /* Fallback badge when BIOS icons are unavailable or the card is unformatted. */
    for(unsigned x = 2; x < 46; ++x) {
        lcd_set_pixel(lcd, x, 2);
        lcd_set_pixel(lcd, x, 29);
    }
    for(unsigned y = 2; y < 30; ++y) {
        lcd_set_pixel(lcd, 2, y);
        lcd_set_pixel(lcd, 45, y);
    }
    char port_ch = port < MAPLE_PORT_COUNT ? (char)('A' + port) : '?';
    char slot_ch = (slot == 1 || slot == 2) ? (char)('0' + slot) : '?';
    if(info && !info->readable) {
        lcd_draw_glyph_2x(lcd, 6, 9, port_ch);
        lcd_draw_glyph_2x(lcd, 19, 9, slot_ch);
        lcd_draw_glyph_2x(lcd, 32, 9, '?');
    } else {
        lcd_draw_glyph_2x(lcd, 11, 9, port_ch);
        lcd_draw_glyph_2x(lcd, 27, 9, slot_ch);
    }
}

bool target_draw_lcd(unsigned port, unsigned slot, const struct target_info *info) {
    if(port >= MAPLE_PORT_COUNT || slot < 1 || slot > SLOT_COUNT)
        return true;

    irq_mask_t irq = arch_irq_disable();
    maple_device_t *dev = maple_enum_dev(port, slot);
    bool has_lcd = dev && (dev->info.functions & MAPLE_FUNC_LCD);
    arch_irq_restore(irq);
    if(!has_lcd)
        return true;

    _Alignas(4) uint8_t lcd[TARGET_LCD_BYTES];
    target_compose_lcd(info, port, slot, lcd);
    return vmu_draw_lcd_rotated(dev, lcd) != MAPLE_EAGAIN;
}
