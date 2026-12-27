#include <arch/arch.h>
#include <kos/dbgio.h>
#include <kos/init.h>
#include <kos/irq.h>
#include <kos/mutex.h>
#include <kos/net.h>
#include <kos/thread.h>
#include <kos/timer.h>
#include <dc/fs_dcload.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/maple/keyboard.h>
#include <dc/modem/modem.h>
#include <dc/scif.h>
#include <dc/syscalls.h>
#include <dc/video.h>
#include <ppp/ppp.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "vmu_target.h"
#include "gdemu.h"
#include "disc_boot.h"
#include "receiver_ui.h"
#include "receiver_clock.h"
#include "receiver_settings.h"
#include "receiver_timezones.h"

KOS_INIT_FLAGS(INIT_DEFAULT | INIT_NET | INIT_QUIET);

enum {
    SERVER_PORT = 17421,
    PROTOCOL_VERSION = 2,
    DISCOVERY_TAG_SIZE = 8,
    DISCOVERY_SIZE = DISCOVERY_TAG_SIZE + 8,
    DISCOVERY_V4_HINT_SIZE = DISCOVERY_SIZE + 4,
    RECEIVER_ID_SIZE = 8,
    DISCOVERY_REPLY_SIZE = DISCOVERY_SIZE + RECEIVER_ID_SIZE,
    DISCOVERY_V4_HEADER_SIZE = DISCOVERY_REPLY_SIZE + 8 + 2,
    DISCOVERY_V4_MAX_SIZE = DISCOVERY_V4_HEADER_SIZE + RECEIVER_NAME_MAX + RECEIVER_HOSTNAME_MAX,
    SERIAL_BAUD = 57600,
    SERIAL_FRAME_SIZE = 512,
    SERIAL_FINAL = 0x8000,
    SERIAL_ACK = 0x06,
    SERIAL_FRAME_MS = 2000,
    SERIAL_TRANSFER_MS = 120000,
    REQUEST_TAG_SIZE = 4,
    FILE_PROTOCOL_VERSION = 1,
    LIST_REQUEST_SIZE = 8,
    READ_REQUEST_SIZE = 20,
    UPLOAD_REPLACE = 1,
    UPLOAD_DATA = 2,
    HEADER_SIZE = 28,
    BLOCK_SIZE = 512,
    MAX_GAME_SIZE = 128 * BLOCK_SIZE,
    TRANSFER_MS = 15000,
    MODEM_TRANSFER_MS = 120000,
    REPLY_MS = 2000,
};

struct request {
    unsigned port, slot;
    bool replace, data;
    uint32_t size, crc;
    char name[13];
};

struct slot_view {
    struct target_info info;
    unsigned generation;
    bool scanned;
    bool lcd_drawn;
};

static mutex_t io_lock = MUTEX_INITIALIZER;
static mutex_t status_lock = MUTEX_INITIALIZER;
static mutex_t request_lock = MUTEX_INITIALIZER;
static mutex_t settings_lock = MUTEX_INITIALIZER;
static mutex_t slot_cache_lock = MUTEX_INITIALIZER;
static struct slot_view slot_cache[4][2];
static unsigned active_requests;
static unsigned launch_slot;
static bool launch_pending;
static bool exiting_to_bios, exit_bios_pending;
static bool local_vmu_pending, local_vmu_finished;
static bool g_ethernet, g_modem, g_waiting_to_dial, g_serial;
static char observed_lan_ip[16];
static struct receiver_system_settings system_settings;
static enum receiver_settings_status system_settings_status = RECEIVER_SETTINGS_MISSING;
static bool system_settings_available;

/* The UI owns its selection. A worker gets a separate immutable request and
   publishes its results before the main thread changes the UI. */
static struct {
    struct receiver_ui_event event;
    struct target_file files[TARGET_MAX_FILES];
    size_t count;
    struct target_catalog catalog;
    struct target_file_details details;
    bool success, has_catalog;
    char message[128];
} local_vmu;
static char last_status[128] = "Starting receiver";
static uint8_t receiver_id[RECEIVER_ID_SIZE];
static uint64_t console_id;
static char console_id_hex[17];
static char console_name[RECEIVER_NAME_MAX + 1];
static char console_hostname[RECEIVER_HOSTNAME_MAX + 1];
static char ethernet_mac[18];

struct serial_stream {
    uint8_t frame[SERIAL_FRAME_SIZE + 6];
    size_t offset, remaining;
    size_t handshake_prefix;
    bool failed;
};

struct connection {
    int fd;
    struct serial_stream *serial;
    uint8_t *image;
    unsigned transfer_ms;
};

static void init_receiver_id(void) {
    const netif_t *ethernet = LIST_FIRST(net_get_if_list());
    uint64_t raw_cid = syscall_sysinfo_id();
    if(raw_cid != 0 && raw_cid != UINT64_MAX) {
        console_id = raw_cid;
        snprintf(console_id_hex, sizeof(console_id_hex), "%08X%08X",
                 (unsigned)(raw_cid >> 32), (unsigned)raw_cid);
    } else {
        console_id = 0;
        console_id_hex[0] = '\0';
    }
    uint64_t id = raw_cid ^ (uint64_t)time(NULL) ^ timer_ns_gettime64();
    ethernet_mac[0] = '\0';
    if(ethernet) {
        bool non_zero = false;
        for(size_t i = 0; i < sizeof(ethernet->mac_addr); ++i) {
            id ^= (uint64_t)ethernet->mac_addr[i] << (8 * i);
            if(ethernet->mac_addr[i] != 0)
                non_zero = true;
        }
        if(non_zero)
            snprintf(ethernet_mac, sizeof(ethernet_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)ethernet->mac_addr[0], (unsigned)ethernet->mac_addr[1],
                     (unsigned)ethernet->mac_addr[2], (unsigned)ethernet->mac_addr[3],
                     (unsigned)ethernet->mac_addr[4], (unsigned)ethernet->mac_addr[5]);
    }
    for(size_t i = 0; i < sizeof(receiver_id); ++i)
        receiver_id[i] = (uint8_t)(id >> (8 * (sizeof(receiver_id) - 1 - i)));
}

