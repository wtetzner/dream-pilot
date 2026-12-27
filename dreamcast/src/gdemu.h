#ifndef GDEMU_H
#define GDEMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GDEMU_TITLE_SIZE 128
#define GDEMU_PRODUCT_ID_SIZE 16
#define GDEMU_REGION_SIZE 8
#define GDEMU_VERSION_SIZE 16
#define GDEMU_DATE_SIZE 16
#define GDEMU_MAKER_SIZE 32
#define GDEMU_DISC_LABEL_SIZE 32
#define GDEMU_MAX_DISCS 16u
#define GDEMU_MAX_SLOT 9999u

#define GDEMU_COVER_SIZE 256u
#define GDEMU_COVER_VQ_CODEBOOK_BYTES 2048u
#define GDEMU_COVER_VQ_INDICES_BYTES 16384u
#define GDEMU_COVER_VQ_BYTES (GDEMU_COVER_VQ_CODEBOOK_BYTES + GDEMU_COVER_VQ_INDICES_BYTES)
#define GDEMU_COVER_V1_SIZE 160u
#define GDEMU_COVER_V1_VQ_BYTES (GDEMU_COVER_VQ_CODEBOOK_BYTES + 6400u)

enum gdemu_vga_support {
    GDEMU_VGA_UNKNOWN = 0,
    GDEMU_VGA_NO = 1,
    GDEMU_VGA_YES = 2,
};

enum gdemu_force_vga_mode {
    GDEMU_FORCE_VGA_DEFAULT = 0,
    GDEMU_FORCE_VGA_OFF = 1,
    GDEMU_FORCE_VGA_ON = 2,
};

enum gdemu_fast_boot_mode {
    GDEMU_FAST_BOOT_DEFAULT = 0,
    GDEMU_FAST_BOOT_OFF = 1,
    GDEMU_FAST_BOOT_ON = 2,
};

enum {
    GDEMU_PERIPH_WINCE = 1u << 0,
    GDEMU_PERIPH_VGA = 1u << 4,
    GDEMU_PERIPH_JUMP_PACK = 1u << 9,
    GDEMU_PERIPH_MIC = 1u << 10,
    GDEMU_PERIPH_VMU = 1u << 11,
    GDEMU_PERIPH_GUN = 1u << 25,
    GDEMU_PERIPH_KEYBOARD = 1u << 26,
    GDEMU_PERIPH_MOUSE = 1u << 27,
};

struct gdemu_disc {
    uint16_t slot;
    uint8_t disc;
    char label[GDEMU_DISC_LABEL_SIZE];
};

struct gdemu_game {
    uint16_t slot;
    char title[GDEMU_TITLE_SIZE];
    char product_id[GDEMU_PRODUCT_ID_SIZE];
    char region[GDEMU_REGION_SIZE];
    char version[GDEMU_VERSION_SIZE];
    char release_date[GDEMU_DATE_SIZE];
    char maker[GDEMU_MAKER_SIZE];
    uint32_t peripherals;
    bool has_peripherals;
    uint8_t vga;
    bool wince;
    uint8_t force_vga;
    uint8_t fast_boot;
    bool favorite;
    bool has_cover;
    uint16_t *collections;
    size_t collection_count;
    struct gdemu_disc *discs;
    size_t disc_count;
};

static inline size_t gdemu_game_disc_count(const struct gdemu_game *game) {
    return (game && game->discs && game->disc_count > 1) ? game->disc_count : 1;
}

static inline uint16_t gdemu_game_disc_slot(const struct gdemu_game *game, size_t index) {
    if(!game)
        return 0;
    if(game->discs && index < game->disc_count)
        return game->discs[index].slot;
    return game->slot;
}

static inline uint8_t gdemu_game_disc_number(const struct gdemu_game *game, size_t index) {
    if(game && game->discs && index < game->disc_count && game->discs[index].disc)
        return game->discs[index].disc;
    return (uint8_t)(index + 1);
}

static inline const char *gdemu_game_disc_label(const struct gdemu_game *game, size_t index) {
    if(game && game->discs && index < game->disc_count && game->discs[index].label[0])
        return game->discs[index].label;
    return NULL;
}

/* Probe the drive and cache the catalog, either on the current disc or on
   slot 01 of a GDEMU SD card. */
void gdemu_init(void);
bool gdemu_available(void);
bool gdemu_native_catalog(void);
const struct gdemu_game *gdemu_games(size_t *count);
const char *gdemu_catalog_error(void);
bool gdemu_has_slot(uint16_t slot);
const struct gdemu_game *gdemu_game_for_slot(uint16_t slot);
size_t gdemu_collection_count(void);
const char *gdemu_collection_name(size_t index);

/* Return the active ARTWORK.BIN cover payload size (18432 for 256x256 DPART002,
   8448 for legacy 160x160 DPART001, or 0 if no artwork archive is loaded). */
size_t gdemu_cover_vq_bytes(void);
/* Read a game's 2x2 RGB565 VQ cover from ARTWORK.BIN via an LRU cache.
   Returns the payload size in bytes, or 0 if unavailable. */
size_t gdemu_read_cover_vq(size_t game_index, uint8_t out[GDEMU_COVER_VQ_BYTES]);
/* Zero-I/O cache lookup for the UI renderer; returns payload size or 0 if not cached. */
size_t gdemu_cached_cover_vq(size_t game_index, uint8_t out[GDEMU_COVER_VQ_BYTES]);

/* Select an image and wait for the GD-ROM syscalls to recognize it.
   Returns NULL on success, or an error literal or diagnostic in message. */
const char *gdemu_mount(unsigned slot, char *message, size_t message_size,
                        void (*progress)(const char *));

/* Read from the selected CD/GD's 2048-byte data sectors. FAD is the absolute
   frame address reported by the Dreamcast's CD-ROM BIOS. Reads and session
   lookup return KOS ERR_* codes. */
int gdemu_read_sectors(void *buffer, uint32_t fad, size_t count);
int gdemu_disc_session(uint32_t *fad);
bool gdemu_disc_file(const char *name, uint32_t *fad, uint32_t *size);

#endif
