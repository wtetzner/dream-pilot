#include <dc/cdrom.h>
#include <dc/g1ata.h>
#include <kos/mutex.h>
#include <kos/thread.h>
#include <kos/timer.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "gdemu.h"
#include "gdrom_command.h"

enum {
    ATA_ALT_STATUS = 0xa05f7018,
    ATA_DATA = 0xa05f7080,
    ATA_FEATURES = 0xa05f7084,
    ATA_BYTE_COUNT_LOW = 0xa05f7090,
    ATA_BYTE_COUNT_HIGH = 0xa05f7094,
    ATA_STATUS = 0xa05f709c,
    ATA_COMMAND = ATA_STATUS,
    GD_IRQ_STATUS = 0xa05f6904,
    ATA_BUSY = 0x80,
    ATA_DRQ = 0x08,
    ATA_ERR = 0x01,
    ATA_PACKET = 0xa0,
    GD_COMMAND_IRQ = 1,
    GDEMU_PACKET = 0x52,
    GDEMU_SET_IMAGE = 0x82,
    PACKET_TIMEOUT_MS = 2000,
    MEDIA_TIMEOUT_MS = 15000,
    READ_TIMEOUT_MS = 5000,
    SECTOR_SIZE = 2048,
    MAX_ISO_DIRECTORY = 4 * 1024 * 1024,
    MAX_CATALOG_SIZE = 4 * 1024 * 1024,
    MAX_ARTWORK_ENTRIES = 9998,
    COVER_CACHE_SLOTS = 24,
};

struct artwork_index_entry {
    uint32_t game_index;
    uint32_t data_offset;
};

struct cover_cache_slot {
    bool valid;
    size_t game_index;
    uint32_t stamp;
    uint8_t data[GDEMU_COVER_VQ_BYTES];
};

static bool available;
static bool native_catalog;
struct catalog {
    struct gdemu_game *games;
    size_t game_count, game_capacity;
    char **collections;
    size_t collection_count, collection_capacity;
};

static struct catalog catalog;
static const char *catalog_error = "GDEMU not detected.";
static mutex_t artwork_lock = MUTEX_INITIALIZER;
static uint32_t artwork_fad;
static uint32_t artwork_size;
static size_t artwork_entry_bytes;
static struct artwork_index_entry *artwork_index;
static size_t artwork_count;
static struct cover_cache_slot cover_cache[COVER_CACHE_SLOTS];
static uint32_t cover_cache_clock;

static uint8_t in8(uint32_t address) {
    return *(volatile uint8_t *)(uintptr_t)address;
}

static uint16_t in16(uint32_t address) {
    return *(volatile uint16_t *)(uintptr_t)address;
}

static uint32_t in32(uint32_t address) {
    return *(volatile uint32_t *)(uintptr_t)address;
}

static void out8(uint32_t address, uint8_t value) {
    *(volatile uint8_t *)(uintptr_t)address = value;
}

static void out16(uint32_t address, uint16_t value) {
    *(volatile uint16_t *)(uintptr_t)address = value;
}

/* GDEMU's vendor packet 0x52 exposes a read-only version query and a disc
   selection command. Packet format documented by openMenu's gdemu_sdk.c:
   https://github.com/megavolt85/openmenu/blob/master/backend/gdemu_sdk.c */
static bool wait_status(uint8_t mask, uint8_t expected, uint64_t deadline) {
    while(timer_ms_gettime64() < deadline) {
        uint8_t status = in8(ATA_ALT_STATUS);
        if((status & mask) == expected)
            return true;
        if(expected == ATA_DRQ && !(status & ATA_BUSY) && (status & ATA_ERR))
            return false;
        thd_pass();
    }
    return false;
}

static bool wait_packet_irq(uint64_t deadline) {
    while(timer_ms_gettime64() < deadline) {
        if(in32(GD_IRQ_STATUS) & GD_COMMAND_IRQ)
            return true;
        thd_pass();
    }
    return false;
}

static bool send_packet(const uint8_t packet[12], uint8_t *reply, size_t reply_size) {
    if(g1_ata_mutex_lock() < 0)
        return false;

    bool ok = false;
    const uint64_t deadline = timer_ms_gettime64() + PACKET_TIMEOUT_MS;
    if(!wait_status(ATA_BUSY | ATA_DRQ, 0, deadline))
        goto done;

    g1_ata_select_device(G1_ATA_MASTER);
    /* Reading the status register acknowledges the previous ATA interrupt. */
    (void)in8(ATA_STATUS);
    out8(ATA_FEATURES, 0);
    out8(ATA_COMMAND, ATA_PACKET);
    if(!wait_status(ATA_BUSY | ATA_DRQ, ATA_DRQ, deadline))
        goto done;
    if(in8(ATA_STATUS) & ATA_ERR)
        goto done;

    for(size_t i = 0; i < 12; i += 2)
        out16(ATA_DATA, (uint16_t)(packet[i] | (uint16_t)packet[i + 1] << 8));

    if(!wait_packet_irq(deadline))
        goto done;
    uint8_t status = in8(ATA_STATUS);
    if(status & ATA_ERR)
        goto done;

    if(reply != NULL) {
        if(!(status & ATA_DRQ))
            goto done;
        unsigned length = (unsigned)in8(ATA_BYTE_COUNT_LOW) |
                          (unsigned)in8(ATA_BYTE_COUNT_HIGH) << 8;
        /* Drain the device's announced reply even if it is unexpected. */
        for(unsigned i = 0; i < length; i += 2) {
            uint16_t word = in16(ATA_DATA);
            if(i < reply_size)
                reply[i] = (uint8_t)word;
            if(i + 1 < length && i + 1 < reply_size)
                reply[i + 1] = (uint8_t)(word >> 8);
        }
        if(!wait_packet_irq(deadline))
            goto done;
        status = in8(ATA_STATUS);
        if(length != reply_size)
            goto done;
    }
    ok = (status & (ATA_BUSY | ATA_DRQ | ATA_ERR)) == 0;

done:
    g1_ata_mutex_unlock();
    return ok;
}