static void set_status(const char *message) {
    mutex_lock(&status_lock);
    snprintf(last_status, sizeof(last_status), "%s", message);
    mutex_unlock(&status_lock);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t crc32(const uint8_t *data, size_t size) {
    uint32_t crc = UINT32_MAX;
    for(size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for(unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}

static bool filename_byte(uint8_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ' ';
}

static const char *parse_request(const uint8_t header[HEADER_SIZE], struct request *out) {
    if(memcmp(header, "VMUP", REQUEST_TAG_SIZE) != 0 || header[4] != PROTOCOL_VERSION)
        return "Unsupported upload protocol. Update the receiver and uploader together.";
    if(header[5] >= 4 || header[6] < 1 || header[6] > 2)
        return "Use a controller slot from A1 to D2";
    if(header[7] & ~(UPLOAD_REPLACE | UPLOAD_DATA))
        return "Unsupported upload flags";
    out->data = (header[7] & UPLOAD_DATA) != 0;
    out->size = read_be32(header + 8);
    if(out->size % BLOCK_SIZE ||
       (out->data ? out->size < BLOCK_SIZE || out->size > TARGET_FILE_MAX
                  : out->size < 2 * BLOCK_SIZE || out->size > MAX_GAME_SIZE))
        return out->data ? "Expected 1 to 254 complete VMS data blocks"
                         : "Expected 2 to 128 complete VMS game blocks";
    out->port = header[5];
    out->slot = header[6];
    out->replace = (header[7] & UPLOAD_REPLACE) != 0;
    out->crc = read_be32(header + 12);
    bool ended = false;
    for(size_t i = 0; i < 12; ++i) {
        uint8_t c = header[16 + i];
        if(c == 0)
            ended = true;
        else if(ended || !filename_byte(c))
            return "Invalid VMU filename";
        out->name[i] = (char)c;
    }
    out->name[12] = '\0';
    size_t name_length = strlen(out->name);
    if(!name_length || out->name[name_length - 1] == ' ' ||
       !strcmp(out->name, ".") || !strcmp(out->name, ".."))
        return "Invalid VMU filename";
    return NULL;
}

static bool would_block(void) {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static bool tcp_receive_exact(int fd, void *dest, size_t remaining, uint64_t deadline) {
    uint8_t *next = dest;
    while(remaining && timer_ms_gettime64() < deadline) {
        ssize_t count = recv(fd, next, remaining, MSG_DONTWAIT);
        if(count > 0) {
            next += count;
            remaining -= (size_t)count;
        }
        else if(count < 0 && would_block())
            thd_sleep(10);
        else
            break;
    }
    return remaining == 0;
}

static bool tcp_send_exact(int fd, const void *source, size_t remaining, uint64_t deadline) {
    const uint8_t *next = source;
    while(remaining && timer_ms_gettime64() < deadline) {
        ssize_t count = send(fd, next, remaining, MSG_DONTWAIT);
        if(count > 0) {
            next += count;
            remaining -= (size_t)count;
        }
        else if(count < 0 && would_block())
            thd_sleep(10);
        else
            break;
    }
    return remaining == 0;
}

/* scif_read consumes the same ring buffer that the receive IRQ fills. */
static int serial_read_byte(void) {
    irq_mask_t mask = irq_disable();
    int byte = scif_read();
    irq_restore(mask);
    return byte;
}

static bool serial_receive_raw(uint8_t *bytes, size_t size, uint64_t deadline) {
    while(size && timer_ms_gettime64() < deadline) {
        int byte = serial_read_byte();
        if(byte >= 0) {
            *bytes++ = (uint8_t)byte;
            --size;
        }
        else if(would_block())
            thd_sleep(1);
        else
            return false;
    }
    return size == 0;
}

static bool serial_send_raw(const uint8_t *bytes, size_t size) {
    return scif_write_buffer(bytes, (int)size, 0) == (int)size;
}

static uint64_t serial_frame_deadline(uint64_t deadline) {
    uint64_t frame_deadline = timer_ms_gettime64() + SERIAL_FRAME_MS;
    return frame_deadline < deadline ? frame_deadline : deadline;
}

/* The sender waits for an ACK before sending more, so one frame fits in the
   KOS SCIF receive ring without requiring RTS/CTS. */
static bool serial_receive_frame(struct serial_stream *serial, uint64_t deadline) {
    uint8_t *frame = serial->frame;
    deadline = serial_frame_deadline(deadline);
    if(!serial_receive_raw(frame, 2, deadline))
        return false;
    size_t length = (size_t)frame[0] << 8 | frame[1];
    if(!length || length > SERIAL_FRAME_SIZE) {
        /* A new handshake can arrive after the host abandons a request. */
        if(frame[0] == 'V' && frame[1] == 'M')
            serial->handshake_prefix = 2;
        return false;
    }
    if(!serial_receive_raw(frame + 2, length + 4, deadline) ||
       crc32(frame, length + 2) != read_be32(frame + length + 2))
        return false;
    const uint8_t ack = SERIAL_ACK;
    if(!serial_send_raw(&ack, 1))
        return false;
    serial->offset = 2;
    serial->remaining = length;
    return true;
}

static bool receive_exact(struct connection *connection, void *dest, size_t remaining,
                          uint64_t deadline) {
    struct serial_stream *serial = connection->serial;
    if(!serial)
        return tcp_receive_exact(connection->fd, dest, remaining, deadline);
    uint8_t *next = dest;
    while(remaining) {
        if(!serial->remaining && !serial_receive_frame(serial, deadline)) {
            serial->failed = true;
            return false;
        }
        size_t count = remaining < serial->remaining ? remaining : serial->remaining;
        memcpy(next, serial->frame + serial->offset, count);
        serial->offset += count;
        serial->remaining -= count;
        remaining -= count;
        next += count;
    }
    return true;
}

static bool send_exact(struct connection *connection, const void *source, size_t remaining,
                       uint64_t deadline, bool final) {
    struct serial_stream *serial = connection->serial;
    if(!serial)
        return tcp_send_exact(connection->fd, source, remaining, deadline);

    /* Reject extra request bytes in the final frame before writing a reply. */
    if(serial->failed || serial->remaining)
        return false;
    const uint8_t *next = source;
    uint8_t *frame = serial->frame;
    while(remaining && timer_ms_gettime64() < deadline) {
        size_t count = remaining < SERIAL_FRAME_SIZE ? remaining : SERIAL_FRAME_SIZE;
        unsigned header = (unsigned)count | (final && count == remaining ? SERIAL_FINAL : 0);
        frame[0] = (uint8_t)(header >> 8);
        frame[1] = (uint8_t)header;
        memcpy(frame + 2, next, count);
        uint32_t crc = crc32(frame, count + 2);
        for(size_t i = 0; i < 4; ++i)
            frame[2 + count + i] = (uint8_t)(crc >> (8 * (3 - i)));
        uint8_t ack;
        if(!serial_send_raw(frame, count + 6) ||
           !serial_receive_raw(&ack, 1, serial_frame_deadline(deadline)))
            return false;
        if(ack != SERIAL_ACK) {
            if(ack == 'V')
                serial->handshake_prefix = 1;
            return false;
        }
        remaining -= count;
        next += count;
    }
    return remaining == 0;
}

static bool reply(struct connection *connection, bool ok, const char *message) {
    char line[384];
    size_t size = (size_t)snprintf(line, sizeof(line), "%s %.370s\n",
                                   ok ? "OK" : "ERR", message);
    unsigned timeout_ms = connection->transfer_ms == TRANSFER_MS ? REPLY_MS : 15000u;
    return send_exact(connection, line, size, timer_ms_gettime64() + timeout_ms, true);
}

static void send_binary_reply(struct connection *connection, const uint8_t *payload,
                              size_t size, const char *timeout_status) {
    char status[64];
    snprintf(status, sizeof(status), "OK %zu %08x\n", size, (unsigned)crc32(payload, size));
    uint64_t deadline = timer_ms_gettime64() + connection->transfer_ms +
                        (connection->transfer_ms == TRANSFER_MS ? 0 : size / 2);
    if(!send_exact(connection, status, strlen(status), deadline, size == 0) ||
       (size && !send_exact(connection, payload, size, deadline, true)))
        set_status(timeout_status);
}

static void handle_upload(struct connection *connection, const uint8_t header[HEADER_SIZE],
                          uint64_t deadline) {
    struct request req;
    const char *error = parse_request(header, &req);
    if(error) {
        reply(connection, false, error);
        return;
    }

    uint8_t *image = connection->image;
    unsigned generation = target_generation(req.port, req.slot);
    char message[128];
    snprintf(message, sizeof(message), "Receiving %s for %c%u", req.name, 'A' + req.port, req.slot);
    set_status(message);
    if(!receive_exact(connection, image, req.size, deadline)) {
        set_status("Upload incomplete or timed out");
        reply(connection, false, "Upload incomplete or timed out");
        return;
    }
    if(connection->serial && connection->serial->remaining) {
        set_status("Unexpected bytes after upload");
        return;
    }
    if(crc32(image, req.size) != req.crc) {
        set_status("Upload CRC mismatch");
        reply(connection, false, "Upload CRC mismatch");
        return;
    }

    snprintf(message, sizeof(message), "Writing %s to %c%u", req.name, 'A' + req.port, req.slot);
    set_status(message);
    mutex_lock(&io_lock);
    bool ok = target_install(req.port, req.slot, generation, req.name, image, req.size,
                             req.replace, req.data, message, sizeof(message));
    mutex_unlock(&io_lock);
    set_status(message);
    reply(connection, ok, message);
}

static void handle_file_request(struct connection *connection, const uint8_t *header,
                                bool list) {
    if(header[4] != FILE_PROTOCOL_VERSION || header[7] != 0) {
        reply(connection, false, "Unsupported file request.");
        return;
    }
    unsigned port = header[5], slot = header[6];
    if(port >= 4 || slot < 1 || slot > 2) {
        reply(connection, false, "Use a controller slot from A1 to D2");
        return;
    }

    char name[13] = {0};
    if(!list)
        memcpy(name, header + 8, sizeof(name) - 1);

    uint8_t *image = connection->image;
    char message[128];
    uint8_t filename[12];
    size_t size = 0;
    unsigned generation = target_generation(port, slot);
    mutex_lock(&io_lock);
    bool ok = list ? target_list_files(port, slot, generation, image, TARGET_FILE_MAX, &size,
                                       message, sizeof(message))
                   : target_read_file(port, slot, generation, name, image, &size, filename,
                                      message, sizeof(message));
    mutex_unlock(&io_lock);
    set_status(message);
    if(!ok) {
        reply(connection, false, message);
        return;
    }
    if(size > TARGET_FILE_MAX) {
        reply(connection, false, "VMU file response too large.");
        return;
    }

    char status[64];
    unsigned checksum = crc32(image, size);
    if(list)
        snprintf(status, sizeof(status), "OK %zu %08x\n", size, checksum);
    else {
        char encoded[2 * sizeof(filename) + 1];
        for(size_t i = 0; i < sizeof(filename); ++i)
            snprintf(encoded + 2 * i, 3, "%02x", (unsigned)filename[i]);
        snprintf(status, sizeof(status), "OK %zu %08x %s\n", size, checksum, encoded);
    }

    uint64_t deadline = timer_ms_gettime64() + connection->transfer_ms;
    if(!send_exact(connection, status, strlen(status), deadline, size == 0) ||
       !send_exact(connection, image, size, deadline, true))
        set_status("File transfer incomplete or timed out");
}

enum { MAX_GAME_LIST_SIZE = 4 * 1024 * 1024 };

enum game_list_version {
    GAME_LIST_V1 = 1,
    GAME_LIST_V2 = 2,
    GAME_LIST_V3 = 3,
    GAME_LIST_V4 = 4,
    GAME_LIST_V5 = 5,
};

static void format_flat_disc_title(const struct gdemu_game *game, size_t disc_index,
                                   char *out, size_t out_size) {
    if(gdemu_game_disc_count(game) <= 1) {
        snprintf(out, out_size, "%s", game->title);
        return;
    }
    const char *dl = gdemu_game_disc_label(game, disc_index);
    if(dl)
        snprintf(out, out_size, "%s (%s)", game->title, dl);
    else
        snprintf(out, out_size, "%s (Disc %u)", game->title,
                 (unsigned)gdemu_game_disc_number(game, disc_index));
}

static size_t game_list_size(const struct gdemu_game *games, size_t count,
                             enum game_list_version version) {
    size_t size = 0;
    for(size_t i = 0; i < count; ++i) {
        const struct gdemu_game *game = &games[i];
        size_t dc = gdemu_game_disc_count(game);
        if(version >= GAME_LIST_V3) {
            size += 2 + strlen(game->title);
            size += 2 + strlen(game->product_id);
            size += 2 + strlen(game->region);
            if(version >= GAME_LIST_V4) {
                size += 2 + strlen(game->version);
                size += 2 + strlen(game->release_date);
                size += 2 + strlen(game->maker);
                size += 4; /* peripherals bitmask (0xFFFFFFFF if unknown) */
            }
            size += (version >= GAME_LIST_V5 ? 2 : 1) + 2; /* flags [+ flags2] + collection_count */
            for(size_t j = 0; j < game->collection_count; ++j) {
                size += 2 + strlen(gdemu_collection_name(game->collections[j]));
                if(size > MAX_GAME_LIST_SIZE)
                    return SIZE_MAX;
            }
            size += 1; /* disc_count */
            for(size_t d = 0; d < dc; ++d) {
                const char *lbl = gdemu_game_disc_label(game, d);
                size += 2 + 1 + 2 + (lbl ? strlen(lbl) : 0);
                if(size > MAX_GAME_LIST_SIZE)
                    return SIZE_MAX;
            }
            if(size > MAX_GAME_LIST_SIZE)
                return SIZE_MAX;
            continue;
        }
        /* V1 (GDML) and V2 (GDM2) emit one flat entry per disc for backward compatibility. */
        for(size_t d = 0; d < dc; ++d) {
            char flat[GDEMU_TITLE_SIZE + GDEMU_DISC_LABEL_SIZE + 8];
            format_flat_disc_title(game, d, flat, sizeof(flat));
            size += 4 + strlen(flat);
            if(version == GAME_LIST_V2) {
                size += 3;
                for(size_t j = 0; j < game->collection_count; ++j) {
                    size += 2 + strlen(gdemu_collection_name(game->collections[j]));
                    if(size > MAX_GAME_LIST_SIZE)
                        return SIZE_MAX;
                }
            }
            if(size > MAX_GAME_LIST_SIZE)
                return SIZE_MAX;
        }
    }
    return size;
}

static void append_u16(uint8_t **p, uint16_t value) {
    *(*p)++ = (uint8_t)(value >> 8);
    *(*p)++ = (uint8_t)value;
}

static void append_le16(uint8_t **p, uint16_t value) {
    *(*p)++ = (uint8_t)value;
    *(*p)++ = (uint8_t)(value >> 8);
}

static void append_u32(uint8_t **p, uint32_t value) {
    *(*p)++ = (uint8_t)(value >> 24);
    *(*p)++ = (uint8_t)(value >> 16);
    *(*p)++ = (uint8_t)(value >> 8);
    *(*p)++ = (uint8_t)value;
}

static bool has_ipv4(const netif_t *nic);

static void append_string(uint8_t **p, const char *text) {
    size_t length = text ? strlen(text) : 0;
    append_u16(p, (uint16_t)length);
    if(length)
        memcpy(*p, text, length);
    *p += length;
}

/* GDML preserves the original slot/title format. GDM2 appends a favorite
   byte and collection names. GDM3 returns grouped multi-disc entries with
   product_id, region, cover flag, and per-disc slots/labels. */
static void handle_game_list(struct connection *connection, enum game_list_version version) {
    if(!gdemu_available()) {
        reply(connection, false, "GDEMU not detected.");
        return;
    }
    const char *error = gdemu_catalog_error();
    if(error) {
        reply(connection, false, error);
        return;
    }

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    size_t size = game_list_size(games, count, version);
    if(size == SIZE_MAX) {
        reply(connection, false, "Game catalog response too large.");
        return;
    }
    uint8_t *payload = malloc(size ? size : 1);
    if(!payload) {
        reply(connection, false, "Not enough memory for the game catalog.");
        return;
    }
    uint8_t *next = payload;
    for(size_t i = 0; i < count; ++i) {
        const struct gdemu_game *game = &games[i];
        size_t dc = gdemu_game_disc_count(game);
        if(version >= GAME_LIST_V3) {
            append_string(&next, game->title);
            append_string(&next, game->product_id);
            append_string(&next, game->region);
            if(version >= GAME_LIST_V4) {
                append_string(&next, game->version);
                append_string(&next, game->release_date);
                append_string(&next, game->maker);
                append_u32(&next, game->has_peripherals ? game->peripherals : UINT32_MAX);
                uint8_t flags = (uint8_t)((game->favorite ? 1u : 0u) |
                                          (game->has_cover ? 2u : 0u) |
                                          (((uint32_t)game->vga & 3u) << 2) |
                                          (game->wince ? 16u : 0u) |
                                          (((uint32_t)game->force_vga & 3u) << 5));
                *next++ = flags;
                if(version >= GAME_LIST_V5)
                    *next++ = (uint8_t)(game->fast_boot & 3u);
            }
            else {
                *next++ = (uint8_t)((game->favorite ? 1u : 0u) | (game->has_cover ? 2u : 0u));
            }
            append_u16(&next, (uint16_t)game->collection_count);
            for(size_t j = 0; j < game->collection_count; ++j)
                append_string(&next, gdemu_collection_name(game->collections[j]));
            *next++ = (uint8_t)dc;
            for(size_t d = 0; d < dc; ++d) {
                append_u16(&next, gdemu_game_disc_slot(game, d));
                *next++ = gdemu_game_disc_number(game, d);
                append_string(&next, gdemu_game_disc_label(game, d));
            }
            continue;
        }
        for(size_t d = 0; d < dc; ++d) {
            char flat[GDEMU_TITLE_SIZE + GDEMU_DISC_LABEL_SIZE + 8];
            format_flat_disc_title(game, d, flat, sizeof(flat));
            append_u16(&next, gdemu_game_disc_slot(game, d));
            append_string(&next, flat);
            if(version == GAME_LIST_V2) {
                *next++ = game->favorite ? 1 : 0;
                append_u16(&next, (uint16_t)game->collection_count);
                for(size_t j = 0; j < game->collection_count; ++j)
                    append_string(&next, gdemu_collection_name(game->collections[j]));
            }
        }
    }
    char status[64];
    snprintf(status, sizeof(status), "OK %zu %08x\n", size, (unsigned)crc32(payload, size));
    /* Allow extra time at 2 KB/s for large catalogs on slower links. */
    uint64_t deadline = timer_ms_gettime64() + connection->transfer_ms +
                        (connection->transfer_ms == TRANSFER_MS ? 0 : size / 2);
    if(!send_exact(connection, status, strlen(status), deadline, size == 0) ||
       !send_exact(connection, payload, size, deadline, true))
        set_status("Game catalog transfer incomplete or timed out");
    free(payload);
}

static void handle_game_cover(struct connection *connection, const uint8_t header[HEADER_SIZE]) {
    const uint8_t padding[HEADER_SIZE - REQUEST_TAG_SIZE - 2] = {0};
    if(memcmp(header + REQUEST_TAG_SIZE + 2, padding, sizeof(padding)) != 0) {
        reply(connection, false, "Invalid or incomplete cover request.");
        return;
    }
    if(!gdemu_available()) {
        reply(connection, false, "GDEMU not detected.");
        return;
    }
    const char *error = gdemu_catalog_error();
    if(error) {
        reply(connection, false, error);
        return;
    }
    unsigned index = ((unsigned)header[REQUEST_TAG_SIZE] << 8) | header[REQUEST_TAG_SIZE + 1];
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(index >= count || !games[index].has_cover) {
        reply(connection, false, "No cover art available for that game.");
        return;
    }
    uint8_t *vq = malloc(GDEMU_COVER_VQ_BYTES);
    if(!vq) {
        reply(connection, false, "Not enough memory to read cover art.");
        return;
    }
    size_t vq_bytes = gdemu_read_cover_vq(index, vq);
    if(!vq_bytes) {
        free(vq);
        reply(connection, false, "Could not read cover art from the menu disc.");
        return;
    }
    char status[64];
    snprintf(status, sizeof(status), "OK %u %08x\n", (unsigned)vq_bytes,
             (unsigned)crc32(vq, vq_bytes));
    uint64_t deadline = timer_ms_gettime64() + connection->transfer_ms +
                        (connection->transfer_ms == TRANSFER_MS ? 0 : vq_bytes / 2);
    if(!send_exact(connection, status, strlen(status), deadline, false) ||
       !send_exact(connection, vq, vq_bytes, deadline, true))
        set_status("Cover art transfer incomplete or timed out");
    free(vq);
}

/* A launch must be the only request in progress (or no request for a local
   launch). Block new requests before mounting the target disc. */
static const char *reserve_launch(unsigned slot, bool remote) {
    if(!gdemu_available())
        return "GDEMU not detected.";
    if(slot < 1 || slot > GDEMU_MAX_SLOT)
        return "GDEMU slot must be between 1 and 9999.";
    if(dcload_type != DCLOAD_TYPE_NONE)
        return "Boot DreamPilot from a disc image before launching games.";

    if(!gdemu_catalog_error() && slot != 1 && !gdemu_has_slot((uint16_t)slot))
        return "No game at that GDEMU slot in the catalog.";

    mutex_lock(&request_lock);
    if(launch_slot || local_vmu_pending || active_requests != (unsigned)remote) {
        mutex_unlock(&request_lock);
        return "Another transfer is in progress. Retry when it finishes.";
    }
    launch_slot = slot;
    char message[64];
    snprintf(message, sizeof(message), "Preparing GDEMU slot %02u...", slot);
    set_status(message);
    mutex_unlock(&request_lock);
    return NULL;
}

static void cancel_launch(const char *message) {
    disc_boot_cancel();
    mutex_lock(&request_lock);
    set_status(message);
    launch_slot = 0;
    launch_pending = false;
    mutex_unlock(&request_lock);
}

static bool resolve_force_vga(unsigned slot, uint8_t vga_override) {
    if(vga_override == GDEMU_FORCE_VGA_ON)
        return true;
    if(vga_override == GDEMU_FORCE_VGA_OFF)
        return false;
    const struct gdemu_game *game = gdemu_game_for_slot((uint16_t)slot);
    if(game && game->force_vga == GDEMU_FORCE_VGA_ON)
        return true;
    if(game && game->force_vga == GDEMU_FORCE_VGA_OFF)
        return false;
    return receiver_clock_force_vga_enabled();
}

static bool resolve_fast_boot(unsigned slot, uint8_t fast_boot_override) {
    if(fast_boot_override == GDEMU_FAST_BOOT_ON)
        return true;
    if(fast_boot_override == GDEMU_FAST_BOOT_OFF)
        return false;
    const struct gdemu_game *game = gdemu_game_for_slot((uint16_t)slot);
    if(game && game->fast_boot == GDEMU_FAST_BOOT_ON)
        return true;
    if(game && game->fast_boot == GDEMU_FAST_BOOT_OFF)
        return false;
    return receiver_clock_fast_boot_enabled();
}

/* The caller reserves the launch before starting disc preparation. Local
   launches use a worker so the receiver can animate its progress dialog. */
static const char *prepare_launch(unsigned slot, uint8_t vga_override,
                                  uint8_t fast_boot_override,
                                  char *message, size_t message_size) {
    const char *error = gdemu_mount(slot, message, message_size, set_status);
    if(!error)
        error = disc_boot_prepare(resolve_force_vga(slot, vga_override),
                                  resolve_fast_boot(slot, fast_boot_override),
                                  message, message_size, set_status);
    if(error)
        cancel_launch(error);
    return error;
}

static void finish_launch(bool acknowledged) {
    if(!acknowledged) {
        cancel_launch("Launch cancelled: response was not delivered.");
        return;
    }
    mutex_lock(&request_lock);
    set_status("Launching selected disc...");
    launch_pending = true;
    mutex_unlock(&request_lock);
}

struct local_launch_args {
    unsigned slot;
    uint8_t vga_override;
    uint8_t fast_boot_override;
};
static struct local_launch_args pending_local_launch;

static void *prepare_local_launch(void *arg) {
    const struct local_launch_args *launch = arg;
    char message[128];
    if(!prepare_launch(launch->slot, launch->vga_override, launch->fast_boot_override,
                       message, sizeof(message)))
        finish_launch(true);
    return NULL;
}

static void handle_game_launch(struct connection *connection, uint64_t deadline) {
    uint8_t bytes[2];
    if(!receive_exact(connection, bytes, sizeof(bytes), deadline) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete GDEMU launch request.");
        return;
    }
    unsigned slot = (unsigned)bytes[0] << 8 | bytes[1];
    char error_message[128];
    const char *error = reserve_launch(slot, true);
    if(!error)
        error = prepare_launch(slot, GDEMU_FORCE_VGA_DEFAULT, GDEMU_FAST_BOOT_DEFAULT,
                               error_message, sizeof(error_message));
    if(error) {
        reply(connection, false, error);
        return;
    }
    char message[64];
    snprintf(message, sizeof(message), "Launching GDEMU slot %u.", slot);
    finish_launch(reply(connection, true, message));
}

static bool all_zero(const uint8_t *bytes, size_t count);

static void handle_game_launch_ext(struct connection *connection, uint8_t header[HEADER_SIZE],
                                   uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       header[6] > GDEMU_FORCE_VGA_ON || header[7] > GDEMU_FAST_BOOT_ON ||
       !all_zero(header + 8, HEADER_SIZE - 8) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete GDEMU launch request.");
        return;
    }
    unsigned slot = ((unsigned)header[4] << 8) | header[5];
    uint8_t vga_override = header[6];
    uint8_t fast_boot_override = header[7];
    char error_message[128];
    const char *error = reserve_launch(slot, true);
    if(!error)
        error = prepare_launch(slot, vga_override, fast_boot_override,
                               error_message, sizeof(error_message));
    if(error) {
        reply(connection, false, error);
        return;
    }
    char message[64];
    snprintf(message, sizeof(message), "Launching GDEMU slot %u.", slot);
    finish_launch(reply(connection, true, message));
}

static bool select_timezone(size_t zone, char *message, size_t message_size) {
    const char *name = receiver_zone_name(zone);
    if(!name) {
        snprintf(message, message_size, "Unknown time zone.");
        set_status(message);
        return false;
    }
    enum receiver_settings_status result = receiver_clock_select_zone(zone);
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, message_size, "Saved time zone %s.", name);
    else
        snprintf(message, message_size, "Time zone %s applied for this session. %s",
                 name, receiver_settings_error(result));
    set_status(message);
    return result == RECEIVER_SETTINGS_OK;
}

static bool select_checkpoint(bool enabled, char *message, size_t message_size) {
    enum receiver_settings_status result = receiver_clock_set_checkpoint(enabled);
    const char *state = enabled ? "enabled" : "disabled";
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, message_size, "Clock checkpoint updates %s and saved.", state);
    else
        snprintf(message, message_size, "Clock checkpoint updates %s for this session. %s",
                 state, receiver_settings_error(result));
    set_status(message);
    return result == RECEIVER_SETTINGS_OK;
}

static void select_clock_ntp(bool enabled) {
    char message[128];
    enum receiver_settings_status result = receiver_clock_set_ntp(enabled);
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, sizeof(message), "Clock sync set to %s and saved.",
                 enabled ? "NTP" : "manual");
    else
        snprintf(message, sizeof(message), "Clock sync set to %s for this session. %s",
                 enabled ? "NTP" : "manual", receiver_settings_error(result));
    set_status(message);
}

