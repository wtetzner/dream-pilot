#ifndef GDEMU_H
#define GDEMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GDEMU_TITLE_SIZE 128
#define GDEMU_MAX_SLOT 9999u

struct gdemu_game {
    uint16_t slot;
    char title[GDEMU_TITLE_SIZE];
    bool favorite;
    uint16_t *collections;
    size_t collection_count;
};

/* Probe the drive and cache the catalog, either on the current disc or on
   slot 01 of a GDEMU SD card. */
void gdemu_init(void);
bool gdemu_available(void);
bool gdemu_native_catalog(void);
const struct gdemu_game *gdemu_games(size_t *count);
const char *gdemu_catalog_error(void);
size_t gdemu_collection_count(void);
const char *gdemu_collection_name(size_t index);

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