const char *gdemu_mount(unsigned slot, char *message, size_t message_size,
                        void (*progress)(const char *)) {
    if(!available)
        return "GDEMU not detected.";
    if(slot == 0 || slot > GDEMU_MAX_SLOT)
        return "Invalid GDEMU slot.";

    if(progress)
        progress("Selecting GDEMU image...");
    const uint8_t request[12] = {GDEMU_PACKET, GDEMU_SET_IMAGE,
                                 (uint8_t)slot, (uint8_t)(slot >> 8)};
    if(!send_packet(request, NULL, 0))
        return "Could not select GDEMU image.";

    /* GDEMU exposes drive-open and busy intervals after changing images.
       Retry INIT within a fixed deadline, including repeated disc changes. */
    const uint64_t deadline = timer_ms_gettime64() + MEDIA_TIMEOUT_MS;
    int init_result = -1;
    int mode_result = -1;
    bool mode_attempted = false;
    while(timer_ms_gettime64() < deadline) {
        uint32_t remaining = (uint32_t)(deadline - timer_ms_gettime64());
        if(remaining == 0 || remaining > MEDIA_TIMEOUT_MS)
            break;
        if(progress)
            progress("Initializing selected disc...");
        init_result = gdrom_command(CD_CMD_INIT, NULL, remaining);
        if(init_result == ERR_TIMEOUT)
            break;
        if(init_result == ERR_OK) {
            if(progress)
                progress("Configuring disc sector mode...");
            mode_attempted = true;
            mode_result = cdrom_change_datatype(CDROM_READ_DEFAULT, -1, SECTOR_SIZE);
            /* Successful initialization and sector mode selection establish
               readiness, even if the current drive status is transient. */
            if(mode_result == ERR_OK)
                return NULL;
        }
        thd_sleep(20);
    }

    int status = -1, type = -1;
    int status_result = cdrom_get_status(&status, &type);
    char mode[24] = "";
    if(mode_attempted)
        snprintf(mode, sizeof(mode), ", mode=%d", mode_result);
    if(status_result != ERR_OK)
        snprintf(message, message_size,
                 "GDEMU slot %02u not ready (init=%d%s, drive query=%d).",
                 slot, init_result, mode, status_result);
    else
        snprintf(message, message_size,
                 "GDEMU slot %02u not ready (init=%d%s, drive=%d, type=%d).",
                 slot, init_result, mode, status, type);
    return message;
}

int gdemu_read_sectors(void *buffer, uint32_t fad, size_t count) {
    if(!count || ((uintptr_t)buffer & 1u) || count > UINT32_MAX - fad)
        return ERR_SYS;
    cd_read_params_t params = { .start_sec = fad, .num_sec = count, .buffer = buffer };
    return gdrom_command(CD_CMD_PIOREAD, &params, READ_TIMEOUT_MS);
}

static int session_in_area(bool high, uint32_t *fad) {
    cd_toc_t toc;
    cd_cmd_toc_params_t request = { .area = high ? CD_AREA_HIGH : CD_AREA_LOW, .buffer = &toc };
    int result = gdrom_command(CD_CMD_GETTOC2, &request, READ_TIMEOUT_MS);
    if(result != ERR_OK)
        return result;
    unsigned first = TOC_TRACK(toc.first), last = TOC_TRACK(toc.last);
    if(first < 1 || last > 99 || first > last)
        return ERR_SYS;
    if(high) {
        /* GD-ROM's boot data begins at the first high-density data track,
           even when additional data tracks follow audio tracks. */
        for(unsigned track = first; track <= last; ++track) {
            uint32_t entry = toc.entry[track - 1];
            if(TOC_CTRL(entry) & 4u) {
                *fad = TOC_LBA(entry);
                return *fad != 0 ? ERR_OK : ERR_SYS;
            }
        }
        return ERR_SYS;
    }
    *fad = cdrom_locate_data_track(&toc);
    return *fad != 0 ? ERR_OK : ERR_SYS;
}