static volatile int pending_ui_games_layout = -1;

static bool select_force_vga(bool enabled, char *message, size_t message_size) {
    enum receiver_settings_status result = receiver_clock_set_force_vga(enabled);
    const char *state = enabled ? "enabled" : "disabled";
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, message_size, "Force VGA %s and saved.", state);
    else
        snprintf(message, message_size, "Force VGA %s for this session. %s",
                 state, receiver_settings_error(result));
    set_status(message);
    return result == RECEIVER_SETTINGS_OK;
}

static bool select_fast_boot(bool enabled, char *message, size_t message_size) {
    enum receiver_settings_status result = receiver_clock_set_fast_boot(enabled);
    const char *state = enabled ? "enabled" : "disabled";
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, message_size, "Fast boot %s and saved.", state);
    else
        snprintf(message, message_size, "Fast boot %s for this session. %s",
                 state, receiver_settings_error(result));
    set_status(message);
    return result == RECEIVER_SETTINGS_OK;
}

static bool select_games_layout(uint8_t layout, char *message, size_t message_size) {
    enum receiver_settings_status result = receiver_clock_set_games_layout(layout);
    const char *name = receiver_ui_layout_name(layout);
    if(result == RECEIVER_SETTINGS_OK)
        snprintf(message, message_size, "Default games view set to %s and saved.", name);
    else
        snprintf(message, message_size, "Default games view set to %s for this session. %s",
                 name, receiver_settings_error(result));
    set_status(message);
    return result == RECEIVER_SETTINGS_OK;
}

static void apply_manual_clock(const struct receiver_clock_time *local) {
    char message[128];
    mutex_lock(&request_lock);
    bool busy = launch_slot != 0 || local_vmu_pending || active_requests != 0;
    mutex_unlock(&request_lock);
    if(busy || mutex_trylock(&io_lock) != 0) {
        set_status("Another operation is in progress. Retry shortly.");
        return;
    }
    enum receiver_settings_status prefs_status = RECEIVER_SETTINGS_OK;
    enum receiver_settings_status cp_status = RECEIVER_SETTINGS_MISSING;
    bool ok = receiver_clock_set_manual(local, &prefs_status, &cp_status);
    mutex_unlock(&io_lock);
    if(!ok) {
        set_status("Could not set the Dreamcast clock.");
        return;
    }
    if(prefs_status != RECEIVER_SETTINGS_OK)
        snprintf(message, sizeof(message), "Dreamcast clock set for this session. %s",
                 receiver_settings_error(prefs_status));
    else if(receiver_clock_checkpoint_enabled() &&
            cp_status != RECEIVER_SETTINGS_OK)
        snprintf(message, sizeof(message), "Dreamcast clock set, but BIOS checkpoint failed. %s",
                 receiver_settings_system_error(cp_status));
    else if(receiver_clock_checkpoint_enabled())
        snprintf(message, sizeof(message), "Dreamcast clock set; BIOS checkpoint is current.");
    else
        snprintf(message, sizeof(message), "Dreamcast clock set (manual mode).");
    set_status(message);
}

static bool save_system_settings_io(const struct receiver_system_settings *next, const char *summary,
                                    char *message, size_t message_size) {
    enum receiver_settings_status result = receiver_settings_save_system(next);
    mutex_lock(&settings_lock);
    system_settings_status = result;
    if(result == RECEIVER_SETTINGS_OK) {
        system_settings = *next;
        system_settings_available = true;
    }
    mutex_unlock(&settings_lock);
    if(result == RECEIVER_SETTINGS_OK) {
        snprintf(message, message_size, "%s", summary);
        set_status(message);
        return true;
    }
    snprintf(message, message_size, "Could not save BIOS setting. %s",
             receiver_settings_system_error(result));
    set_status(message);
    return false;
}

static void apply_system_settings(const struct receiver_system_settings *next, const char *summary) {
    char message[128];
    mutex_lock(&request_lock);
    bool busy = launch_slot != 0 || local_vmu_pending || active_requests != 0;
    mutex_unlock(&request_lock);
    if(busy || mutex_trylock(&io_lock) != 0) {
        set_status("Another operation is in progress. Retry shortly.");
        return;
    }
    save_system_settings_io(next, summary, message, sizeof(message));
    mutex_unlock(&io_lock);
}

static bool save_console_name_io(const char *name, char *message, size_t message_size) {
    if(!receiver_settings_valid_name(name)) {
        snprintf(message, message_size, "Invalid console name (max 32 printable ASCII characters).");
        set_status(message);
        return false;
    }
    enum receiver_settings_status result = receiver_settings_save_name(name);
    if(result == RECEIVER_SETTINGS_OK) {
        mutex_lock(&settings_lock);
        snprintf(console_name, sizeof(console_name), "%s", name);
        mutex_unlock(&settings_lock);
        if(name[0])
            snprintf(message, message_size, "Console name set to %s.", name);
        else
            snprintf(message, message_size, "Console name cleared.");
        set_status(message);
        return true;
    }
    snprintf(message, message_size, "Could not save console name. %s",
             receiver_settings_name_error(result));
    set_status(message);
    return false;
}

static void apply_console_name(const char *name) {
    char message[128];
    mutex_lock(&request_lock);
    bool busy = launch_slot != 0 || local_vmu_pending || active_requests != 0;
    mutex_unlock(&request_lock);
    if(busy || mutex_trylock(&io_lock) != 0) {
        set_status("Another operation is in progress. Retry shortly.");
        return;
    }
    save_console_name_io(name, message, sizeof(message));
    mutex_unlock(&io_lock);
}

static bool save_hostname_io(const char *hostname, char *message, size_t message_size) {
    if(!receiver_settings_valid_hostname(hostname)) {
        snprintf(message, message_size,
                 "Invalid hostname (max 23 chars: letters, digits, '-', '.', '_').");
        set_status(message);
        return false;
    }
    enum receiver_settings_status result = receiver_settings_save_hostname(hostname);
    if(result == RECEIVER_SETTINGS_OK) {
        mutex_lock(&settings_lock);
        snprintf(console_hostname, sizeof(console_hostname), "%s", hostname);
        mutex_unlock(&settings_lock);
        if(hostname[0])
            snprintf(message, message_size, "Hostname set to %s.", hostname);
        else
            snprintf(message, message_size, "Hostname cleared.");
        set_status(message);
        return true;
    }
    snprintf(message, message_size, "Could not save hostname. %s",
             receiver_settings_hostname_error(result));
    set_status(message);
    return false;
}

static void apply_hostname(const char *hostname) {
    char message[128];
    mutex_lock(&request_lock);
    bool busy = launch_slot != 0 || local_vmu_pending || active_requests != 0;
    mutex_unlock(&request_lock);
    if(busy || mutex_trylock(&io_lock) != 0) {
        set_status("Another operation is in progress. Retry shortly.");
        return;
    }
    save_hostname_io(hostname, message, sizeof(message));
    mutex_unlock(&io_lock);
}

static void exit_to_bios(void) {
    mutex_lock(&request_lock);
    if(launch_slot || local_vmu_pending || active_requests) {
        mutex_unlock(&request_lock);
        set_status("Another operation is in progress. Retry shortly.");
        return;
    }
    exiting_to_bios = true;
    mutex_unlock(&request_lock);
    mutex_lock(&io_lock);
    receiver_ui_draw_startup("Returning to Dreamcast BIOS...");
    thd_sleep(100);
    arch_set_exit_path(ARCH_EXIT_MENU);
    arch_exit();
}

static void handle_checkpoint_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                      uint64_t deadline) {
    const uint8_t padding[HEADER_SIZE - 5] = {0};
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       header[4] > 2 || memcmp(header + 5, padding, sizeof(padding)) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete clock checkpoint request.");
        return;
    }
    if(header[4]) {
        char message[128];
        if(!select_checkpoint(header[4] == 2, message, sizeof(message))) {
            reply(connection, false, message);
            return;
        }
    }
    reply(connection, true, receiver_clock_checkpoint_enabled() ? "on" : "off");
}

static void handle_timezone_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                    uint64_t deadline) {
    /* Pad shorter requests to the original upload header size so older
       receivers can reject them without waiting for additional bytes. */
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline)) {
        reply(connection, false, "Incomplete time zone request.");
        return;
    }
    size_t length = header[4];
    char name[64];
    if(length >= sizeof(name)) {
        reply(connection, false, "Time zone name is too long.");
        return;
    }
    size_t initial = HEADER_SIZE - 5;
    if(length > initial) {
        memcpy(name, header + 5, initial);
        if(!receive_exact(connection, (uint8_t *)name + initial, length - initial, deadline)) {
            reply(connection, false, "Incomplete time zone name.");
            return;
        }
    } else {
        memcpy(name, header + 5, length);
        for(size_t i = length; i < initial; ++i) {
            if(header[5 + i]) {
                reply(connection, false, "Invalid time zone request padding.");
                return;
            }
        }
    }
    if(connection->serial && connection->serial->remaining) {
        reply(connection, false, "Unexpected bytes after time zone request.");
        return;
    }
    name[length] = '\0';
    size_t zone;
    if(length) {
        if(strlen(name) != length || !receiver_zone_find(name, &zone)) {
            reply(connection, false, "Unknown time zone. Use an IANA zone name.");
            return;
        }
        char message[128];
        if(!select_timezone(zone, message, sizeof(message))) {
            reply(connection, false, message);
            return;
        }
    }
    else
        zone = receiver_clock_zone();
    reply(connection, true, receiver_zone_name(zone));
}

