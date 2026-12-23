#include "receiver_settings.h"
#include "receiver_timezones.h"

#include <dc/flashrom.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Katana block-allocated partition and game slot format:
   https://mc.pp.se/dc/flashmem.html */
enum {
    FLASH_BYTES = 128 * 1024,
    PARTITION_BYTES = 32 * 1024,
    SYSTEM_PARTITION_BYTES = 16 * 1024,
    STANDARD_SETTINGS_START = 0x10000,
    BLOCK_BYTES = 64,
    PAYLOAD_BYTES = 60,
    PHYSICAL_BLOCKS = PARTITION_BYTES / BLOCK_BYTES,
    USER_BLOCKS = PHYSICAL_BLOCKS - 2,
    FIRST_SLOT = 24,
    SLOT_COUNT = 100,
    SLOT_BLOCKS = 4,
    HEADER_BYTES = 2 * PAYLOAD_BYTES,
    CONFIG_BLOCK = 3,
    CONFIG_NAME_OFFSET = 10,
    CONFIG_NAME_MAX = PAYLOAD_BYTES - CONFIG_NAME_OFFSET,
    CONFIG_CHECKPOINT_OFFSET = PAYLOAD_BYTES - 1,
};

/* Use a dedicated product identifier rather than the menu disc's generic
   T0000 ID. The fourth slot block leaves the third (play log) available. */
static const uint8_t product_id[10] = {'D','R','E','A','M','P','I','L','O','T'};
static const char product_title[] = "DreamPilot settings";
static const char file_title[] = "DreamPilot timezone";
static const uint8_t config_magic[8] = {'D','P','Z','O','N','E','0','1'};
static const uint8_t partition_magic[16] = {'K','A','T','A','N','A','_','F','L','A','S','H','_','_','_','_'};

struct flash_partition {
    int start;
    unsigned size;
    unsigned user_blocks;
    unsigned bitmap_offset;
    unsigned allocated;
    bool virgin;
    uint16_t latest[USER_BLOCKS];
    bool seen[USER_BLOCKS];
    uint8_t bytes[PARTITION_BYTES];
};