int gdemu_disc_session(uint32_t *fad) {
    int type;
    if(cdrom_get_status(NULL, &type) != ERR_OK)
        return ERR_SYS;
    return session_in_area(type == CD_GDROM, fad);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool iso_name_matches(const uint8_t *isofn, size_t size, const char *name) {
    size_t length = 0;
    while(length < size && isofn[length] != ';')
        ++length;
    if(length && isofn[length - 1] == '.')
        --length;
    return strlen(name) == length && !strncasecmp((const char *)isofn, name, length);
}

/* Minimal read-only root directory lookup. Dreamcast ISO9660 extents refer to
   absolute CD LBAs (as in KOS fs_iso9660), with a 150-frame pregap to get FAD. */
static bool find_file(uint32_t session, const char *name, uint32_t *fad, uint32_t *size) {
    uint8_t sector[SECTOR_SIZE] __attribute__((aligned(32)));
    bool primary = false;
    for(unsigned i = 16; i < 48; ++i) {
        if(gdemu_read_sectors(sector, session + i, 1) != ERR_OK ||
           memcmp(sector + 1, "CD001", 5) || sector[6] != 1)
            return false;
        if(sector[0] == 1) {
            primary = true;
            break;
        }
        if(sector[0] == 255)
            break;
    }
    if(!primary || sector[156] < 34)
        return false;
    uint32_t root_lba = read_le32(sector + 158);
    uint32_t root_size = read_le32(sector + 166);
    if(root_size == 0 || root_size > MAX_ISO_DIRECTORY ||
       root_lba > UINT32_MAX - 150u - (root_size + SECTOR_SIZE - 1) / SECTOR_SIZE)
        return false;
    for(uint32_t offset = 0; offset < root_size; offset += SECTOR_SIZE) {
        if(gdemu_read_sectors(sector, root_lba + 150 + offset / SECTOR_SIZE, 1) != ERR_OK)
            return false;
        size_t limit = root_size - offset < SECTOR_SIZE ? root_size - offset : SECTOR_SIZE;
        for(size_t pos = 0; pos < limit && sector[pos] != 0;) {
            const uint8_t *entry = sector + pos;
            size_t record_length = entry[0];
            if(record_length < 34 || record_length > limit - pos ||
               entry[32] > record_length - 33)
                return false;
            /* Exclude directories, interleaved files, and multi-extent files. */
            if(!(entry[25] & (2u | 128u)) && !entry[26] && !entry[27] &&
               iso_name_matches(entry + 33, entry[32], name)) {
                uint32_t lba = read_le32(entry + 2);
                if(lba > UINT32_MAX - 150u - entry[1])
                    return false;
                uint32_t start = lba + 150 + entry[1];
                uint32_t bytes = read_le32(entry + 10);
                if((uint64_t)start + ((uint64_t)bytes + SECTOR_SIZE - 1) / SECTOR_SIZE > UINT32_MAX)
                    return false;
                *fad = start;
                *size = bytes;
                return true;
            }
            pos += record_length;
        }
    }
    return false;
}

bool gdemu_disc_file(const char *name, uint32_t *fad, uint32_t *size) {
    uint32_t session;
    return gdemu_disc_session(&session) == ERR_OK && find_file(session, name, fad, size);
}

static char *trim(char *line) {
    while(isspace((unsigned char)*line))
        ++line;
    size_t length = strlen(line);
    while(length && isspace((unsigned char)line[length - 1]))
        line[--length] = '\0';
    return line;
}

static int compare_slots(const void *a, const void *b) {
    const struct gdemu_game *left = a;
    const struct gdemu_game *right = b;
    return (int)left->slot - (int)right->slot;
}

static int compare_u16(const void *a, const void *b) {
    uint16_t left = *(const uint16_t *)a;
    uint16_t right = *(const uint16_t *)b;
    return (int)left - (int)right;
}

static void free_catalog(struct catalog *data) {
    for(size_t i = 0; i < data->game_count; ++i) {
        free(data->games[i].collections);
        free(data->games[i].discs);
    }
    for(size_t i = 0; i < data->collection_count; ++i)
        free(data->collections[i]);
    free(data->games);
    free(data->collections);
    memset(data, 0, sizeof(*data));
}

static struct gdemu_disc *add_disc(struct gdemu_game *game) {
    if(game->disc_count >= GDEMU_MAX_DISCS)
        return NULL;
    void *next = realloc(game->discs, (game->disc_count + 1) * sizeof(*game->discs));
    if(!next)
        return NULL;
    game->discs = next;
    struct gdemu_disc *disc = &game->discs[game->disc_count++];
    memset(disc, 0, sizeof(*disc));
    return disc;
}

static struct gdemu_game *add_game(struct catalog *data) {
    if(data->game_count == data->game_capacity) {
        size_t capacity = data->game_capacity ? data->game_capacity * 2 : 32;
        if(capacity > GDEMU_MAX_SLOT - 1u)
            capacity = GDEMU_MAX_SLOT - 1u;
        if(data->game_count == capacity)
            return NULL;
        void *new_games = realloc(data->games, capacity * sizeof(*data->games));
        if(!new_games)
            return NULL;
        data->games = new_games;
        data->game_capacity = capacity;
    }
    struct gdemu_game *entry = &data->games[data->game_count++];
    memset(entry, 0, sizeof(*entry));
    return entry;
}

static bool commit_catalog(struct catalog *data) {
    if(data->game_count) {
        size_t total_slots = 0;
        for(size_t i = 0; i < data->game_count; ++i) {
            struct gdemu_game *g = &data->games[i];
            if(!g->title[0])
                return false;
            if(g->discs && g->disc_count > 0) {
                for(size_t d = 0; d < g->disc_count; ++d) {
                    if(g->discs[d].slot < 2 || g->discs[d].slot > GDEMU_MAX_SLOT)
                        return false;
                    if(!g->discs[d].disc)
                        g->discs[d].disc = (uint8_t)(d + 1);
                }
                g->slot = g->discs[0].slot;
                if(g->disc_count == 1) {
                    free(g->discs);
                    g->discs = NULL;
                }
                total_slots += g->disc_count;
            }
            else {
                if(g->slot < 2 || g->slot > GDEMU_MAX_SLOT)
                    return false;
                g->disc_count = 1;
                total_slots += 1;
            }
        }
        qsort(data->games, data->game_count, sizeof(*data->games), compare_slots);
        uint16_t *seen = malloc(total_slots * sizeof(*seen));
        if(!seen)
            return false;
        size_t pos = 0;
        for(size_t i = 0; i < data->game_count; ++i) {
            size_t dc = gdemu_game_disc_count(&data->games[i]);
            for(size_t d = 0; d < dc; ++d)
                seen[pos++] = gdemu_game_disc_slot(&data->games[i], d);
        }
        qsort(seen, total_slots, sizeof(*seen), compare_u16);
        bool dup = false;
        for(size_t i = 1; i < total_slots; ++i)
            if(seen[i - 1] == seen[i]) {
                dup = true;
                break;
            }
        free(seen);
        if(dup)
            return false;
    }
    free_catalog(&catalog);
    catalog = *data;
    return true;
}

static bool add_collection(struct catalog *data, struct gdemu_game *game, const char *name) {
    size_t index = 0;
    while(index < data->collection_count && strcmp(data->collections[index], name))
        ++index;
    if(index == data->collection_count) {
        if(index >= UINT16_MAX)
            return false;
        if(index == data->collection_capacity) {
            size_t capacity = index ? index * 2 : 16;
            void *names = realloc(data->collections, capacity * sizeof(*data->collections));
            if(!names)
                return false;
            data->collections = names;
            data->collection_capacity = capacity;
        }
        data->collections[index] = strdup(name);
        if(!data->collections[index])
            return false;
        ++data->collection_count;
    }
    for(size_t i = 0; i < game->collection_count; ++i)
        if(game->collections[i] == index)
            return true;
    void *indices = realloc(game->collections, (game->collection_count + 1) * sizeof(*game->collections));
    if(!indices)
        return false;
    game->collections = indices;
    game->collections[game->collection_count++] = (uint16_t)index;
    return true;
}

/* Both legacy formats use numbered .name entries. LIST.INI puts them in
   [GDMENU], OPENMENU.INI puts them in [ITEMS]. Ignore display-only metadata,
   including num_items (which has varied between card manager versions). */
static bool parse_catalog(char *data, bool openmenu) {
    struct catalog parsed = {0};
    bool section_seen = false, names = false;
    if(data[0] && !strncmp(data, "\xef\xbb\xbf", 3))
        data += 3;

    char *save;
    for(char *line = strtok_r(data, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        line = trim(line);
        if(line[0] == '[') {
            names = !strcasecmp(line, openmenu ? "[ITEMS]" : "[GDMENU]");
            if(names)
                section_seen = true;
            continue;
        }
        if(!names || !isdigit((unsigned char)line[0]))
            continue;
        char *suffix;
        unsigned long slot = strtoul(line, &suffix, 10);
        if(strncasecmp(suffix, ".name", 5) || slot <= 1 || slot > GDEMU_MAX_SLOT)
            continue;
        char *title = suffix + 5;
        while(isspace((unsigned char)*title))
            ++title;
        if(*title != '=')
            continue;
        title = trim(title + 1);
        if(!*title)
            continue;
        struct gdemu_game *entry = add_game(&parsed);
        if(!entry)
            goto fail;
        entry->slot = (uint16_t)slot;
        size_t length = 0;
        while(title[length] && length < sizeof(entry->title) - 1) {
            unsigned char c = (unsigned char)title[length];
            entry->title[length++] = (char)(c < 32 || c == 127 ? ' ' : c);
        }
        while(length && entry->title[length - 1] == ' ')
            --length;
        entry->title[length] = '\0';
        if(!length)
            --parsed.game_count;
    }
    if(section_seen && commit_catalog(&parsed))
        return true;
fail:
    free_catalog(&parsed);
    return false;
}

/* The version 1 catalog uses a deliberately small subset of TOML: one
   version, game tables, strings, decimal integers, booleans and string arrays.
   The host writes this representation with standard TOML serialization. */
static void skip_space(const char **p) {
    while(**p == ' ' || **p == '\t')
        ++*p;
}

static void skip_comment(const char **p) {
    if(**p == '#')
        while(**p && **p != '\n')
            ++*p;
}

static void skip_trivia(const char **p) {
    for(;;) {
        while(isspace((unsigned char)**p))
            ++*p;
        if(**p != '#')
            return;
        skip_comment(p);
    }
}

static bool end_of_line(const char **p) {
    skip_space(p);
    skip_comment(p);
    if(**p == '\r')
        ++*p;
    if(**p == '\n') {
        ++*p;
        return true;
    }
    return **p == '\0';
}

static bool take(const char **p, const char *token) {
    size_t size = strlen(token);
    if(strncmp(*p, token, size))
        return false;
    *p += size;
    return true;
}

static bool decimal(const char **p, unsigned *value) {
    if(!isdigit((unsigned char)**p))
        return false;
    unsigned n = 0;
    while(isdigit((unsigned char)**p)) {
        n = n * 10 + (unsigned)(*(*p)++ - '0');
        if(n > GDEMU_MAX_SLOT)
            return false;
    }
    *value = n;
    return true;
}

static int hex_digit(unsigned char c) {
    if(c >= '0' && c <= '9')
        return c - '0';
    c = (unsigned char)tolower(c);
    if(c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool unicode_escape(const char **p, unsigned digits, char **out, const char *end) {
    uint32_t value = 0;
    for(unsigned i = 0; i < digits; ++i) {
        int nibble = hex_digit((unsigned char)**p);
        if(nibble < 0)
            return false;
        ++*p;
        value = value * 16 + (unsigned)nibble;
    }
    if(value < 32 || (value >= 127 && value <= 159) ||
       (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
        return false;
    unsigned count = value < 0x80 ? 1 : value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;
    if(end - *out < (ptrdiff_t)count)
        return false;
    static const unsigned char prefixes[] = {0, 0, 0xc0, 0xe0, 0xf0};
    for(unsigned i = count; i > 1; --i) {
        (*out)[i - 1] = (char)(0x80 | (value & 0x3f));
        value >>= 6;
    }
    (*out)[0] = (char)(prefixes[count] | value);
    *out += count;
    return true;
}

static bool catalog_string_buf(const char **p, char *result, size_t capacity, bool allow_empty) {
    char quote = *(*p)++;
    if(quote != '"' && quote != '\'')
        return false;
    char *out = result;
    const char *end = result + capacity - 1;
    while(**p && **p != quote) {
        unsigned char c = (unsigned char)*(*p)++;
        if(c == '\\' && quote == '"') {
            c = (unsigned char)*(*p)++;
            if(c == 'u' || c == 'U') {
                if(!unicode_escape(p, c == 'u' ? 4 : 8, &out, end))
                    return false;
                continue;
            }
            /* Text labels cannot contain control characters. */
            if(c != '\\' && c != '"')
                return false;
        }
        if(out == end || c < 32 || c == 127)
            return false;
        *out++ = (char)c;
    }
    if(**p != quote)
        return false;
    ++*p;
    *out = '\0';
    if(allow_empty)
        return true;
    return *result && strspn(result, " ") != strlen(result);
}

static bool catalog_string(const char **p, char result[GDEMU_TITLE_SIZE]) {
    return catalog_string_buf(p, result, GDEMU_TITLE_SIZE, false);
}

static bool collection_array(const char **p, struct catalog *data, struct gdemu_game *game) {
    if(!take(p, "["))
        return false;
    skip_trivia(p);
    while(**p != ']') {
        char name[GDEMU_TITLE_SIZE];
        if(!catalog_string(p, name) || !add_collection(data, game, name))
            return false;
        skip_trivia(p);
        if(**p == ']')
            break;
        if(!take(p, ","))
            return false;
        skip_trivia(p);
    }
    return take(p, "]");
}

static bool is_catalog_template(const char *text) {
    return strncmp(text, "# DreamPilot empty template", sizeof("# DreamPilot empty template") - 1) == 0 ||
           strncmp(text, "# VMU Bridge empty template", sizeof("# VMU Bridge empty template") - 1) == 0;
}

static bool parse_peripherals_hex(const char *text, uint32_t *out) {
    if(!text || !text[0])
        return false;
    size_t len = strlen(text);
    if(len > 8)
        return false;
    uint32_t value = 0;
    for(size_t i = 0; i < len; ++i) {
        int digit = hex_digit((unsigned char)text[i]);
        if(digit < 0)
            return false;
        value = (value << 4) | (uint32_t)digit;
    }
    *out = value;
    return true;
}

static bool parse_toml(const char *p) {
    enum {
        GAME_SLOT = 1u << 0,
        GAME_TITLE = 1u << 1,
        GAME_FAVORITE = 1u << 2,
        GAME_COLLECTIONS = 1u << 3,
        GAME_PRODUCT_ID = 1u << 4,
        GAME_REGION = 1u << 5,
        GAME_COVER = 1u << 6,
        GAME_VERSION = 1u << 7,
        GAME_RELEASE_DATE = 1u << 8,
        GAME_MAKER = 1u << 9,
        GAME_PERIPHERALS = 1u << 10,
        GAME_VGA = 1u << 11,
        GAME_WINCE = 1u << 12,
        GAME_FORCE_VGA = 1u << 13,
        GAME_FAST_BOOT = 1u << 14,
        DISC_SLOT = 1,
        DISC_NUMBER = 2,
        DISC_LABEL = 4,
    };
    struct catalog parsed = {0};
    struct gdemu_game *game = NULL;
    struct gdemu_disc *disc = NULL;
    unsigned version = 0;
    bool empty_games = false;
    unsigned fields = 0, disc_fields = 0;
    /* A UTF-8 BOM is sometimes added by text editors. */
    (void)take(&p, "\xef\xbb\xbf");
    /* The base receiver has space reserved for a generated catalog. If the
       placeholder is untouched, look for a real catalog on the menu disc. */
    if(is_catalog_template(p))
        return false;
    skip_trivia(&p);
    while(*p) {
        if(take(&p, "[[games.discs]]")) {
            if(version < 2 || !game || (fields & GAME_SLOT) || !(disc = add_disc(game)))
                goto fail;
            disc_fields = 0;
        }
        else if(take(&p, "[[games]]")) {
            if(!version || empty_games || !(game = add_game(&parsed)))
                goto fail;
            disc = NULL;
            fields = 0;
            disc_fields = 0;
        }
        else {
            const char *key = p;
            while(isalnum((unsigned char)*p) || *p == '_')
                ++p;
            size_t length = p - key;
            skip_space(&p);
            if(!take(&p, "="))
                goto fail;
            skip_space(&p);
            if(!game) {
                if(length == 7 && !strncmp(key, "version", length) && !version) {
                    unsigned value;
                    if(!decimal(&p, &value) || (value != 1 && value != 2))
                        goto fail;
                    version = value;
                }
                else if(length == 5 && !strncmp(key, "games", length) && !empty_games) {
                    if(!take(&p, "["))
                        goto fail;
                    skip_trivia(&p);
                    if(!take(&p, "]"))
                        goto fail;
                    empty_games = true;
                }
                else
                    goto fail;
            }
            else if(disc) {
                if(length == 4 && !strncmp(key, "slot", length) && !(disc_fields & DISC_SLOT)) {
                    unsigned slot;
                    if(!decimal(&p, &slot) || slot < 2)
                        goto fail;
                    disc->slot = (uint16_t)slot;
                    disc_fields |= DISC_SLOT;
                }
                else if(length == 4 && !strncmp(key, "disc", length) && !(disc_fields & DISC_NUMBER)) {
                    unsigned num;
                    if(!decimal(&p, &num) || num < 1 || num > GDEMU_MAX_DISCS)
                        goto fail;
                    disc->disc = (uint8_t)num;
                    disc_fields |= DISC_NUMBER;
                }
                else if(length == 5 && !strncmp(key, "label", length) && !(disc_fields & DISC_LABEL)) {
                    if(!catalog_string_buf(&p, disc->label, sizeof(disc->label), true))
                        goto fail;
                    disc_fields |= DISC_LABEL;
                }
                else
                    goto fail;
            }
            else if(length == 4 && !strncmp(key, "slot", length) &&
                    !(fields & GAME_SLOT) && !game->disc_count) {
                unsigned slot;
                if(!decimal(&p, &slot) || slot < 2)
                    goto fail;
                game->slot = (uint16_t)slot;
                fields |= GAME_SLOT;
            }
            else if(length == 5 && !strncmp(key, "title", length) && !(fields & GAME_TITLE)) {
                if(!catalog_string(&p, game->title))
                    goto fail;
                fields |= GAME_TITLE;
            }
            else if(length == 10 && !strncmp(key, "product_id", length) && !(fields & GAME_PRODUCT_ID)) {
                if(!catalog_string_buf(&p, game->product_id, sizeof(game->product_id), true))
                    goto fail;
                fields |= GAME_PRODUCT_ID;
            }
            else if(length == 6 && !strncmp(key, "region", length) && !(fields & GAME_REGION)) {
                if(!catalog_string_buf(&p, game->region, sizeof(game->region), true))
                    goto fail;
                fields |= GAME_REGION;
            }
            else if(length == 5 && !strncmp(key, "cover", length) && !(fields & GAME_COVER)) {
                char ignore[GDEMU_TITLE_SIZE];
                if(!catalog_string_buf(&p, ignore, sizeof(ignore), true))
                    goto fail;
                fields |= GAME_COVER;
            }
            else if(length == 7 && !strncmp(key, "version", length) && !(fields & GAME_VERSION)) {
                if(!catalog_string_buf(&p, game->version, sizeof(game->version), true))
                    goto fail;
                fields |= GAME_VERSION;
            }
            else if(length == 12 && !strncmp(key, "release_date", length) && !(fields & GAME_RELEASE_DATE)) {
                if(!catalog_string_buf(&p, game->release_date, sizeof(game->release_date), true))
                    goto fail;
                fields |= GAME_RELEASE_DATE;
            }
            else if(length == 5 && !strncmp(key, "maker", length) && !(fields & GAME_MAKER)) {
                if(!catalog_string_buf(&p, game->maker, sizeof(game->maker), true))
                    goto fail;
                fields |= GAME_MAKER;
            }
            else if(length == 11 && !strncmp(key, "peripherals", length) && !(fields & GAME_PERIPHERALS)) {
                char hex[16];
                if(!catalog_string_buf(&p, hex, sizeof(hex), true))
                    goto fail;
                if(hex[0]) {
                    uint32_t mask = 0;
                    if(!parse_peripherals_hex(hex, &mask))
                        goto fail;
                    game->peripherals = mask;
                    game->has_peripherals = true;
                    if(game->vga == GDEMU_VGA_UNKNOWN)
                        game->vga = (mask & GDEMU_PERIPH_VGA) ? GDEMU_VGA_YES : GDEMU_VGA_NO;
                    if(mask & GDEMU_PERIPH_WINCE)
                        game->wince = true;
                }
                fields |= GAME_PERIPHERALS;
            }
            else if(length == 3 && !strncmp(key, "vga", length) && !(fields & GAME_VGA)) {
                if(take(&p, "true"))
                    game->vga = GDEMU_VGA_YES;
                else if(take(&p, "false"))
                    game->vga = GDEMU_VGA_NO;
                else
                    goto fail;
                fields |= GAME_VGA;
            }
            else if(length == 5 && !strncmp(key, "wince", length) && !(fields & GAME_WINCE)) {
                if(take(&p, "true"))
                    game->wince = true;
                else if(!take(&p, "false"))
                    goto fail;
                fields |= GAME_WINCE;
            }
            else if(length == 9 && !strncmp(key, "force_vga", length) && !(fields & GAME_FORCE_VGA)) {
                if(take(&p, "true"))
                    game->force_vga = GDEMU_FORCE_VGA_ON;
                else if(take(&p, "false"))
                    game->force_vga = GDEMU_FORCE_VGA_OFF;
                else
                    goto fail;
                fields |= GAME_FORCE_VGA;
            }
            else if(length == 9 && !strncmp(key, "fast_boot", length) && !(fields & GAME_FAST_BOOT)) {
                if(take(&p, "true"))
                    game->fast_boot = GDEMU_FAST_BOOT_ON;
                else if(take(&p, "false"))
                    game->fast_boot = GDEMU_FAST_BOOT_OFF;
                else
                    goto fail;
                fields |= GAME_FAST_BOOT;
            }
            else if(length == 8 && !strncmp(key, "favorite", length) && !(fields & GAME_FAVORITE)) {
                if(take(&p, "true"))
                    game->favorite = true;
                else if(!take(&p, "false"))
                    goto fail;
                fields |= GAME_FAVORITE;
            }
            else if(length == 11 && !strncmp(key, "collections", length) && !(fields & GAME_COLLECTIONS)) {
                if(!collection_array(&p, &parsed, game))
                    goto fail;
                fields |= GAME_COLLECTIONS;
            }
            else
                goto fail;
        }
        if(!end_of_line(&p))
            goto fail;
        skip_trivia(&p);
    }
    if(version && commit_catalog(&parsed))
        return true;
fail:
    free_catalog(&parsed);
    return false;
}

static void clear_artwork(void) {
    mutex_lock(&artwork_lock);
    free(artwork_index);
    artwork_index = NULL;
    artwork_count = 0;
    artwork_fad = 0;
    artwork_size = 0;
    artwork_entry_bytes = 0;
    memset(cover_cache, 0, sizeof(cover_cache));
    cover_cache_clock = 0;
    mutex_unlock(&artwork_lock);
}

static void load_artwork_index(uint32_t session) {
    clear_artwork();
    uint32_t fad, size;
    if(!find_file(session, "ARTWORK.BIN", &fad, &size) || size < 16)
        return;
    uint8_t first[SECTOR_SIZE] __attribute__((aligned(32)));
    if(gdemu_read_sectors(first, fad, 1) != ERR_OK)
        return;
    size_t expected_entry_bytes = 0;
    if(memcmp(first, "DPART002", 8) == 0)
        expected_entry_bytes = GDEMU_COVER_VQ_BYTES;
    else if(memcmp(first, "DPART001", 8) == 0)
        expected_entry_bytes = GDEMU_COVER_V1_VQ_BYTES;
    else
        return;
    uint32_t count = read_le32(first + 8);
    uint32_t entry_size = read_le32(first + 12);
    if(entry_size != expected_entry_bytes || count == 0 || count > MAX_ARTWORK_ENTRIES)
        return;
    size_t table_bytes = 16u + (size_t)count * 8u;
    if(table_bytes > size)
        return;

    size_t sectors = (table_bytes + SECTOR_SIZE - 1u) / SECTOR_SIZE;
    uint8_t *raw = malloc(sectors * SECTOR_SIZE);
    if(!raw)
        return;
    memcpy(raw, first, SECTOR_SIZE);
    bool ok = true;
    for(size_t s = 1; s < sectors;) {
        size_t rem = sectors - s;
        size_t chunk = rem < 16 ? rem : 16;
        if(gdemu_read_sectors(raw + s * SECTOR_SIZE, fad + (uint32_t)s, chunk) != ERR_OK) {
            ok = false;
            break;
        }
        s += chunk;
    }
    if(!ok) {
        free(raw);
        return;
    }

    struct artwork_index_entry *entries = malloc(count * sizeof(*entries));
    if(!entries) {
        free(raw);
        return;
    }
    size_t valid = 0;
    for(uint32_t i = 0; i < count; ++i) {
        uint32_t game_idx = read_le32(raw + 16u + (size_t)i * 8u);
        uint32_t data_off = read_le32(raw + 20u + (size_t)i * 8u);
        if(game_idx >= catalog.game_count ||
           data_off < table_bytes ||
           data_off > size - expected_entry_bytes)
            continue;
        if(valid > 0 && entries[valid - 1].game_index >= game_idx)
            continue;
        entries[valid].game_index = game_idx;
        entries[valid].data_offset = data_off;
        catalog.games[game_idx].has_cover = true;
        ++valid;
    }
    free(raw);

    if(valid == 0) {
        free(entries);
        return;
    }
    mutex_lock(&artwork_lock);
    artwork_fad = fad;
    artwork_size = size;
    artwork_entry_bytes = expected_entry_bytes;
    artwork_index = entries;
    artwork_count = valid;
    mutex_unlock(&artwork_lock);
}

size_t gdemu_cover_vq_bytes(void) {
    mutex_lock(&artwork_lock);
    size_t bytes = artwork_entry_bytes;
    mutex_unlock(&artwork_lock);
    return bytes;
}

size_t gdemu_cached_cover_vq(size_t game_index, uint8_t out[GDEMU_COVER_VQ_BYTES]) {
    if(!out || !available || game_index >= catalog.game_count)
        return 0;
    mutex_lock(&artwork_lock);
    size_t entry_bytes = artwork_entry_bytes;
    if(!entry_bytes || entry_bytes > GDEMU_COVER_VQ_BYTES) {
        mutex_unlock(&artwork_lock);
        return 0;
    }
    for(size_t i = 0; i < COVER_CACHE_SLOTS; ++i) {
        if(cover_cache[i].valid && cover_cache[i].game_index == game_index) {
            cover_cache[i].stamp = ++cover_cache_clock;
            memcpy(out, cover_cache[i].data, entry_bytes);
            mutex_unlock(&artwork_lock);
            return entry_bytes;
        }
    }
    mutex_unlock(&artwork_lock);
    return 0;
}

size_t gdemu_read_cover_vq(size_t game_index, uint8_t out[GDEMU_COVER_VQ_BYTES]) {
    if(!out || !available || game_index >= catalog.game_count)
        return 0;
    mutex_lock(&artwork_lock);
    size_t entry_bytes = artwork_entry_bytes;
    if(!artwork_index || !artwork_count || !entry_bytes || entry_bytes > GDEMU_COVER_VQ_BYTES) {
        mutex_unlock(&artwork_lock);
        return 0;
    }
    for(size_t i = 0; i < COVER_CACHE_SLOTS; ++i) {
        if(cover_cache[i].valid && cover_cache[i].game_index == game_index) {
            cover_cache[i].stamp = ++cover_cache_clock;
            memcpy(out, cover_cache[i].data, entry_bytes);
            mutex_unlock(&artwork_lock);
            return entry_bytes;
        }
    }
    /* Binary search sorted artwork index. */
    size_t lo = 0, hi = artwork_count;
    uint32_t offset = 0;
    bool found = false;
    while(lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if(artwork_index[mid].game_index == game_index) {
            offset = artwork_index[mid].data_offset;
            found = true;
            break;
        }
        if(artwork_index[mid].game_index < game_index)
            lo = mid + 1;
        else
            hi = mid;
    }
    if(!found || offset > artwork_size - entry_bytes) {
        mutex_unlock(&artwork_lock);
        return 0;
    }

    uint32_t start_sec = offset / SECTOR_SIZE;
    size_t intra = offset % SECTOR_SIZE;
    uint32_t end_sec = (offset + (uint32_t)entry_bytes - 1u) / SECTOR_SIZE;
    size_t sec_count = (size_t)(end_sec - start_sec + 1u);
    if(sec_count > 10) {
        mutex_unlock(&artwork_lock);
        return 0;
    }

    static uint8_t sector_buf[10 * SECTOR_SIZE] __attribute__((aligned(32)));
    if(gdemu_read_sectors(sector_buf, artwork_fad + start_sec, sec_count) != ERR_OK) {
        mutex_unlock(&artwork_lock);
        return 0;
    }

    size_t victim = 0;
    for(size_t i = 0; i < COVER_CACHE_SLOTS; ++i) {
        if(!cover_cache[i].valid) {
            victim = i;
            break;
        }
        if(cover_cache[i].stamp < cover_cache[victim].stamp)
            victim = i;
    }
    cover_cache[victim].valid = true;
    cover_cache[victim].game_index = game_index;
    cover_cache[victim].stamp = ++cover_cache_clock;
    memcpy(cover_cache[victim].data, sector_buf + intra, entry_bytes);
    memcpy(out, cover_cache[victim].data, entry_bytes);
    mutex_unlock(&artwork_lock);
    return entry_bytes;
}

enum catalog_format { CATALOG_TOML, CATALOG_OPENMENU, CATALOG_GDMENU };

static bool read_catalog_file(uint32_t session, const char *name, enum catalog_format format) {
    uint32_t fad, size;
    if(!find_file(session, name, &fad, &size) || !size || size > MAX_CATALOG_SIZE)
        return false;
    uint8_t first[SECTOR_SIZE] __attribute__((aligned(32)));
    if(gdemu_read_sectors(first, fad, 1) != ERR_OK)
        return false;
    if(format == CATALOG_TOML && is_catalog_template((const char *)first))
        return false;
    size_t count = (size + SECTOR_SIZE - 1u) / SECTOR_SIZE;
    char *contents = malloc(count * SECTOR_SIZE + 3);
    if(!contents)
        return false;

    bool parsed = false;
    memcpy(contents, first, SECTOR_SIZE);
    size_t sectors = 1;
    while(sectors < count) {
        size_t remaining = count - sectors;
        size_t chunk = remaining < 16 ? remaining : 16;
        if(gdemu_read_sectors(contents + sectors * SECTOR_SIZE, fad + sectors, chunk) != ERR_OK)
            goto done;
        sectors += chunk;
    }
    memset(contents + size, '\0', 3);
    if(format == CATALOG_TOML && memchr(contents, '\0', size))
        goto done;
    parsed = format == CATALOG_TOML ? parse_toml(contents) :
             parse_catalog(contents, format == CATALOG_OPENMENU);
    if(parsed)
        native_catalog = format == CATALOG_TOML;

done:
    free(contents);
    return parsed;
}

static bool read_session_catalog(uint32_t session) {
    bool ok = read_catalog_file(session, "CATALOG.TOM", CATALOG_TOML) ||
              read_catalog_file(session, "DREAMPILOT.TOML", CATALOG_TOML) ||
              read_catalog_file(session, "DREAMPIL.TOM", CATALOG_TOML) ||
              read_catalog_file(session, "VMUBRIDGE.TOML", CATALOG_TOML) ||
              read_catalog_file(session, "VMUBRIDG.TOM", CATALOG_TOML) ||
              read_catalog_file(session, "OPENMENU.INI", CATALOG_OPENMENU) ||
              read_catalog_file(session, "LIST.INI", CATALOG_GDMENU);
    if(ok && native_catalog)
        load_artwork_index(session);
    return ok;
}

static bool read_catalog(void) {
    int type;
    if(cdrom_get_status(NULL, &type) != ERR_OK)
        return false;
    uint32_t session;
    if(type == CD_GDROM) {
        int result = session_in_area(true, &session);
        if(result == ERR_TIMEOUT)
            return false;
        if(result == ERR_OK && read_session_catalog(session))
            return true;
    }
    return session_in_area(false, &session) == ERR_OK && read_session_catalog(session);
}

void gdemu_init(void) {
    const uint8_t version_request[12] = {GDEMU_PACKET};
    uint8_t version[8];
    available = send_packet(version_request, version, sizeof(version));
    if(!available)
        return;

    /* Booting DreamPilot in another slot is safe: the program is already in
       RAM, and the card manager's generated list normally resides in slot 01. */
    char mount_message[128];
    if(read_catalog() || (!gdemu_mount(1, mount_message, sizeof(mount_message), NULL) && read_catalog()))
        catalog_error = NULL;
    else
        catalog_error = "No catalog found in GDEMU slot 01.";
}

bool gdemu_available(void) {
    return available;
}

bool gdemu_native_catalog(void) {
    return native_catalog;
}

const struct gdemu_game *gdemu_games(size_t *count) {
    *count = catalog.game_count;
    return catalog.games;
}

const char *gdemu_catalog_error(void) {
    return catalog_error;
}

const struct gdemu_game *gdemu_game_for_slot(uint16_t slot) {
    for(size_t i = 0; i < catalog.game_count; ++i) {
        size_t dc = gdemu_game_disc_count(&catalog.games[i]);
        for(size_t d = 0; d < dc; ++d)
            if(gdemu_game_disc_slot(&catalog.games[i], d) == slot)
                return &catalog.games[i];
    }
    return NULL;
}

bool gdemu_has_slot(uint16_t slot) {
    return gdemu_game_for_slot(slot) != NULL;
}

size_t gdemu_collection_count(void) {
    return catalog.collection_count;
}

const char *gdemu_collection_name(size_t index) {
    return catalog.collections[index];
}