static void handle_appearance_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                      uint64_t deadline) {
    const uint8_t padding[HEADER_SIZE - 15] = {0};
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       header[4] != PROTOCOL_VERSION || header[5] >= 4 || header[6] < 1 || header[6] > 2 ||
       header[7] > 1 || header[8] > 1 || header[13] >= TARGET_ICON_SHAPES ||
       (header[14] & ~1u) != 0 || memcmp(header + 15, padding, sizeof(padding)) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete VMU appearance request.");
        return;
    }

    unsigned port = header[5];
    unsigned slot = header[6];
    bool set = header[7] == 1;
    char message[128];
    struct target_appearance app = {0};
    bool has_icondata = false;
    bool ok = false;

    mutex_lock(&io_lock);
    unsigned generation = target_generation(port, slot);
    if(set) {
        struct target_appearance next = {
            .use_custom_color = header[8] == 1,
            .red = header[9],
            .green = header[10],
            .blue = header[11],
            .alpha = header[12],
            .icon_shape = header[13],
        };
        bool clear_icondata = (header[14] & 1u) != 0;
        unsigned after_generation = generation;
        ok = target_set_appearance(port, slot, generation, &next, clear_icondata,
                                   &after_generation, message, sizeof(message));
        if(ok) {
            set_status(message);
            ok = target_read_appearance(port, slot, after_generation, &app, &has_icondata,
                                        message, sizeof(message));
        }
    } else {
        ok = target_read_appearance(port, slot, generation, &app, &has_icondata,
                                    message, sizeof(message));
    }
    mutex_unlock(&io_lock);

    if(!ok) {
        reply(connection, false, message);
        return;
    }
    char summary[64];
    snprintf(summary, sizeof(summary), "%u %u %u %u %u %u %u",
             app.use_custom_color ? 1u : 0u, (unsigned)app.red, (unsigned)app.green,
             (unsigned)app.blue, (unsigned)app.alpha, (unsigned)app.icon_shape,
             has_icondata ? 1u : 0u);
    reply(connection, true, summary);
}

static bool all_zero(const uint8_t *bytes, size_t count) {
    for(size_t i = 0; i < count; ++i)
        if(bytes[i] != 0)
            return false;
    return true;
}

static void percent_encode(const char *src, char *dst, size_t dst_size) {
    static const char hex[] = "0123456789ABCDEF";
    if(!dst_size)
        return;
    size_t out = 0;
    for(const unsigned char *p = (const unsigned char *)src; *p; ++p) {
        unsigned char c = *p;
        if(c <= 0x20 || c >= 0x7f || c == '%') {
            if(out + 3 >= dst_size)
                break;
            dst[out++] = '%';
            dst[out++] = hex[c >> 4];
            dst[out++] = hex[c & 0x0f];
        } else {
            if(out + 1 >= dst_size)
                break;
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
}

static void format_system_state(char *out, size_t size) {
    struct receiver_clock_snapshot clock_snap;
    receiver_clock_read(&clock_snap);

    struct receiver_system_settings sys;
    bool sys_avail;
    char name_copy[RECEIVER_NAME_MAX + 1];
    char host_copy[RECEIVER_HOSTNAME_MAX + 1];
    mutex_lock(&settings_lock);
    sys = system_settings;
    sys_avail = system_settings_available;
    memcpy(name_copy, console_name, sizeof(name_copy));
    memcpy(host_copy, console_hostname, sizeof(host_copy));
    mutex_unlock(&settings_lock);

    mutex_lock(&request_lock);
    bool waiting_dial = g_waiting_to_dial;
    mutex_unlock(&request_lock);

    const netif_t *nic = net_default_dev;
    bool has_ip = has_ipv4(nic);
    bool modem_conn = g_modem && modem_is_connected();
    bool net_ready = has_ip && (!g_modem || modem_conn);
    char ip[16] = "none";
    mutex_lock(&status_lock);
    if(observed_lan_ip[0])
        snprintf(ip, sizeof(ip), "%s", observed_lan_ip);
    mutex_unlock(&status_lock);
    if(!strcmp(ip, "none") && has_ip)
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u",
                 nic->ip_addr[0], nic->ip_addr[1], nic->ip_addr[2], nic->ip_addr[3]);

    const char *net_kind = g_modem ? "modem" : g_ethernet ? "ethernet" : "none";
    const char *serial_kind = g_serial ? "ready" :
        dcload_type == DCLOAD_TYPE_SER ? "in_use" : "none";
    const char *clock_kind = "offline";
    switch(clock_snap.status) {
        case CLOCK_MANUAL: clock_kind = "manual"; break;
        case CLOCK_OFFLINE: clock_kind = "offline"; break;
        case CLOCK_SYNCING: clock_kind = "syncing"; break;
        case CLOCK_RETRYING: clock_kind = "retrying"; break;
        case CLOCK_SYNCED: clock_kind = "synced"; break;
    }
    char time_buf[24] = "unknown";
    if(clock_snap.local.valid)
        snprintf(time_buf, sizeof(time_buf), "%04u-%02u-%02uT%02u:%02u",
                 (unsigned)clock_snap.local.year, (unsigned)clock_snap.local.month,
                 (unsigned)clock_snap.local.day, (unsigned)clock_snap.local.hour,
                 (unsigned)clock_snap.local.minute);
    const char *zone = receiver_zone_name(clock_snap.zone);
    const char *cp_status = "error";
    switch(clock_snap.checkpoint_status) {
        case RECEIVER_SETTINGS_OK: cp_status = "ok"; break;
        case RECEIVER_SETTINGS_MISSING: cp_status = "missing"; break;
        case RECEIVER_SETTINGS_FULL: cp_status = "full"; break;
        case RECEIVER_SETTINGS_UNAVAILABLE:
        case RECEIVER_SETTINGS_IO_ERROR:
        case RECEIVER_SETTINGS_INVALID: cp_status = "error"; break;
    }
    char id_hex[2 * RECEIVER_ID_SIZE + 1];
    for(size_t i = 0; i < RECEIVER_ID_SIZE; ++i)
        snprintf(id_hex + 2 * i, 3, "%02x", (unsigned)receiver_id[i]);

    int written = snprintf(out, size,
             "id=%s net=%s net_ready=%u waiting_dial=%u modem_conn=%u ip=%s "
             "serial=%s gdemu=%u ntp=%u clock=%s time=%s zone=%s cp=%s "
             "cp_status=%s bios=%u lang=%u stereo=%u autostart=%u "
             "vga_cable=%u force_vga=%u fast_boot=%u games_view=%u",
             id_hex, net_kind, net_ready ? 1u : 0u, waiting_dial ? 1u : 0u,
             modem_conn ? 1u : 0u, ip, serial_kind, gdemu_available() ? 1u : 0u,
             clock_snap.ntp_enabled ? 1u : 0u, clock_kind, time_buf,
             zone ? zone : "UTC", clock_snap.checkpoint ? "on" : "off",
             cp_status, sys_avail ? 1u : 0u, sys_avail ? sys.language : 0u,
             sys_avail && sys.stereo ? 1u : 0u, sys_avail && sys.autostart ? 1u : 0u,
             vid_check_cable() == CT_VGA ? 1u : 0u,
             clock_snap.force_vga ? 1u : 0u, clock_snap.fast_boot ? 1u : 0u,
             (unsigned)clock_snap.games_layout);
    if(written < 0 || (size_t)written >= size)
        return;
    size_t pos = (size_t)written;
    if(console_id_hex[0]) {
        int n = snprintf(out + pos, size - pos, " cid=%s", console_id_hex);
        if(n > 0 && (size_t)n < size - pos)
            pos += (size_t)n;
    }
    if(ethernet_mac[0]) {
        int n = snprintf(out + pos, size - pos, " mac=%s", ethernet_mac);
        if(n > 0 && (size_t)n < size - pos)
            pos += (size_t)n;
    }
    if(name_copy[0]) {
        char enc[RECEIVER_NAME_MAX * 3 + 1];
        percent_encode(name_copy, enc, sizeof(enc));
        int n = snprintf(out + pos, size - pos, " name=%s", enc);
        if(n > 0 && (size_t)n < size - pos)
            pos += (size_t)n;
    }
    if(host_copy[0]) {
        char enc[RECEIVER_HOSTNAME_MAX * 3 + 1];
        percent_encode(host_copy, enc, sizeof(enc));
        int n = snprintf(out + pos, size - pos, " host=%s", enc);
        if(n > 0 && (size_t)n < size - pos)
            pos += (size_t)n;
    }
}

static void handle_system_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                  uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline)) {
        reply(connection, false, "Invalid or incomplete system request.");
        return;
    }
    char state[508];
    char message[128];
    uint8_t sub = header[4];
    if(sub == 7 || sub == 8) {
        size_t max_len = sub == 7 ? RECEIVER_NAME_MAX : RECEIVER_HOSTNAME_MAX;
        size_t len = header[5];
        if(len > max_len || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, sub == 7 ? "Invalid console name request." :
                                                "Invalid hostname request.");
            return;
        }
        char value[RECEIVER_NAME_MAX + 1];
        if(len && !receive_exact(connection, value, len, deadline)) {
            reply(connection, false, "Incomplete identity request.");
            return;
        }
        value[len] = '\0';
        if(connection->serial && connection->serial->remaining) {
            reply(connection, false, "Unexpected bytes after identity request.");
            return;
        }
        mutex_lock(&io_lock);
        bool ok = sub == 7 ? save_console_name_io(value, message, sizeof(message)) :
                             save_hostname_io(value, message, sizeof(message));
        mutex_unlock(&io_lock);
        if(!ok) {
            reply(connection, false, message);
            return;
        }
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(connection->serial && connection->serial->remaining) {
        reply(connection, false, "Invalid or incomplete system request.");
        return;
    }
    if(sub == 0) {
        if(!all_zero(header + 5, HEADER_SIZE - 5)) {
            reply(connection, false, "Invalid system status request.");
            return;
        }
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 1) {
        if(header[5] > 1 || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, "Invalid clock sync mode request.");
            return;
        }
        bool enabled = header[5] == 1;
        enum receiver_settings_status res = receiver_clock_set_ntp(enabled);
        if(res != RECEIVER_SETTINGS_OK) {
            snprintf(message, sizeof(message), "Clock sync set to %s for this session. %s",
                     enabled ? "NTP" : "manual", receiver_settings_error(res));
            set_status(message);
            reply(connection, false, message);
            return;
        }
        snprintf(message, sizeof(message), "Clock sync set to %s and saved.",
                 enabled ? "NTP" : "manual");
        set_status(message);
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 2) {
        if(!all_zero(header + 11, HEADER_SIZE - 11)) {
            reply(connection, false, "Invalid manual clock request.");
            return;
        }
        struct receiver_clock_time local = {
            .year = (uint16_t)(((uint16_t)header[5] << 8) | header[6]),
            .month = header[7],
            .day = header[8],
            .hour = header[9],
            .minute = header[10],
            .valid = true,
        };
        int64_t seconds;
        if(!receiver_clock_make_unix(&local, &seconds)) {
            reply(connection, false, "Date and time are out of range.");
            return;
        }
        enum receiver_settings_status prefs_status = RECEIVER_SETTINGS_OK;
        enum receiver_settings_status cp_status = RECEIVER_SETTINGS_MISSING;
        mutex_lock(&io_lock);
        bool ok = receiver_clock_set_manual(&local, &prefs_status, &cp_status);
        mutex_unlock(&io_lock);
        if(!ok) {
            set_status("Could not set the Dreamcast clock.");
            reply(connection, false, "Could not set the Dreamcast clock.");
            return;
        }
        if(prefs_status != RECEIVER_SETTINGS_OK) {
            snprintf(message, sizeof(message), "Dreamcast clock set for this session. %s",
                     receiver_settings_error(prefs_status));
            set_status(message);
            reply(connection, false, message);
            return;
        }
        if(receiver_clock_checkpoint_enabled() &&
           cp_status != RECEIVER_SETTINGS_OK) {
            snprintf(message, sizeof(message), "Dreamcast clock set, but BIOS checkpoint failed. %s",
                     receiver_settings_system_error(cp_status));
            set_status(message);
            reply(connection, false, message);
            return;
        }
        set_status(receiver_clock_checkpoint_enabled() ?
            "Dreamcast clock set; BIOS checkpoint is current." :
            "Dreamcast clock set (manual mode).");
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 3 || sub == 4 || sub == 5) {
        if(!all_zero(header + 6, HEADER_SIZE - 6) ||
           (sub == 3 && header[5] >= RECEIVER_LANG_COUNT) ||
           (sub != 3 && header[5] > 1)) {
            reply(connection, false, "Invalid BIOS setting request.");
            return;
        }
        mutex_lock(&io_lock);
        mutex_lock(&settings_lock);
        bool avail = system_settings_available;
        struct receiver_system_settings next = system_settings;
        mutex_unlock(&settings_lock);
        if(!avail) {
            mutex_unlock(&io_lock);
            reply(connection, false, "BIOS system settings are unavailable.");
            return;
        }
        char summary[64];
        if(sub == 3) {
            next.language = header[5];
            snprintf(summary, sizeof(summary), "BIOS language set to %s.",
                     receiver_ui_language_name(next.language));
        } else if(sub == 4) {
            next.stereo = header[5] == 1;
            snprintf(summary, sizeof(summary), "%s",
                     next.stereo ? "BIOS audio output set to Stereo."
                                 : "BIOS audio output set to Mono.");
        } else {
            next.autostart = header[5] == 1;
            snprintf(summary, sizeof(summary), "%s",
                     next.autostart ? "BIOS auto start enabled."
                                    : "BIOS auto start disabled.");
        }
        bool ok = save_system_settings_io(&next, summary, message, sizeof(message));
        mutex_unlock(&io_lock);
        if(!ok) {
            reply(connection, false, message);
            return;
        }
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 6) {
        if(!all_zero(header + 5, HEADER_SIZE - 5)) {
            reply(connection, false, "Invalid Exit to BIOS request.");
            return;
        }
        mutex_lock(&request_lock);
        if(launch_slot || local_vmu_pending || exiting_to_bios || active_requests != 1) {
            mutex_unlock(&request_lock);
            reply(connection, false, "Another operation is in progress. Retry shortly.");
            return;
        }
        exiting_to_bios = true;
        exit_bios_pending = true;
        set_status("Returning to Dreamcast BIOS...");
        mutex_unlock(&request_lock);
        reply(connection, true, "Exiting to Dreamcast BIOS.");
        return;
    }
    if(sub == 9) {
        if(header[5] > 1 || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, "Invalid Force VGA request.");
            return;
        }
        bool ok = select_force_vga(header[5] == 1, message, sizeof(message));
        if(!ok) {
            reply(connection, false, message);
            return;
        }
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 10) {
        if(header[5] >= RECEIVER_GAMES_LAYOUT_COUNT || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, "Invalid default games view request.");
            return;
        }
        bool ok = select_games_layout(header[5], message, sizeof(message));
        if(!ok) {
            reply(connection, false, message);
            return;
        }
        pending_ui_games_layout = (int)header[5];
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    if(sub == 11) {
        if(header[5] > 1 || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, "Invalid Fast Boot request.");
            return;
        }
        bool ok = select_fast_boot(header[5] == 1, message, sizeof(message));
        if(!ok) {
            reply(connection, false, message);
            return;
        }
        format_system_state(state, sizeof(state));
        reply(connection, true, state);
        return;
    }
    reply(connection, false, "Unsupported system request.");
}

