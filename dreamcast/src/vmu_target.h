#ifndef VMU_TARGET_H
#define VMU_TARGET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    TARGET_FILE_MAX = 254 * 512,
    TARGET_LIST_ENTRY_SIZE = 15,
    TARGET_MAX_FILES = 254,
    TARGET_DATA_FILE = 0x33,
    TARGET_GAME_FILE = 0xcc,
    TARGET_ICON_SHAPES = 124,
    TARGET_ICON_MONO_BYTES = 128,
    TARGET_ICON_COLOR_PIXELS = 512,
    TARGET_LCD_BYTES = 192,
};

enum target_presence {
    TARGET_NO_CONTROLLER,
    TARGET_NO_VMU,
    TARGET_READY
};

struct target_appearance {
    bool use_custom_color;
    uint8_t red, green, blue, alpha;
    uint8_t icon_shape; /* 0..123 (BIOS built-in icon shape index) */
};

struct target_info {
    enum target_presence presence;
    char game[13];
    char title[17];
    bool readable;
    unsigned generation, total_blocks, free_blocks;
    bool capacity_known;
    struct target_appearance appearance;
    bool has_icondata;
    bool has_custom_mono_icon;
    bool has_custom_color_icon;
    uint8_t custom_mono_icon[TARGET_ICON_MONO_BYTES];
    uint16_t custom_color_palette[16];
    uint8_t custom_color_pixels[TARGET_ICON_COLOR_PIXELS];
    uint8_t game_icon_count; /* 0..3 */
    uint16_t game_icon_anim_speed;
    uint16_t game_icon_palette[16];
    uint8_t game_icon_pixels[3][TARGET_ICON_COLOR_PIXELS];
};

struct target_file {
    uint8_t name[12];
    char display_name[13];
    uint8_t type;
    bool protected_file;
    unsigned blocks;
    char modified[20];
    unsigned directory_index;
};

struct target_file_icon {
    bool valid;
    uint16_t palette[16]; /* raw ARGB4444 */
    uint8_t pixels[TARGET_ICON_COLOR_PIXELS]; /* 32x32 4bpp */
};

struct target_catalog {
    unsigned generation, total_blocks, free_blocks;
    size_t count;
    struct target_file files[TARGET_MAX_FILES];
    struct target_file_icon icons[TARGET_MAX_FILES];
};

struct target_file_details {
    char short_description[17], long_description[33], application[17];
    bool has_header, has_icon, has_eyecatch, artwork_truncated;
    unsigned header_offset; /* blocks from the beginning of the file */
    uint16_t icon_count, icon_anim_speed, eyecatch_type, crc;
    uint32_t data_length;
    uint8_t reserved[20];
    uint16_t icon_palette[16]; /* raw ARGB4444 */
    uint32_t icon[3][32 * 32]; /* ARGB8888, all frames */
    uint32_t eyecatch[72 * 56]; /* ARGB8888 */
};

enum target_operation { TARGET_COPY, TARGET_MOVE, TARGET_DELETE };

/* Initialize after KOS has brought up Maple, before starting worker threads. */
void target_init(void);
/* Changes on controller/VMU attachment, detachment, and write attempts. */
unsigned target_generation(unsigned port, unsigned slot);
/* Bit 0 is A1, bit 1 is A2, and so on through D2. Reads Maple state only. */
uint8_t target_slot_mask(void);
void target_scan(unsigned port, unsigned slot, struct target_info *out);
/* Empty names select the installed game. Output filenames are raw directory bytes. */
bool target_read_file(unsigned port, unsigned slot, unsigned expected_generation, const char *name,
                      uint8_t image[TARGET_FILE_MAX], size_t *size, uint8_t filename[12],
                      char *message, size_t message_size);
/* Entries are type, 12 filename bytes, and a big-endian block count. */
bool target_list_files(unsigned port, unsigned slot, unsigned expected_generation,
                       uint8_t *out, size_t capacity, size_t *size,
                       char *message, size_t message_size);
bool target_install(unsigned port, unsigned slot, unsigned expected_generation, const char *name,
                    const uint8_t *image, size_t size, bool replace, bool data,
                    char *message, size_t message_size);

/* The catalog contains all live directory entries, including unknown file types.
   When include_icons is true, each file's first 32x32 4bpp icon frame (or
   ICONDATA_VMS icon) is populated in out->icons[]. */
bool target_catalog_read(unsigned port, unsigned slot, unsigned expected_generation,
                         struct target_catalog *out, bool include_icons,
                         char *message, size_t message_size);
enum target_details_kind {
    TARGET_DETAILS_NONE = 0,
    TARGET_DETAILS_VMS = 1,
    TARGET_DETAILS_ICONDATA = 2,
};

bool target_details_read(unsigned port, unsigned slot, unsigned expected_generation,
                         const struct target_file *file, struct target_file_details *out,
                         char *message, size_t message_size);
/* Read raw VMS header+artwork bytes (or ICONDATA_VMS bytes) for a file without
   transferring the trailing save payload. If by_name is false, selects the installed game. */
bool target_read_details_raw(unsigned port, unsigned slot, unsigned expected_generation,
                             const uint8_t name[12], bool by_name,
                             struct target_file *file_out, enum target_details_kind *kind_out,
                             unsigned *header_offset_out, uint8_t *out, size_t capacity,
                             size_t *size_out, char *message, size_t message_size);
/* All selections are checked before writing. A move removes each original only
   after its copy is verified. completed counts fully completed files, even on
   failure. source_after_generation is the expected generation after any writes. */
bool target_manage(unsigned source_port, unsigned source_slot, unsigned source_generation,
                   unsigned destination_port, unsigned destination_slot, unsigned destination_generation,
                   enum target_operation operation, const struct target_file *files, size_t count,
                   bool replace, size_t *completed, unsigned *source_after_generation,
                   char *message, size_t message_size);
/* Initialize a connected VMU with a clean standard 200-block filesystem.
   Works on both formatted and unformatted/unreadable cards. */
bool target_format(unsigned port, unsigned slot, unsigned expected_generation,
                   unsigned *after_generation, char *message, size_t message_size);
/* Return a cached upright 32x32 1bpp BIOS VMU icon bitmap (128 bytes,
   MSB-first) for shape 0..123, or NULL if BIOS icons are unavailable. */
const uint8_t *target_bios_icon(unsigned shape);
/* Read the VMU's root-block appearance and whether ICONDATA_VMS is present. */
bool target_read_appearance(unsigned port, unsigned slot, unsigned expected_generation,
                            struct target_appearance *out, bool *has_icondata,
                            char *message, size_t message_size);
/* Update the VMU's root-block custom color and built-in icon shape, and
   optionally delete ICONDATA_VMS so the built-in icon takes effect. */
bool target_set_appearance(unsigned port, unsigned slot, unsigned expected_generation,
                           const struct target_appearance *appearance, bool clear_icondata,
                           unsigned *after_generation, char *message, size_t message_size);
/* Compose an upright 48x32 1bpp MSB-first LCD bitmap for a VMU slot. */
void target_compose_lcd(const struct target_info *info, unsigned port, unsigned slot,
                        uint8_t lcd[TARGET_LCD_BYTES]);
/* Send the slot's LCD bitmap to the VMU screen. Returns false only if the
   Maple frame was busy (MAPLE_EAGAIN) and the caller should retry. */
bool target_draw_lcd(unsigned port, unsigned slot, const struct target_info *info);

#endif