static uint16_t read_le16(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

static void write_le16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static uint16_t flash_crc(const uint8_t *bytes, size_t count) {
    uint16_t crc = 0xffff;
    for(size_t i = 0; i < count; ++i) {
        crc ^= (uint16_t)bytes[i] << 8;
        for(unsigned bit = 0; bit < 8; ++bit)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return (uint16_t)~crc;
}

static bool erased(const uint8_t *bytes, size_t count) {
    for(size_t i = 0; i < count; ++i)
        if(bytes[i] != 0xff)
            return false;
    return true;
}

static void make_partition_header(uint8_t header[BLOCK_BYTES]) {
    memset(header, 0xff, BLOCK_BYTES);
    memcpy(header, partition_magic, sizeof(partition_magic));
    header[16] = FLASHROM_PT_SETTINGS;
    header[17] = 0;
}

static bool readable_count(int result, size_t count) {
    /* Real BIOS returns a byte count. Flycast's replacement BIOS returns
       zero after copying the requested bytes. Callers initialize destinations
       to a sentinel and validate the complete result. */
    return result == 0 || result == (int)count;
}

static uint8_t *physical_block(struct flash_partition *partition, unsigned index) {
    return partition->bytes + index * BLOCK_BYTES;
}

static const uint8_t *logical_payload(const struct flash_partition *partition, unsigned id) {
    unsigned index = partition->latest[id];
    return index ? partition->bytes + index * BLOCK_BYTES + 2 : NULL;
}

static enum receiver_settings_status inspect_partition(struct flash_partition *partition,
                                                        int partition_id) {
    int size;
    if(flashrom_info(partition_id, &partition->start, &size) != 0)
        return RECEIVER_SETTINGS_UNAVAILABLE;
    unsigned expected_size = partition_id == FLASHROM_PT_SETTINGS ? PARTITION_BYTES : SYSTEM_PARTITION_BYTES;
    if(size != (int)expected_size || partition->start < 0 ||
       partition->start > FLASH_BYTES - size || partition->start % BLOCK_BYTES)
        return RECEIVER_SETTINGS_INVALID;
    /* Both supported partitions have exactly one bitmap block. */
    partition->size = expected_size;
    partition->user_blocks = expected_size / BLOCK_BYTES - 2;
    partition->bitmap_offset = expected_size - BLOCK_BYTES;
    memset(partition->bytes, 0, expected_size);
    if(!readable_count(flashrom_read(partition->start, partition->bytes, size), expected_size))
        return RECEIVER_SETTINGS_IO_ERROR;

    bool magic_matches = !memcmp(partition->bytes, partition_magic, sizeof(partition_magic));
    if(!magic_matches || partition->bytes[16] != partition_id || partition->bytes[17] > 1) {
        /* Only the application settings partition can be initialized. A
           clock checkpoint always requires existing BIOS settings. */
        if(partition_id != FLASHROM_PT_SETTINGS)
            return RECEIVER_SETTINGS_INVALID;
        /* A fully formed magic with an unknown partition or version could
           mean a different format, even when the remainder is erased. */
        if(magic_matches && ((partition->bytes[16] != FLASHROM_PT_SETTINGS && partition->bytes[16] != 0xff) ||
           (partition->bytes[17] > 1 && partition->bytes[17] != 0xff)))
            return RECEIVER_SETTINGS_INVALID;
        /* A wholly erased partition, or an interrupted first header write,
           can be initialized without erasing or disturbing any settings. */
        uint8_t header[BLOCK_BYTES];
        make_partition_header(header);
        if(partition->start != STANDARD_SETTINGS_START ||
           !erased(partition->bytes + BLOCK_BYTES, expected_size - BLOCK_BYTES))
            return RECEIVER_SETTINGS_INVALID;
        for(unsigned i = 0; i < BLOCK_BYTES; ++i)
            if((partition->bytes[i] & header[i]) != header[i])
                return RECEIVER_SETTINGS_INVALID;
        partition->virgin = true;
        return RECEIVER_SETTINGS_OK;
    }

    const uint8_t *bitmap = partition->bytes + partition->bitmap_offset;
    bool past_allocated = false;
    for(unsigned i = 0; i < partition->user_blocks; ++i) {
        bool free_block = (bitmap[i / 8] & (0x80 >> (i % 8))) != 0;
        uint8_t *block = physical_block(partition, i + 1);
        if(free_block) {
            past_allocated = true;
            if(!erased(block, BLOCK_BYTES))
                return RECEIVER_SETTINGS_INVALID;
            continue;
        }
        /* The console libraries require an unbroken physical allocation prefix. */
        if(past_allocated)
            return RECEIVER_SETTINGS_INVALID;
        ++partition->allocated;
        unsigned logical = read_le16(block);
        if(logical < partition->user_blocks)
            partition->seen[logical] = true;
        /* A reserved or partially programmed block may fail its checksum.
           Only complete, valid records can supersede an older logical block. */
        if(read_le16(block + 62) != flash_crc(block, 62))
            continue;
        if(logical >= partition->user_blocks)
            return RECEIVER_SETTINGS_INVALID;
        partition->latest[logical] = (uint16_t)(i + 1);
    }
    return RECEIVER_SETTINGS_OK;
}

static void make_header(uint8_t header[HEADER_BYTES]) {
    memset(header, 0xff, HEADER_BYTES);
    header[0] = 1;
    memcpy(header + 2, product_id, sizeof(product_id));
    memset(header + 12, ' ', 48);
    memcpy(header + 12, product_title, sizeof(product_title) - 1);
    memset(header + 60, ' ', 44);
    memcpy(header + 60, file_title, sizeof(file_title) - 1);
    /* The slot metadata is deterministic so an interrupted creation can
       recognize its own header blocks, even before the RTC is synchronized. */
    memset(header + 104, 0, 8);
    write_le16(header + 112, flash_crc(header + 2, 110));
}

static bool valid_header(const uint8_t header[HEADER_BYTES]) {
    return header[0] == 1 && header[1] == 0xff &&
           read_le16(header + 112) == flash_crc(header + 2, 110);
}

static bool make_config(uint8_t config[PAYLOAD_BYTES], const char *name, bool update_checkpoint) {
    size_t length = strlen(name);
    if(!length || length > CONFIG_NAME_MAX - 1)
        return false;
    memset(config, 0xff, PAYLOAD_BYTES);
    memcpy(config, config_magic, sizeof(config_magic));
    config[8] = 2;
    config[9] = (uint8_t)length;
    memcpy(config + CONFIG_NAME_OFFSET, name, length);
    config[CONFIG_CHECKPOINT_OFFSET] = update_checkpoint ? 1 : 0;
    return true;
}

static bool read_config(const uint8_t *config, char name[CONFIG_NAME_MAX + 1], bool *update_checkpoint) {
    if(!config || memcmp(config, config_magic, sizeof(config_magic)) ||
       (config[8] != 1 && config[8] != 2))
        return false;
    size_t length = config[9];
    size_t max_name = CONFIG_NAME_MAX;
    bool enabled = true;
    if(config[8] == 2) {
        --max_name;
        if(config[CONFIG_CHECKPOINT_OFFSET] > 1)
            return false;
        enabled = config[CONFIG_CHECKPOINT_OFFSET] == 1;
    }
    if(!length || length > max_name || memchr(config + CONFIG_NAME_OFFSET, 0, length) ||
       !erased(config + CONFIG_NAME_OFFSET + length, max_name - length))
        return false;
    memcpy(name, config + CONFIG_NAME_OFFSET, length);
    name[length] = 0;
    if(update_checkpoint)
        *update_checkpoint = enabled;
    return true;
}

struct slot_search {
    int owned;
    int partial;
    int empty;
};

static enum receiver_settings_status find_slot(const struct flash_partition *partition,
                                               struct slot_search *result) {
    uint8_t expected[HEADER_BYTES];
    make_header(expected);
    *result = (struct slot_search){-1, -1, -1};
    for(unsigned i = 0; i < SLOT_COUNT; ++i) {
        unsigned id = FIRST_SLOT + i * SLOT_BLOCKS;
        const uint8_t *first = logical_payload(partition, id);
        const uint8_t *second = logical_payload(partition, id + 1);
        const uint8_t *config = logical_payload(partition, id + CONFIG_BLOCK);
        if(first && second) {
            uint8_t header[HEADER_BYTES];
            memcpy(header, first, PAYLOAD_BYTES);
            memcpy(header + PAYLOAD_BYTES, second, PAYLOAD_BYTES);
            if(valid_header(header) && !memcmp(header + 2, product_id, sizeof(product_id))) {
                /* A colliding product ID or duplicate slot is ambiguous. We
                   only write slots bearing both of our identity strings. */
                if(memcmp(header + 12, expected + 12, 92) || result->owned >= 0)
                    return RECEIVER_SETTINGS_INVALID;
                result->owned = (int)id;
                continue;
            }
        }

        char name[CONFIG_NAME_MAX + 1];
        if(read_config(config, name, NULL) && !partition->seen[id + 2] &&
           (first ? !memcmp(first, expected, PAYLOAD_BYTES) : !partition->seen[id]) &&
           (second ? !memcmp(second, expected + PAYLOAD_BYTES, PAYLOAD_BYTES) : !partition->seen[id + 1])) {
            /* An interrupted initial save can be resumed if any completed
               header blocks are ours and the fourth block identifies us. */
            if(result->partial < 0)
                result->partial = (int)id;
            continue;
        }
        if(result->empty < 0 && !partition->seen[id] && !partition->seen[id + 1] &&
           !partition->seen[id + 2] && !partition->seen[id + 3])
            result->empty = (int)id;
    }
    return RECEIVER_SETTINGS_OK;
}

/* Writes only bit transitions from one to zero, and verifies both the
   reported byte count and contents. No partition erase is ever used. */
static bool write_verified(struct flash_partition *partition, unsigned offset,
                           uint8_t *bytes, size_t count) {
    uint8_t check[BLOCK_BYTES];
    if(count > sizeof(check) || offset > partition->size || count > partition->size - offset)
        return false;
    for(size_t i = 0; i < count; ++i)
        if((partition->bytes[offset + i] & bytes[i]) != bytes[i])
            return false;
    int address = partition->start + (int)offset;
    for(size_t i = 0; i < count; ++i)
        check[i] = (uint8_t)~bytes[i];
    if(flashrom_write(address, bytes, (int)count) != (int)count ||
       !readable_count(flashrom_read(address, check, (int)count), count) || memcmp(check, bytes, count))
        return false;
    memcpy(partition->bytes + offset, bytes, count);
    return true;
}

static bool initialize_partition(struct flash_partition *partition) {
    if(!partition->virgin)
        return true;
    uint8_t header[BLOCK_BYTES];
    make_partition_header(header);
    return write_verified(partition, 0, header, sizeof(header));
}

static bool append_payload(struct flash_partition *partition, unsigned logical,
                           const uint8_t payload[PAYLOAD_BYTES]) {
    unsigned i = partition->allocated;
    if(i >= partition->user_blocks || logical >= partition->user_blocks ||
       !erased(physical_block(partition, i + 1), BLOCK_BYTES))
        return false;
    uint8_t bit = (uint8_t)(0x80 >> (i % 8));
    unsigned offset = partition->bitmap_offset + i / 8;
    if(!(partition->bytes[offset] & bit))
        return false;
    uint8_t bitmap = (uint8_t)(partition->bytes[offset] & ~bit);
    /* Reserve first. A power failure before the new CRC reaches flash
       leaves an allocated invalid block, with the previous value intact. */
    if(!write_verified(partition, offset, &bitmap, 1))
        return false;
    ++partition->allocated;
    uint8_t block[BLOCK_BYTES];
    write_le16(block, (uint16_t)logical);
    memcpy(block + 2, payload, PAYLOAD_BYTES);
    write_le16(block + 62, flash_crc(block, 62));
    return write_verified(partition, (i + 1) * BLOCK_BYTES, block, sizeof(block));
}

static enum receiver_settings_status load_preferences(struct flash_partition *partition,
                                                      struct receiver_preferences *prefs) {
    struct slot_search slots;
    enum receiver_settings_status status = find_slot(partition, &slots);
    if(status != RECEIVER_SETTINGS_OK)
        return status;
    if(slots.owned < 0)
        return RECEIVER_SETTINGS_MISSING;
    char name[CONFIG_NAME_MAX + 1];
    const uint8_t *config = logical_payload(partition, (unsigned)slots.owned + CONFIG_BLOCK);
    struct receiver_preferences loaded;
    if(!read_config(config, name, &loaded.update_checkpoint) || !receiver_zone_find(name, &loaded.zone))
        return RECEIVER_SETTINGS_INVALID;
    *prefs = loaded;
    return RECEIVER_SETTINGS_OK;
}

static enum receiver_settings_status save_preferences(struct flash_partition *partition,
                                                      const struct receiver_preferences *prefs) {
    const char *name = receiver_zone_name(prefs->zone);
    uint8_t config[PAYLOAD_BYTES];
    if(!name || !make_config(config, name, prefs->update_checkpoint))
        return RECEIVER_SETTINGS_INVALID;
    struct slot_search slots;
    enum receiver_settings_status status = find_slot(partition, &slots);
    if(status != RECEIVER_SETTINGS_OK)
        return status;
    int slot = slots.owned >= 0 ? slots.owned : slots.partial >= 0 ? slots.partial : slots.empty;
    if(slot < 0)
        return RECEIVER_SETTINGS_FULL;

    unsigned id = (unsigned)slot;
    const uint8_t *old = logical_payload(partition, id + CONFIG_BLOCK);
    char previous[CONFIG_NAME_MAX + 1];
    bool previous_checkpoint;
    /* An existing valid record with an unknown format might belong to a
       later version. Preserve it rather than overwriting it. */
    if(old && !read_config(old, previous, &previous_checkpoint))
        return RECEIVER_SETTINGS_INVALID;
    /* Old version-one records already imply enabled. A version-only
       change is not reason to consume another physical block. */
    bool config_changed = !old || strcmp(previous, name) || previous_checkpoint != prefs->update_checkpoint;
    bool first_missing = !logical_payload(partition, id);
    bool second_missing = !logical_payload(partition, id + 1);
    unsigned required = (unsigned)config_changed + (unsigned)first_missing + (unsigned)second_missing;
    if(!required)
        return RECEIVER_SETTINGS_OK;
    if(required > partition->user_blocks - partition->allocated)
        return RECEIVER_SETTINGS_FULL;
    if(!initialize_partition(partition))
        return RECEIVER_SETTINGS_IO_ERROR;

    uint8_t header[HEADER_BYTES];
    make_header(header);
    /* Commit the application data before the second header block, then
       establish a valid slot by writing the first header block last. */
    if((config_changed && !append_payload(partition, id + CONFIG_BLOCK, config)) ||
       (second_missing && !append_payload(partition, id + 1, header + PAYLOAD_BYTES)) ||
       (first_missing && !append_payload(partition, id, header)))
        return RECEIVER_SETTINGS_IO_ERROR;
    return RECEIVER_SETTINGS_OK;
}

enum receiver_settings_status receiver_settings_load(struct receiver_preferences *prefs) {
    if(!prefs)
        return RECEIVER_SETTINGS_INVALID;
    *prefs = (struct receiver_preferences){.zone = 0, .update_checkpoint = true};
    struct flash_partition *partition = calloc(1, sizeof(*partition));
    if(!partition)
        return RECEIVER_SETTINGS_IO_ERROR;
    enum receiver_settings_status status = inspect_partition(partition, FLASHROM_PT_SETTINGS);
    if(status == RECEIVER_SETTINGS_OK)
        status = load_preferences(partition, prefs);
    free(partition);
    return status;
}

enum receiver_settings_status receiver_settings_save(const struct receiver_preferences *prefs) {
    if(!prefs || !receiver_zone_name(prefs->zone))
        return RECEIVER_SETTINGS_INVALID;
    struct flash_partition *partition = calloc(1, sizeof(*partition));
    if(!partition)
        return RECEIVER_SETTINGS_IO_ERROR;
    enum receiver_settings_status status = inspect_partition(partition, FLASHROM_PT_SETTINGS);
    if(status == RECEIVER_SETTINGS_OK)
        status = save_preferences(partition, prefs);
    free(partition);
    return status;
}

const char *receiver_settings_error(enum receiver_settings_status status) {
    switch(status) {
        case RECEIVER_SETTINGS_OK: return "Clock settings saved.";
        case RECEIVER_SETTINGS_MISSING: return "No saved clock settings.";
        case RECEIVER_SETTINGS_UNAVAILABLE: return "Game settings flash is unavailable.";
        case RECEIVER_SETTINGS_FULL: return "Game settings flash is full.";
        case RECEIVER_SETTINGS_IO_ERROR: return "Could not read or write game settings flash.";
        case RECEIVER_SETTINGS_INVALID: break;
    }
    return "Game settings flash contains invalid or unsupported data.";
}

static enum receiver_settings_status save_checkpoint(struct flash_partition *partition, uint32_t rtc_seconds) {
    const uint8_t *syscfg = logical_payload(partition, FLASHROM_B1_SYSCFG);
    if(!syscfg)
        return RECEIVER_SETTINGS_MISSING;
    uint8_t payload[PAYLOAD_BYTES];
    memcpy(payload, syscfg, sizeof(payload));
    /* The first four payload bytes are the 1950-based RTC timestamp.
       Preserve every other byte, including BIOS, language and audio settings. */
    for(unsigned i = 0; i < 4; ++i)
        payload[i] = (uint8_t)(rtc_seconds >> (i * 8));
    if(!memcmp(syscfg, payload, sizeof(payload)))
        return RECEIVER_SETTINGS_OK;
    if(partition->allocated == partition->user_blocks)
        return RECEIVER_SETTINGS_FULL;
    return append_payload(partition, FLASHROM_B1_SYSCFG, payload) ?
           RECEIVER_SETTINGS_OK : RECEIVER_SETTINGS_IO_ERROR;
}

enum receiver_settings_status receiver_settings_save_checkpoint(int64_t local_unix_seconds) {
    const int64_t rtc_epoch_difference = 631152000;
    if(local_unix_seconds < -rtc_epoch_difference ||
       local_unix_seconds > (int64_t)UINT32_MAX - rtc_epoch_difference)
        return RECEIVER_SETTINGS_INVALID;
    uint32_t rtc_seconds = (uint32_t)(local_unix_seconds + rtc_epoch_difference);
    struct flash_partition *partition = calloc(1, sizeof(*partition));
    if(!partition)
        return RECEIVER_SETTINGS_IO_ERROR;
    enum receiver_settings_status status = inspect_partition(partition, FLASHROM_PT_BLOCK_1);
    if(status == RECEIVER_SETTINGS_OK)
        status = save_checkpoint(partition, rtc_seconds);
    free(partition);
    return status;
}