static void handle_vmu_info_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                    uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete VMU info request.");
        return;
    }
    uint8_t sub = header[4];
    if(sub == 1) {
        if(header[5] >= TARGET_ICON_SHAPES || !all_zero(header + 6, HEADER_SIZE - 6)) {
            reply(connection, false, "Invalid BIOS VMU icon shape.");
            return;
        }
        const uint8_t *icon = target_bios_icon(header[5]);
        if(!icon) {
            reply(connection, false, "BIOS VMU icons are unavailable.");
            return;
        }
        send_binary_reply(connection, icon, TARGET_ICON_MONO_BYTES,
                          "BIOS icon transfer incomplete or timed out");
        return;
    }
    if(sub != 0 || header[5] > 1 || !all_zero(header + 6, HEADER_SIZE - 6)) {
        reply(connection, false, "Invalid VMU overview request.");
        return;
    }

    bool include_icons = header[5] == 1;
    uint8_t *out = connection->image;
    uint8_t *p = out;
    *p++ = 1; /* version */
    *p++ = 8; /* slot count */

    mutex_lock(&io_lock);
    for(unsigned i = 0; i < 8; ++i) {
        unsigned port = i / 2, slot = i % 2;
        unsigned gen = target_generation(port, slot + 1);
        struct target_info info;
        bool fresh;
        mutex_lock(&slot_cache_lock);
        fresh = slot_cache[port][slot].scanned && slot_cache[port][slot].generation == gen;
        if(fresh)
            info = slot_cache[port][slot].info;
        mutex_unlock(&slot_cache_lock);
        if(!fresh) {
            target_scan(port, slot + 1, &info);
            mutex_lock(&slot_cache_lock);
            slot_cache[port][slot].info = info;
            slot_cache[port][slot].generation = gen;
            slot_cache[port][slot].scanned = true;
            slot_cache[port][slot].lcd_drawn = info.presence != TARGET_READY;
            mutex_unlock(&slot_cache_lock);
        }

        const uint8_t *mono_icon = NULL;
        bool send_color = include_icons && info.presence == TARGET_READY &&
                          info.readable && info.has_custom_color_icon;
        if(include_icons && info.presence == TARGET_READY && info.readable && !send_color) {
            if(info.has_custom_mono_icon)
                mono_icon = info.custom_mono_icon;
            else
                mono_icon = target_bios_icon(info.appearance.icon_shape);
        }
        bool send_game = include_icons && info.presence == TARGET_READY && info.readable &&
                         info.game_icon_count >= 1 && info.game_icon_count <= 3;

        uint8_t flags = 0;
        if(info.readable) flags |= 0x01;
        if(info.capacity_known) flags |= 0x02;
        if(info.appearance.use_custom_color) flags |= 0x04;
        if(info.has_icondata) flags |= 0x08;
        if(mono_icon) flags |= 0x10;
        if(send_color) flags |= 0x20;
        if(send_game) flags |= 0x40;

        *p++ = (uint8_t)info.presence;
        *p++ = flags;
        append_u16(&p, (uint16_t)info.total_blocks);
        append_u16(&p, (uint16_t)info.free_blocks);
        *p++ = info.appearance.red;
        *p++ = info.appearance.green;
        *p++ = info.appearance.blue;
        *p++ = info.appearance.alpha;
        *p++ = info.appearance.icon_shape;
        memset(p, 0, 12);
        memcpy(p, info.game, strnlen(info.game, 12));
        p += 12;
        memset(p, 0, 16);
        memcpy(p, info.title, strnlen(info.title, 16));
        p += 16;

        if(send_color) {
            for(unsigned c = 0; c < 16; ++c)
                append_le16(&p, info.custom_color_palette[c]);
            memcpy(p, info.custom_color_pixels, TARGET_ICON_COLOR_PIXELS);
            p += TARGET_ICON_COLOR_PIXELS;
        } else if(mono_icon) {
            memcpy(p, mono_icon, TARGET_ICON_MONO_BYTES);
            p += TARGET_ICON_MONO_BYTES;
        }
        if(send_game) {
            *p++ = info.game_icon_count;
            append_u16(&p, info.game_icon_anim_speed);
            for(unsigned c = 0; c < 16; ++c)
                append_le16(&p, info.game_icon_palette[c]);
            for(unsigned f = 0; f < info.game_icon_count; ++f) {
                memcpy(p, info.game_icon_pixels[f], TARGET_ICON_COLOR_PIXELS);
                p += TARGET_ICON_COLOR_PIXELS;
            }
        }
    }
    mutex_unlock(&io_lock);

    send_binary_reply(connection, out, (size_t)(p - out),
                      "VMU overview transfer incomplete or timed out");
}

static void handle_vmu_list2_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                     uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       (header[4] != 1 && header[4] != 2) || header[5] >= 4 || header[6] < 1 || header[6] > 2 ||
       !all_zero(header + 7, HEADER_SIZE - 7) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete VMU file list request.");
        return;
    }
    uint8_t version = header[4];
    bool include_icons = version == 2;
    unsigned port = header[5], slot = header[6];
    struct target_catalog *catalog = malloc(sizeof(*catalog));
    if(!catalog) {
        reply(connection, false, "Not enough memory for the VMU file list.");
        return;
    }
    char message[128];
    mutex_lock(&io_lock);
    bool ok = target_catalog_read(port, slot, target_generation(port, slot),
                                  catalog, include_icons, message, sizeof(message));
    mutex_unlock(&io_lock);
    set_status(message);
    if(!ok) {
        free(catalog);
        reply(connection, false, message);
        return;
    }

    uint8_t *out = connection->image;
    uint8_t *p = out;
    *p++ = version;
    append_u16(&p, (uint16_t)catalog->total_blocks);
    append_u16(&p, (uint16_t)catalog->free_blocks);
    append_u16(&p, (uint16_t)catalog->count);
    for(size_t i = 0; i < catalog->count; ++i) {
        const struct target_file *f = &catalog->files[i];
        *p++ = f->type;
        *p++ = f->protected_file ? 1 : 0;
        append_u16(&p, (uint16_t)f->blocks);
        append_u16(&p, (uint16_t)f->directory_index);
        memcpy(p, f->name, 12);
        p += 12;
        memset(p, 0, 20);
        memcpy(p, f->modified, strnlen(f->modified, 20));
        p += 20;
        if(include_icons) {
            const struct target_file_icon *icon = &catalog->icons[i];
            size_t remaining_entries = catalog->count - i - 1;
            size_t min_tail = remaining_entries * 39;
            size_t icon_wire = 32 + TARGET_ICON_COLOR_PIXELS;
            if(icon->valid && (size_t)(p - out) + 1 + icon_wire + min_tail <= TARGET_FILE_MAX) {
                *p++ = 1;
                for(unsigned c = 0; c < 16; ++c)
                    append_le16(&p, icon->palette[c]);
                memcpy(p, icon->pixels, TARGET_ICON_COLOR_PIXELS);
                p += TARGET_ICON_COLOR_PIXELS;
            } else {
                *p++ = 0;
            }
        }
    }
    free(catalog);
    send_binary_reply(connection, out, (size_t)(p - out),
                      "VMU file list transfer incomplete or timed out");
}

static void handle_vmu_details_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                       uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline) ||
       header[4] != 1 || header[5] >= 4 || header[6] < 1 || header[6] > 2 ||
       header[7] > 1 || !all_zero(header + 20, HEADER_SIZE - 20) ||
       (connection->serial && connection->serial->remaining)) {
        reply(connection, false, "Invalid or incomplete VMU details request.");
        return;
    }
    unsigned port = header[5], slot = header[6];
    bool by_name = header[7] == 1;
    enum { DETAILS_HEADER_SIZE = 44 };
    struct target_file file;
    enum target_details_kind kind = TARGET_DETAILS_NONE;
    unsigned header_offset = 0;
    size_t raw_size = 0;
    char message[128];

    mutex_lock(&io_lock);
    bool ok = target_read_details_raw(port, slot, target_generation(port, slot),
                                      header + 8, by_name, &file, &kind, &header_offset,
                                      connection->image + DETAILS_HEADER_SIZE,
                                      TARGET_FILE_MAX - DETAILS_HEADER_SIZE, &raw_size,
                                      message, sizeof(message));
    mutex_unlock(&io_lock);
    set_status(message);
    if(!ok) {
        reply(connection, false, message);
        return;
    }

    uint8_t *p = connection->image;
    *p++ = 1; /* version */
    *p++ = (uint8_t)kind;
    *p++ = file.type;
    *p++ = file.protected_file ? 1 : 0;
    append_u16(&p, (uint16_t)file.blocks);
    append_u16(&p, (uint16_t)header_offset);
    memcpy(p, file.name, 12);
    p += 12;
    memset(p, 0, 20);
    memcpy(p, file.modified, strnlen(file.modified, 20));
    p += 20;
    append_u32(&p, (uint32_t)raw_size);

    send_binary_reply(connection, connection->image, DETAILS_HEADER_SIZE + raw_size,
                      "VMU details transfer incomplete or timed out");
}

static int find_catalog_file(const struct target_catalog *catalog, const uint8_t name[12]) {
    for(size_t i = 0; i < catalog->count; ++i)
        if(memcmp(catalog->files[i].name, name, 12) == 0)
            return (int)i;
    char wanted[13];
    memcpy(wanted, name, 12);
    wanted[12] = '\0';
    size_t len = strlen(wanted);
    while(len && wanted[len - 1] == ' ')
        wanted[--len] = '\0';
    int found = -1;
    for(size_t i = 0; i < catalog->count; ++i) {
        if(strcmp(catalog->files[i].display_name, wanted) == 0) {
            if(found >= 0)
                return -2; /* ambiguous */
            found = (int)i;
        }
    }
    return found;
}

static void handle_vmu_manage_request(struct connection *connection, uint8_t header[HEADER_SIZE],
                                      uint64_t deadline) {
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline)) {
        reply(connection, false, "Invalid or incomplete VMU management request.");
        return;
    }
    uint8_t op = header[4];
    unsigned src_port = header[5], src_slot = header[6];
    unsigned dst_port = header[7], dst_slot = header[8];
    uint8_t flags = header[9];
    bool replace = (flags & 1u) != 0;
    bool all_files = (flags & 2u) != 0;
    unsigned file_count = ((unsigned)header[10] << 8) | header[11];

    bool valid = op <= 3 && src_port < 4 && src_slot >= 1 && src_slot <= 2 &&
                 (flags & ~3u) == 0 && all_zero(header + 12, HEADER_SIZE - 12);
    if(op == 3) /* format */
        valid = valid && dst_port == 0 && dst_slot == 0 && flags == 0 && file_count == 0;
    else if(op == 2) /* delete */
        valid = valid && dst_port == 0 && dst_slot == 0 && !replace;
    else /* copy / move */
        valid = valid && dst_port < 4 && dst_slot >= 1 && dst_slot <= 2 &&
                !(dst_port == src_port && dst_slot == src_slot);
    if(op <= 2)
        valid = valid && (all_files ? file_count == 0 : (file_count >= 1 && file_count <= TARGET_MAX_FILES));

    if(!valid) {
        reply(connection, false, "Invalid VMU management request.");
        return;
    }

    size_t names_bytes = (size_t)file_count * 12;
    if(names_bytes && !receive_exact(connection, connection->image, names_bytes, deadline)) {
        reply(connection, false, "VMU filename list incomplete or timed out.");
        return;
    }
    if(connection->serial && connection->serial->remaining) {
        reply(connection, false, "Unexpected bytes after VMU management request.");
        return;
    }

    char message[128];
    if(op == 3) {
        mutex_lock(&io_lock);
        unsigned gen = target_generation(src_port, src_slot);
        unsigned after_gen = gen;
        bool ok = target_format(src_port, src_slot, gen, &after_gen, message, sizeof(message));
        mutex_unlock(&io_lock);
        set_status(message);
        reply(connection, ok, message);
        return;
    }

    struct target_catalog *catalog = malloc(sizeof(*catalog));
    struct target_file *selected = malloc(TARGET_MAX_FILES * sizeof(*selected));
    if(!catalog || !selected) {
        free(catalog);
        free(selected);
        reply(connection, false, "Not enough memory for VMU operation.");
        return;
    }

    bool ok = false;
    mutex_lock(&io_lock);
    unsigned src_gen = target_generation(src_port, src_slot);
    unsigned dst_gen = op <= 1 ? target_generation(dst_port, dst_slot) : 0;
    if(target_catalog_read(src_port, src_slot, src_gen, catalog, false, message, sizeof(message))) {
        size_t count = 0;
        bool resolved = true;
        if(all_files) {
            if(!catalog->count) {
                snprintf(message, sizeof(message), "%c%u: VMU has no files.", 'A' + src_port, src_slot);
                resolved = false;
            } else {
                count = catalog->count;
                memcpy(selected, catalog->files, count * sizeof(*selected));
            }
        } else {
            for(unsigned i = 0; i < file_count; ++i) {
                int idx = find_catalog_file(catalog, connection->image + (size_t)i * 12);
                if(idx == -1) {
                    snprintf(message, sizeof(message), "A requested file was not found on %c%u.",
                             'A' + src_port, src_slot);
                    resolved = false;
                    break;
                }
                if(idx == -2) {
                    snprintf(message, sizeof(message), "Multiple matching files found on %c%u.",
                             'A' + src_port, src_slot);
                    resolved = false;
                    break;
                }
                selected[count++] = catalog->files[idx];
            }
        }
        if(resolved) {
            enum target_operation target_op = op == 0 ? TARGET_COPY :
                                              op == 1 ? TARGET_MOVE : TARGET_DELETE;
            size_t completed = 0;
            unsigned after_gen = src_gen;
            ok = target_manage(src_port, src_slot, catalog->generation,
                               dst_port, dst_slot, dst_gen, target_op,
                               selected, count, replace, &completed, &after_gen,
                               message, sizeof(message));
        }
    }
    mutex_unlock(&io_lock);
    free(catalog);
    free(selected);
    set_status(message);
    reply(connection, ok, message);
}

static void handle_request_body(struct connection *connection, uint8_t header[HEADER_SIZE],
                                uint64_t started) {
    uint64_t deadline = started + connection->transfer_ms;
    if(!memcmp(header, "SYST", REQUEST_TAG_SIZE)) {
        handle_system_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "VMUI", REQUEST_TAG_SIZE)) {
        handle_vmu_info_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "VML2", REQUEST_TAG_SIZE)) {
        handle_vmu_list2_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "VMUD", REQUEST_TAG_SIZE)) {
        handle_vmu_details_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "VMUM", REQUEST_TAG_SIZE)) {
        handle_vmu_manage_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "CPNT", REQUEST_TAG_SIZE)) {
        handle_checkpoint_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "TZON", REQUEST_TAG_SIZE)) {
        handle_timezone_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "VMUA", REQUEST_TAG_SIZE)) {
        handle_appearance_request(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "GDM5", REQUEST_TAG_SIZE)) {
        const uint8_t padding[HEADER_SIZE - REQUEST_TAG_SIZE] = {0};
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE, sizeof(padding), deadline) ||
           memcmp(header + REQUEST_TAG_SIZE, padding, sizeof(padding))) {
            reply(connection, false, "Invalid or incomplete game catalog request.");
            return;
        }
        handle_game_list(connection, GAME_LIST_V5);
        return;
    }
    if(!memcmp(header, "GDM4", REQUEST_TAG_SIZE)) {
        const uint8_t padding[HEADER_SIZE - REQUEST_TAG_SIZE] = {0};
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE, sizeof(padding), deadline) ||
           memcmp(header + REQUEST_TAG_SIZE, padding, sizeof(padding))) {
            reply(connection, false, "Invalid or incomplete game catalog request.");
            return;
        }
        handle_game_list(connection, GAME_LIST_V4);
        return;
    }
    if(!memcmp(header, "GDM3", REQUEST_TAG_SIZE)) {
        const uint8_t padding[HEADER_SIZE - REQUEST_TAG_SIZE] = {0};
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE, sizeof(padding), deadline) ||
           memcmp(header + REQUEST_TAG_SIZE, padding, sizeof(padding))) {
            reply(connection, false, "Invalid or incomplete game catalog request.");
            return;
        }
        handle_game_list(connection, GAME_LIST_V3);
        return;
    }
    if(!memcmp(header, "GDMX", REQUEST_TAG_SIZE)) {
        handle_game_launch_ext(connection, header, deadline);
        return;
    }
    if(!memcmp(header, "GDMA", REQUEST_TAG_SIZE)) {
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE,
                          HEADER_SIZE - REQUEST_TAG_SIZE, deadline)) {
            reply(connection, false, "Invalid or incomplete cover request.");
            return;
        }
        handle_game_cover(connection, header);
        return;
    }
    if(!memcmp(header, "GDM2", REQUEST_TAG_SIZE)) {
        /* Older receivers interpret unknown tags as uploads. Padding the
           request to that header's length lets them reject it immediately,
           including over serial, so the new client can retry with GDML. */
        const uint8_t padding[HEADER_SIZE - REQUEST_TAG_SIZE] = {0};
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE, sizeof(padding), deadline) ||
           memcmp(header + REQUEST_TAG_SIZE, padding, sizeof(padding))) {
            reply(connection, false, "Invalid or incomplete game catalog request.");
            return;
        }
        handle_game_list(connection, GAME_LIST_V2);
        return;
    }
    if(!memcmp(header, "GDML", REQUEST_TAG_SIZE)) {
        handle_game_list(connection, GAME_LIST_V1);
        return;
    }
    if(!memcmp(header, "GDMB", REQUEST_TAG_SIZE)) {
        handle_game_launch(connection, deadline);
        return;
    }
    if(!memcmp(header, "VMUS", REQUEST_TAG_SIZE)) {
        char slots[3];
        snprintf(slots, sizeof(slots), "%02X", (unsigned)target_slot_mask());
        reply(connection, true, slots);
        return;
    }
    bool list = !memcmp(header, "VMUL", REQUEST_TAG_SIZE);
    if(list || !memcmp(header, "VMUG", REQUEST_TAG_SIZE)) {
        size_t request_size = list ? LIST_REQUEST_SIZE : READ_REQUEST_SIZE;
        if(!receive_exact(connection, header + REQUEST_TAG_SIZE, request_size - REQUEST_TAG_SIZE, deadline)) {
            reply(connection, false, "File request incomplete or timed out");
            return;
        }
        handle_file_request(connection, header, list);
        return;
    }
    if(!receive_exact(connection, header + REQUEST_TAG_SIZE, HEADER_SIZE - REQUEST_TAG_SIZE, deadline)) {
        reply(connection, false, "Upload header incomplete or timed out");
        return;
    }
    handle_upload(connection, header, started + connection->transfer_ms);
}

static void handle_request(struct connection *connection) {
    uint8_t header[HEADER_SIZE];
    uint64_t started = timer_ms_gettime64();
    if(!receive_exact(connection, header, REQUEST_TAG_SIZE, started + TRANSFER_MS)) {
        reply(connection, false, "Request header incomplete or timed out");
        return;
    }
    mutex_lock(&request_lock);
    if(launch_slot || local_vmu_pending || exiting_to_bios) {
        const char *message = exiting_to_bios ? "Returning to the Dreamcast BIOS." :
                              launch_slot ? "A game launch is in progress."
                                          : "A local VMU operation is in progress. Retry shortly.";
        mutex_unlock(&request_lock);
        reply(connection, false, message);
        return;
    }
    ++active_requests;
    mutex_unlock(&request_lock);
    handle_request_body(connection, header, started);
    mutex_lock(&request_lock);
    --active_requests;
    mutex_unlock(&request_lock);
}

static size_t discovery_reply(uint8_t packet[DISCOVERY_V4_MAX_SIZE], unsigned version) {
    if(version == 4) {
        memcpy(packet, "VMU4HERE", DISCOVERY_TAG_SIZE);
        memcpy(packet + DISCOVERY_SIZE, receiver_id, sizeof(receiver_id));
        for(unsigned i = 0; i < 8; ++i)
            packet[DISCOVERY_REPLY_SIZE + i] = (uint8_t)(console_id >> (8 * (7 - i)));
        char name_copy[RECEIVER_NAME_MAX + 1];
        char host_copy[RECEIVER_HOSTNAME_MAX + 1];
        mutex_lock(&settings_lock);
        memcpy(name_copy, console_name, sizeof(name_copy));
        memcpy(host_copy, console_hostname, sizeof(host_copy));
        mutex_unlock(&settings_lock);
        size_t name_len = strlen(name_copy);
        size_t host_len = strlen(host_copy);
        if(name_len > RECEIVER_NAME_MAX)
            name_len = RECEIVER_NAME_MAX;
        if(host_len > RECEIVER_HOSTNAME_MAX)
            host_len = RECEIVER_HOSTNAME_MAX;
        packet[DISCOVERY_REPLY_SIZE + 8] = (uint8_t)name_len;
        packet[DISCOVERY_REPLY_SIZE + 9] = (uint8_t)host_len;
        if(name_len)
            memcpy(packet + DISCOVERY_V4_HEADER_SIZE, name_copy, name_len);
        if(host_len)
            memcpy(packet + DISCOVERY_V4_HEADER_SIZE + name_len, host_copy, host_len);
        return DISCOVERY_V4_HEADER_SIZE + name_len + host_len;
    }
    memcpy(packet, version == 3 ? "VMU3HERE" : "VMU2HERE", DISCOVERY_TAG_SIZE);
    if(version == 3) {
        memcpy(packet + DISCOVERY_SIZE, receiver_id, sizeof(receiver_id));
        return DISCOVERY_REPLY_SIZE;
    }
    return DISCOVERY_SIZE;
}

static void *serve_serial(void *arg) {
    (void)arg;
    static uint8_t image[TARGET_FILE_MAX];
    uint8_t packet[DISCOVERY_V4_MAX_SIZE] = {0};
    size_t tag_length = 0;
    for(;;) {
        int byte = serial_read_byte();
        if(byte < 0) {
            thd_sleep(1);
            continue;
        }

        /* Every valid tag begins with V and contains no other V. */
        if(byte == 'V')
            tag_length = 0;
        else if(tag_length == 0)
            continue;
        packet[tag_length++] = (uint8_t)byte;
        if(tag_length != DISCOVERY_TAG_SIZE)
            continue;
        tag_length = 0;

        bool open = !memcmp(packet, "VMU3OPEN", DISCOVERY_TAG_SIZE);
        bool find4 = !memcmp(packet, "VMU4FIND", DISCOVERY_TAG_SIZE);
        bool find3 = !memcmp(packet, "VMU3FIND", DISCOVERY_TAG_SIZE);
        if(!open && !find4 && !find3)
            continue;
        if(!serial_receive_raw(packet + DISCOVERY_TAG_SIZE, DISCOVERY_SIZE - DISCOVERY_TAG_SIZE,
                               timer_ms_gettime64() + SERIAL_FRAME_MS))
            continue;
        size_t reply_size = discovery_reply(packet, find4 ? 4u : 3u);
        if(!serial_send_raw(packet, reply_size))
            continue;
        if(open) {
            struct serial_stream stream = {0};
            struct connection connection = {
                .fd = -1,
                .serial = &stream,
                .image = image,
                .transfer_ms = SERIAL_TRANSFER_MS,
            };
            handle_request(&connection);
            tag_length = stream.handshake_prefix;
            memcpy(packet, "VM", tag_length);
        }
    }
    return NULL;
}

static bool start_serial(void) {
    if(dcload_type == DCLOAD_TYPE_SER)
        return false;
    // The W5500 Ethernet driver uses the rear port for SPI.
    const netif_t *nic;
    LIST_FOREACH(nic, net_get_if_list(), if_list) {
        if(!strcmp(nic->name, "w5500"))
            return false;
    }
    scif_set_parameters(SERIAL_BAUD, 1);
    if(scif_init() < 0 || scif_set_irq_usage(1) < 0)
        return false;
    if(!thd_create(true, serve_serial, NULL)) {
        scif_set_irq_usage(0);
        return false;
    }
    return true;
}

static void *serve_discovery(void *arg) {
    int fd = (int)(intptr_t)arg;
    for(;;) {
        /* Leave room for an extra byte so oversized datagrams are rejected. */
        uint8_t packet[DISCOVERY_V4_MAX_SIZE + 1];
        struct sockaddr_in client;
        socklen_t client_size = sizeof(client);
        ssize_t count = recvfrom(fd, packet, sizeof(packet), 0,
                                 (struct sockaddr *)&client, &client_size);
        if(count < 0) {
            thd_sleep(50);
            continue;
        }
        bool is_v4 = count >= DISCOVERY_TAG_SIZE &&
            !memcmp(packet, "VMU4FIND", DISCOVERY_TAG_SIZE);
        unsigned version = 0;
        if(count == DISCOVERY_V4_HINT_SIZE && is_v4) {
            if(g_modem) {
                const uint8_t *hint = packet + DISCOVERY_SIZE;
                bool valid_unicast = hint[0] != 0 && hint[0] != 127 && hint[0] < 224 &&
                    !(hint[0] == 169 && hint[1] == 254);
                if(valid_unicast) {
                    mutex_lock(&status_lock);
                    snprintf(observed_lan_ip, sizeof(observed_lan_ip), "%u.%u.%u.%u",
                             hint[0], hint[1], hint[2], hint[3]);
                    mutex_unlock(&status_lock);
                }
            }
            version = 4;
        }
        else if(count != DISCOVERY_SIZE)
            continue;
        else if(is_v4)
            version = 4;
        else if(!memcmp(packet, "VMU3FIND", DISCOVERY_TAG_SIZE))
            version = 3;
        else if(!memcmp(packet, "VMU2FIND", DISCOVERY_TAG_SIZE))
            version = 2;
        else
            continue;

        /* Echo the query nonce and reply from the listening port. */
        size_t reply_size = discovery_reply(packet, version);
        sendto(fd, packet, reply_size, MSG_DONTWAIT,
               (const struct sockaddr *)&client, client_size);
    }
    return NULL;
}

static bool start_discovery(const struct sockaddr_in *address) {
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(fd < 0)
        return false;
    if(bind(fd, (const struct sockaddr *)address, sizeof(*address)) < 0 ||
       !thd_create(true, serve_discovery, (void *)(intptr_t)fd)) {
        close(fd);
        return false;
    }
    return true;
}

static bool has_ipv4(const netif_t *nic) {
    return nic && (nic->ip_addr[0] || nic->ip_addr[1] || nic->ip_addr[2] || nic->ip_addr[3]);
}

static bool prepare_dreampi(void) {
    if(ppp_init() < 0) {
        set_status("Could not initialize PPP. Restart to retry.");
        return false;
    }

    /* On this path PPP is the only registered interface. The pinned KOS
       needs a device to initialize sockets, and otherwise tries DHCP on
       an unaddressed interface. Suppress DHCP until IPCP assigns the
       real address. Initialize before dialing so incoming PPP packets
       always find the IP stack ready. */
    netif_t *nic = LIST_FIRST(net_get_if_list());
    if(!nic || !(nic->flags & NETIF_NOETH)) {
        set_status("Could not find the PPP interface. Restart to retry.");
        return false;
    }
    net_ipv4_parse_address(UINT32_C(0x7f000001), nic->ip_addr);
    int result = net_init(0);
    memset(nic->ip_addr, 0, sizeof(nic->ip_addr));
    if(result < 0) {
        set_status("Could not initialize TCP/IP. Restart to retry.");
        return false;
    }
    return true;
}

static bool connect_dreampi(void) {
    if(ppp_set_login("dream", "cast") < 0) {
        set_status("Could not configure PPP. Restart to retry.");
        return false;
    }

    set_status("Dialing DreamPi. This can take up to a minute.");
    int result = ppp_modem_init("555", 0, NULL);
    if(result < 0) {
        switch(result) {
            case -1:
                set_status("No Dreamcast modem detected. Attach it and restart.");
                break;
            case -2:
                set_status("No dial tone. Check DreamPi and the phone cable, then restart.");
                break;
            case -3:
                set_status("Could not dial DreamPi. Restart to retry.");
                break;
            default:
                set_status("DreamPi did not connect. Check the setup and restart.");
                break;
        }
        return false;
    }

    set_status("Negotiating a PPP address with DreamPi.");
    if(ppp_connect() < 0 || !has_ipv4(net_default_dev)) {
        set_status("Could not negotiate a DreamPi IPv4 address. Restart to retry.");
        return false;
    }
    return true;
}

static void *serve(void *mode) {
    bool modem = (uintptr_t)mode != 0;
    if(modem && !connect_dreampi())
        return NULL;
    static uint8_t image[TARGET_FILE_MAX];
    unsigned transfer_ms = modem ? MODEM_TRANSFER_MS : TRANSFER_MS;
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(listener < 0) {
        set_status("Could not open TCP socket");
        return NULL;
    }
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(SERVER_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if(bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0 ||
       listen(listener, 8) < 0) {
        set_status("Could not listen on TCP port 17421");
        close(listener);
        return NULL;
    }
    set_status(start_discovery(&address) ? "Ready to transfer VMU files" :
               "LAN discovery unavailable. Specify a host.");

    for(;;) {
        int client = accept(listener, NULL, NULL);
        if(client >= 0) {
            struct connection connection = {
                .fd = client,
                .image = image,
                .transfer_ms = transfer_ms,
            };
            handle_request(&connection);
            close(client);
        }
        else if(!would_block()) {
            set_status("TCP accept failed, retrying");
            thd_sleep(250);
        }
    }
}

static void *run_local_vmu(void *arg) {
    (void)arg;
    const struct receiver_ui_event *event = &local_vmu.event;
    unsigned port = event->slot / 2, slot = event->slot % 2 + 1;

    mutex_lock(&io_lock);
    if(event->action == UI_ACTION_VMU_OPEN) {
        local_vmu.success = target_catalog_read(port, slot, event->source_generation,
            &local_vmu.catalog, true, local_vmu.message, sizeof(local_vmu.message));
        local_vmu.has_catalog = local_vmu.success;
    }
    else if(event->action == UI_ACTION_VMU_DETAILS) {
        local_vmu.success = target_details_read(port, slot, event->source_generation,
            &local_vmu.files[0], &local_vmu.details, local_vmu.message, sizeof(local_vmu.message));
    }
    else if(event->action == UI_ACTION_VMU_FORMAT) {
        unsigned after_generation = event->source_generation;
        local_vmu.success = target_format(port, slot, event->source_generation,
            &after_generation, local_vmu.message, sizeof(local_vmu.message));
    }
    else if(event->action == UI_ACTION_VMU_APPEARANCE) {
        unsigned after_generation = event->source_generation;
        local_vmu.success = target_set_appearance(port, slot, event->source_generation,
            &event->appearance, event->clear_icondata, &after_generation,
            local_vmu.message, sizeof(local_vmu.message));
    }
    else {
        unsigned destination_port = event->destination / 2;
        unsigned destination_slot = event->destination % 2 + 1;
        unsigned source_generation = event->source_generation;
        size_t completed;
        local_vmu.success = target_manage(port, slot, event->source_generation,
            destination_port, destination_slot, event->destination_generation,
            event->operation, local_vmu.files, local_vmu.count, event->replace,
            &completed, &source_generation, local_vmu.message, sizeof(local_vmu.message));
        /* Keep the result of the operation visible even if refreshing the
           directory fails. Never refresh a different VMU after a hot swap. */
        char refresh_message[128];
        local_vmu.has_catalog = target_catalog_read(port, slot, source_generation,
            &local_vmu.catalog, true, refresh_message, sizeof(refresh_message));
    }
    mutex_unlock(&io_lock);

    mutex_lock(&request_lock);
    set_status(local_vmu.message);
    local_vmu_finished = true;
    mutex_unlock(&request_lock);
    return NULL;
}

static void complete_local_vmu(struct receiver_ui *ui) {
    mutex_lock(&request_lock);
    if(local_vmu_finished) {
        receiver_ui_vmu_complete(ui, local_vmu.event.action, local_vmu.success,
            local_vmu.has_catalog ? &local_vmu.catalog : NULL,
            local_vmu.event.action == UI_ACTION_VMU_DETAILS && local_vmu.success ? &local_vmu.details : NULL,
            local_vmu.message);
        local_vmu_finished = false;
        local_vmu_pending = false;
    }
    mutex_unlock(&request_lock);
}

static void start_local_vmu(struct receiver_ui *ui, struct receiver_ui_event event) {
    mutex_lock(&request_lock);
    if(launch_slot || local_vmu_pending || active_requests) {
        mutex_unlock(&request_lock);
        receiver_ui_vmu_complete(ui, event.action, false,
            event.action == UI_ACTION_VMU_MANAGE ? &ui->vmu_catalog : NULL, NULL,
            "Another operation is in progress. Retry shortly.");
        return;
    }
    memset(&local_vmu, 0, sizeof(local_vmu));
    local_vmu.event = event;
    if(event.action == UI_ACTION_VMU_DETAILS)
        local_vmu.files[0] = ui->vmu_catalog.files[event.file_index];
    else if(event.action == UI_ACTION_VMU_MANAGE)
        local_vmu.count = receiver_ui_vmu_files(ui, local_vmu.files);
    local_vmu_pending = true;
    const char *status = "Reading VMU directory...";
    if(event.action == UI_ACTION_VMU_DETAILS)
        status = "Reading VMU file details...";
    else if(event.action == UI_ACTION_VMU_FORMAT)
        status = "Formatting VMU...";
    else if(event.action == UI_ACTION_VMU_APPEARANCE)
        status = "Saving VMU appearance...";
    else if(event.action == UI_ACTION_VMU_MANAGE) {
        if(event.operation == TARGET_COPY)
            status = "Copying VMU files...";
        else if(event.operation == TARGET_MOVE)
            status = "Moving VMU files...";
        else
            status = "Deleting VMU files...";
    }
    set_status(status);
    mutex_unlock(&request_lock);

    if(!thd_create(true, run_local_vmu, NULL)) {
        mutex_lock(&request_lock);
        local_vmu_pending = false;
        mutex_unlock(&request_lock);
        receiver_ui_vmu_complete(ui, event.action, false,
            event.action == UI_ACTION_VMU_MANAGE ? &ui->vmu_catalog : NULL, NULL,
            "Could not start VMU operation. Retry.");
        set_status("Could not start VMU operation. Retry.");
    }
}

static void scan_changed_slot(unsigned *cursor) {
    if(mutex_trylock(&io_lock) != 0)
        return;
    for(unsigned i = 0; i < 8; ++i) {
        unsigned index = (*cursor + i) % 8;
        unsigned port = index / 2;
        unsigned slot = index % 2;
        unsigned generation = target_generation(port, slot + 1);
        mutex_lock(&slot_cache_lock);
        bool fresh = slot_cache[port][slot].scanned && slot_cache[port][slot].generation == generation;
        bool lcd_drawn = slot_cache[port][slot].lcd_drawn;
        struct target_info cached_info = slot_cache[port][slot].info;
        mutex_unlock(&slot_cache_lock);
        if(!fresh) {
            struct target_info info;
            target_scan(port, slot + 1, &info);
            bool drawn = info.presence != TARGET_READY || target_draw_lcd(port, slot + 1, &info);
            mutex_lock(&slot_cache_lock);
            slot_cache[port][slot].info = info;
            slot_cache[port][slot].generation = generation;
            slot_cache[port][slot].scanned = true;
            slot_cache[port][slot].lcd_drawn = drawn;
            mutex_unlock(&slot_cache_lock);
            *cursor = (index + 1) % 8;
            break;
        }
        if(!lcd_drawn && cached_info.presence == TARGET_READY) {
            bool drawn = target_draw_lcd(port, slot + 1, &cached_info);
            mutex_lock(&slot_cache_lock);
            if(slot_cache[port][slot].generation == generation)
                slot_cache[port][slot].lcd_drawn = drawn;
            mutex_unlock(&slot_cache_lock);
            *cursor = (index + 1) % 8;
            break;
        }
    }
    mutex_unlock(&io_lock);
}

static void build_ui_snapshot(struct receiver_ui_snapshot *snapshot,
                              bool ethernet, bool modem, bool waiting_to_dial, bool serial) {
    memset(snapshot, 0, sizeof(*snapshot));
    mutex_lock(&slot_cache_lock);
    for(unsigned port = 0; port < 4; ++port) {
        for(unsigned slot = 0; slot < 2; ++slot) {
            const struct slot_view *view = &slot_cache[port][slot];
            /* Do not let cached slot data authorize a request on a card
               which was changed after its most recent scan. */
            unsigned generation = target_generation(port, slot + 1);
            snapshot->slots[port][slot].scanned = view->scanned && view->generation == generation;
            snapshot->slots[port][slot].info = view->info;
            snapshot->slots[port][slot].info.generation = generation;
        }
    }
    mutex_unlock(&slot_cache_lock);
    snapshot->ethernet = ethernet;
    snapshot->modem = modem;
    snapshot->waiting_to_dial = waiting_to_dial;
    snapshot->serial = serial;
    snapshot->serial_in_use = dcload_type == DCLOAD_TYPE_SER;
    mutex_lock(&request_lock);
    snapshot->busy = launch_slot != 0 || local_vmu_pending || active_requests != 0;
    snapshot->launch_slot = launch_slot;
    snapshot->launch_ready = launch_pending;
    bool spinning = launch_slot != 0 || local_vmu_pending;
    mutex_lock(&status_lock);
    snprintf(snapshot->status, sizeof(snapshot->status), "%s", last_status);
    mutex_unlock(&status_lock);
    mutex_unlock(&request_lock);
    if(spinning)
        snapshot->launch_spinner_phase = (unsigned)((timer_ms_gettime64() / 80) % RECEIVER_UI_SPINNER_STEPS);
    snapshot->modem_connected = modem && modem_is_connected();

    const netif_t *nic = net_default_dev;
    snapshot->has_address = has_ipv4(nic);
    if(snapshot->has_address)
        snprintf(snapshot->ip, sizeof(snapshot->ip), "%u.%u.%u.%u",
                 nic->ip_addr[0], nic->ip_addr[1], nic->ip_addr[2], nic->ip_addr[3]);
    mutex_lock(&status_lock);
    snprintf(snapshot->lan_ip, sizeof(snapshot->lan_ip), "%s", observed_lan_ip);
    mutex_unlock(&status_lock);

    if(!snapshot->launch_slot && modem && snapshot->has_address && !snapshot->modem_connected)
        snprintf(snapshot->status, sizeof(snapshot->status), "Modem disconnected. Restart to redial.");
    struct receiver_clock_snapshot clock_snap;
    receiver_clock_read(&clock_snap);
    memcpy(snapshot->clock, clock_snap.clock, sizeof(snapshot->clock));
    snapshot->local_time = clock_snap.local;
    snapshot->timezone = clock_snap.zone;
    snapshot->clock_status = clock_snap.status;
    snapshot->timezone_saved = clock_snap.zone_saved;
    snapshot->ntp_enabled = clock_snap.ntp_enabled;
    snapshot->ntp_saved = clock_snap.ntp_saved;
    snapshot->checkpoint = clock_snap.checkpoint;
    snapshot->checkpoint_saved = clock_snap.checkpoint_saved;
    snapshot->checkpoint_status = clock_snap.checkpoint_status;
    snapshot->vga_cable = vid_check_cable() == CT_VGA;
    snapshot->force_vga = clock_snap.force_vga;
    snapshot->force_vga_saved = clock_snap.force_vga_saved;
    snapshot->fast_boot = clock_snap.fast_boot;
    snapshot->fast_boot_saved = clock_snap.fast_boot_saved;
    snapshot->default_games_layout = clock_snap.games_layout;
    snapshot->default_games_layout_saved = clock_snap.games_layout_saved;
    mutex_lock(&settings_lock);
    snapshot->system_settings_available = system_settings_available;
    snapshot->system_settings = system_settings;
    snapshot->system_settings_status = system_settings_status;
    memcpy(snapshot->console_name, console_name, sizeof(snapshot->console_name));
    memcpy(snapshot->hostname, console_hostname, sizeof(snapshot->hostname));
    mutex_unlock(&settings_lock);
    memcpy(snapshot->console_id, console_id_hex, sizeof(snapshot->console_id));
    memcpy(snapshot->mac, ethernet_mac, sizeof(snapshot->mac));
    snapshot->keyboard_connected = maple_enum_type(0, MAPLE_FUNC_KEYBOARD) != NULL;
}

static void attach_ui_cover(const struct receiver_ui *ui,
                            struct receiver_ui_snapshot *snapshot) {
    static uint8_t scratch_vq[GDEMU_COVER_VQ_BYTES];

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_GRID ||
       ui->games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL ||
       ui->games_layout == RECEIVER_GAMES_LAYOUT_LARGE) {
        uint16_t visible_ids[RECEIVER_UI_GRID_VISIBLE];
        size_t n = receiver_ui_visible_grid_games(ui, visible_ids);
        for(size_t i = 0; i < n; ++i) {
            size_t gidx = visible_ids[i];
            if(gidx >= count || !games[gidx].has_cover)
                continue;
            size_t bytes = gdemu_cached_cover_vq(gidx, scratch_vq);
            if(!bytes && !snapshot->launch_slot)
                bytes = gdemu_read_cover_vq(gidx, scratch_vq);
            if(bytes) {
                snapshot->grid_cover_mask |= (uint8_t)(1u << i);
                snapshot->grid_cover_indices[i] = (uint16_t)gidx;
                snapshot->game_cover_bytes = (uint16_t)bytes;
            }
        }
        return;
    }

    if(ui->games_layout != RECEIVER_GAMES_LAYOUT_LIST)
        return;

    size_t sel;
    if(!receiver_ui_selected_game(ui, &sel))
        return;
    if(sel >= count || !games[sel].has_cover)
        return;
    size_t bytes = gdemu_cached_cover_vq(sel, scratch_vq);
    if(!bytes) {
        if(snapshot->launch_slot)
            return;
        bytes = gdemu_read_cover_vq(sel, scratch_vq);
        if(!bytes)
            return;
    }
    snapshot->has_game_cover = true;
    snapshot->game_cover_index = (uint16_t)sel;
    snapshot->game_cover_bytes = (uint16_t)bytes;
}

static struct receiver_ui_event poll_keyboard(struct receiver_ui *ui, bool busy) {
    struct receiver_ui_event result = {0};
    bool allow_text = ui->tab == UI_TAB_SYSTEM && ui->system_view == UI_SYSTEM_TEXT_EDIT;
    bool allow_games = ui->tab == UI_TAB_GAMES &&
                       (ui->games_view == UI_GAMES_LIST || ui->games_view == UI_GAMES_COLLECTION);
    maple_device_t *device;
    for(int index = 0; (device = maple_enum_type(index, MAPLE_FUNC_KEYBOARD)); ++index) {
        const kbd_state_t *state = kbd_get_state(device);
        kbd_region_t region = state ? state->region : KBD_REGION_US;
        int raw;
        while((raw = kbd_queue_pop(device, false)) != KBD_QUEUE_END) {
            if(result.action != UI_ACTION_NONE || (!allow_text && !allow_games))
                continue;
            kbd_key_t key = (kbd_key_t)(raw & 0xff);
            kbd_mods_t mods = {.raw = (uint8_t)((raw >> 8) & 0xff)};
            kbd_leds_t leds = {.raw = (uint8_t)((raw >> 16) & 0xff)};
            enum receiver_ui_key ui_key = UI_KEY_NONE;
            char ch = 0;
            switch(key) {
                case KBD_KEY_BACKSPACE: ui_key = UI_KEY_BACKSPACE; break;
                case KBD_KEY_DEL: ui_key = UI_KEY_DELETE; break;
                case KBD_KEY_LEFT: ui_key = UI_KEY_LEFT; break;
                case KBD_KEY_RIGHT: ui_key = UI_KEY_RIGHT; break;
                case KBD_KEY_HOME: ui_key = UI_KEY_HOME; break;
                case KBD_KEY_END: ui_key = UI_KEY_END; break;
                case KBD_KEY_ENTER:
                case KBD_KEY_PAD_ENTER: ui_key = UI_KEY_ENTER; break;
                case KBD_KEY_ESCAPE: ui_key = UI_KEY_ESCAPE; break;
                default:
                    if((mods.raw & KBD_MOD_CTRL) && key == KBD_KEY_U)
                        ui_key = UI_KEY_CLEAR;
                    else {
                        ch = kbd_key_to_ascii(key, region, mods, leds);
                        if((unsigned char)ch >= 0x20 && (unsigned char)ch <= 0x7e)
                            ui_key = UI_KEY_CHAR;
                    }
                    break;
            }
            if(ui_key != UI_KEY_NONE) {
                struct receiver_ui_event ev = receiver_ui_key_event(ui, ui_key, ch, busy);
                if(ev.action != UI_ACTION_NONE)
                    result = ev;
            }
        }
    }
    return result;
}

static unsigned controller_buttons(void) {
    unsigned buttons = 0;
    maple_device_t *device;
    for(int index = 0; (device = maple_enum_type(index, MAPLE_FUNC_CONTROLLER)); ++index) {
        const cont_state_t *state = maple_dev_status(device);
        if(!state)
            continue;
        const unsigned pressed = state->buttons;
        if((pressed & CONT_DPAD_UP) || state->joyy < -64)
            buttons |= UI_UP;
        if((pressed & CONT_DPAD_DOWN) || state->joyy > 64)
            buttons |= UI_DOWN;
        if((pressed & CONT_DPAD_LEFT) || state->joyx < -64)
            buttons |= UI_LEFT;
        if((pressed & CONT_DPAD_RIGHT) || state->joyx > 64)
            buttons |= UI_RIGHT;
        if(pressed & CONT_A)
            buttons |= UI_A;
        if(pressed & CONT_B)
            buttons |= UI_B;
        if(pressed & CONT_X)
            buttons |= UI_X;
        if(pressed & CONT_Y)
            buttons |= UI_Y;
        if(pressed & CONT_START)
            buttons |= UI_START;
        if(state->ltrig >= 128)
            buttons |= UI_PREV_TAB;
        if(state->rtrig >= 128)
            buttons |= UI_NEXT_TAB;
    }
    return buttons;
}

int main(void) {
    dbgio_disable();
    vid_set_mode(DM_640x480 | DM_MULTIBUFFER, PM_RGB565);
    target_init();
    receiver_ui_draw_startup("Loading settings...");
    receiver_clock_init();
    system_settings_status = receiver_settings_load_system(&system_settings);
    system_settings_available = system_settings_status == RECEIVER_SETTINGS_OK;
    if(receiver_settings_load_name(console_name, sizeof(console_name)) != RECEIVER_SETTINGS_OK)
        console_name[0] = '\0';
    if(receiver_settings_load_hostname(console_hostname, sizeof(console_hostname)) != RECEIVER_SETTINGS_OK)
        console_hostname[0] = '\0';
    receiver_ui_draw_startup("Checking GDEMU...");
    gdemu_init();
    receiver_ui_draw_startup("Starting receiver...");
    init_receiver_id();
    bool serial = start_serial();

    /* KOS registers Ethernet hardware even if starting the interface fails. */
    bool ethernet = !LIST_EMPTY(net_get_if_list());
    bool modem = !ethernet && modem_init();
    bool waiting_to_dial = false;
    g_ethernet = ethernet;
    g_modem = modem;
    g_serial = serial;
    if(net_default_dev) {
        if(!thd_create(true, serve, NULL))
            set_status("Could not start the TCP receiver");
    }
    else if(ethernet)
        set_status("Ethernet adapter could not start. Check the connection and restart.");
    else if(modem) {
        waiting_to_dial = prepare_dreampi();
        if(waiting_to_dial)
            set_status("Modem detected. Press A to dial DreamPi.");
    }
    else
        set_status(serial ? "Ready for serial transfers." :
                   "Connect a Broadband Adapter, LAN Adapter, or modem and restart.");
    g_waiting_to_dial = waiting_to_dial;

    memset(slot_cache, 0, sizeof(slot_cache));
    unsigned cursor = 0;
    static struct receiver_ui ui;
    receiver_ui_init(&ui, gdemu_available(), gdemu_native_catalog(), waiting_to_dial);
    receiver_ui_set_games_layout(&ui, receiver_clock_games_layout());
    static struct receiver_ui_snapshot snapshot;
    for(;;) {
        int remote_layout = pending_ui_games_layout;
        if(remote_layout >= 0) {
            pending_ui_games_layout = -1;
            receiver_ui_set_games_layout(&ui, (uint8_t)remote_layout);
        }
        complete_local_vmu(&ui);
        mutex_lock(&request_lock);
        bool ready_to_launch = launch_pending && active_requests == 0;
        bool ready_to_exit_bios = exit_bios_pending && active_requests == 0;
        bool launch_in_progress = launch_slot != 0;
        bool busy = launch_in_progress || local_vmu_pending || active_requests != 0;
        mutex_unlock(&request_lock);
        if(ready_to_launch) {
            build_ui_snapshot(&snapshot, ethernet, modem, waiting_to_dial, serial);
            receiver_ui_draw(&ui, &snapshot);
            /* Give the TCP listener time to close after delivering its reply. */
            thd_sleep(250);
            if(modem) {
                if(modem_is_connected())
                    ppp_shutdown();
                modem_shutdown();
            }
            disc_boot_execute();
        }
        if(ready_to_exit_bios) {
            mutex_lock(&io_lock);
            receiver_ui_draw_startup("Returning to Dreamcast BIOS...");
            thd_sleep(250);
            arch_set_exit_path(ARCH_EXIT_MENU);
            arch_exit();
        }

        /* The clock worker runs independently of transfers. Serialize the
           hardware RTC update with VMU operations that stamp new files. */
        bool network_ready = has_ipv4(net_default_dev) && (!modem || modem_is_connected());
        bool clock_write = !busy && mutex_trylock(&io_lock) == 0;
        receiver_clock_tick(network_ready, clock_write);
        if(clock_write)
            mutex_unlock(&io_lock);

        build_ui_snapshot(&snapshot, ethernet, modem, waiting_to_dial, serial);
        struct receiver_ui_event event = receiver_ui_update(
            &ui, controller_buttons(), timer_ms_gettime64(), waiting_to_dial, busy,
            launch_in_progress, &snapshot);
        struct receiver_ui_event kbd_event = poll_keyboard(&ui, busy || launch_in_progress);
        if(event.action == UI_ACTION_NONE)
            event = kbd_event;
        if(event.action == UI_ACTION_LAUNCH) {
            const char *error = reserve_launch(event.slot, false);
            if(error)
                set_status(error);
            else {
                /* Draw immediately, even if the drive returns an error quickly. */
                build_ui_snapshot(&snapshot, ethernet, modem, waiting_to_dial, serial);
                receiver_ui_draw(&ui, &snapshot);
                pending_local_launch.slot = event.slot;
                pending_local_launch.vga_override = event.vga_override;
                pending_local_launch.fast_boot_override = event.fast_boot_override;
                if(!thd_create(true, prepare_local_launch, &pending_local_launch))
                    cancel_launch("Could not start disc preparation. Retry.");
            }
        }
        else if(event.action == UI_ACTION_VMU_OPEN || event.action == UI_ACTION_VMU_DETAILS ||
                event.action == UI_ACTION_VMU_MANAGE || event.action == UI_ACTION_VMU_FORMAT ||
                event.action == UI_ACTION_VMU_APPEARANCE)
            start_local_vmu(&ui, event);
        else if(event.action == UI_ACTION_TIMEZONE) {
            char message[128];
            select_timezone(event.slot, message, sizeof(message));
        }
        else if(event.action == UI_ACTION_CHECKPOINT) {
            char message[128];
            select_checkpoint(event.slot != 0, message, sizeof(message));
        }
        else if(event.action == UI_ACTION_CLOCK_NTP)
            select_clock_ntp(event.slot != 0);
        else if(event.action == UI_ACTION_CLOCK_SET)
            apply_manual_clock(&event.clock_time);
        else if(event.action == UI_ACTION_SYSTEM_LANGUAGE) {
            struct receiver_system_settings next = snapshot.system_settings;
            next.language = event.slot;
            char summary[64];
            snprintf(summary, sizeof(summary), "BIOS language set to %s.",
                     receiver_ui_language_name(next.language));
            apply_system_settings(&next, summary);
        }
        else if(event.action == UI_ACTION_SYSTEM_AUDIO) {
            struct receiver_system_settings next = snapshot.system_settings;
            next.stereo = event.slot != 0;
            apply_system_settings(&next, next.stereo ?
                "BIOS audio output set to Stereo." : "BIOS audio output set to Mono.");
        }
        else if(event.action == UI_ACTION_SYSTEM_AUTOSTART) {
            struct receiver_system_settings next = snapshot.system_settings;
            next.autostart = event.slot != 0;
            apply_system_settings(&next, next.autostart ?
                "BIOS auto start enabled." : "BIOS auto start disabled.");
        }
        else if(event.action == UI_ACTION_CONSOLE_NAME)
            apply_console_name(event.text);
        else if(event.action == UI_ACTION_HOSTNAME)
            apply_hostname(event.text);
        else if(event.action == UI_ACTION_FORCE_VGA) {
            char message[128];
            select_force_vga(event.slot != 0, message, sizeof(message));
        }
        else if(event.action == UI_ACTION_FAST_BOOT) {
            char message[128];
            select_fast_boot(event.slot != 0, message, sizeof(message));
        }
        else if(event.action == UI_ACTION_GAMES_LAYOUT) {
            char message[128];
            select_games_layout((uint8_t)event.slot, message, sizeof(message));
        }
        else if(event.action == UI_ACTION_EXIT_BIOS)
            exit_to_bios();
        else if(event.action == UI_ACTION_DIAL && waiting_to_dial) {
            waiting_to_dial = false;
            mutex_lock(&request_lock);
            g_waiting_to_dial = false;
            mutex_unlock(&request_lock);
            if(!thd_create(true, serve, (void *)(uintptr_t)modem))
                set_status("Could not start the DreamPi receiver. Restart to retry.");
        }

        mutex_lock(&request_lock);
        bool scan_allowed = launch_slot == 0 && !local_vmu_pending;
        mutex_unlock(&request_lock);
        if(scan_allowed)
            scan_changed_slot(&cursor);

        build_ui_snapshot(&snapshot, ethernet, modem, waiting_to_dial, serial);
        attach_ui_cover(&ui, &snapshot);
        receiver_ui_draw(&ui, &snapshot);
        /* Poll rapidly enough to display icons with the shortest VMS frame
           delay. The renderer still waits for vblank before presenting. */
        bool animated_preview = receiver_ui_icon_animating(&ui);
        thd_sleep(animated_preview ? 8 : 30);
    }
}
