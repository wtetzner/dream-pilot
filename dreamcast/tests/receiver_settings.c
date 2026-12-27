#include "receiver_settings.h"
#include "receiver_timezones.h"

#include <assert.h>
#include <dc/flashrom.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    CHIP_SIZE=128*1024, START=0x10000, SIZE=32*1024, BLOCK=64, USER=510, MAP=START+SIZE-BLOCK,
    SYS_START=0x1c000, SYS_SIZE=16*1024, SYS_USER=254, SYS_MAP=SYS_START+SYS_SIZE-BLOCK,
};
static uint8_t flash[CHIP_SIZE], before[CHIP_SIZE];
static int read_calls, write_calls, erase_calls;
static int fail_write, fail_prefix, fail_read, no_op_read_at;
static bool hle_reads, no_op_read;
static int partition_id, partition_start, partition_size, info_result;
static unsigned seeded;

int flashrom_info(int part, int *start_out, int *size_out) {
    assert(part == partition_id);
    if(info_result)
        return info_result;
    *start_out = partition_start;
    *size_out = partition_size;
    return 0;
}

int flashrom_read(int offset, void *buffer_out, int bytes) {
    assert(offset >= partition_start && bytes >= 0 && offset + bytes <= partition_start + partition_size);
    assert(offset + bytes <= CHIP_SIZE);
    ++read_calls;
    if(read_calls == fail_read)
        return -1;
    if(no_op_read || read_calls == no_op_read_at)
        return 0;
    memcpy(buffer_out, flash + offset, (size_t)bytes);
    return hle_reads ? 0 : bytes;
}

int flashrom_write(int offset, void *buffer, int bytes) {
    int start = partition_id == FLASHROM_PT_SETTINGS ? START : SYS_START;
    int size = partition_id == FLASHROM_PT_SETTINGS ? SIZE : SYS_SIZE;
    assert(offset >= start && bytes >= 0 && offset + bytes <= start + size);
    uint8_t *source = buffer;
    ++write_calls;
    int count = write_calls == fail_write && fail_prefix < bytes ? fail_prefix : bytes;
    for(int i = 0; i < count; ++i) {
        /* The physical flash can only program ones to zero. */
        assert((flash[offset + i] & source[i]) == source[i]);
        flash[offset + i] &= source[i];
    }
    return write_calls == fail_write ? -1 : bytes;
}

int flashrom_delete(int offset) {
    (void)offset;
    ++erase_calls;
    assert(!"the settings saver must never erase flash");
    return -1;
}

static void reset(bool formatted) {
    for(unsigned i = 0; i < CHIP_SIZE; ++i)
        flash[i] = (uint8_t)(17 * i + 37);
    memset(flash + START, 0xff, SIZE);
    if(formatted) {
        memcpy(flash + START, "KATANA_FLASH____", 16);
        flash[START+16] = 3;
        flash[START+17] = 1;
    }
    memcpy(before, flash, sizeof(flash));
    read_calls = write_calls = erase_calls = fail_write = fail_prefix = fail_read = no_op_read_at = 0;
    hle_reads = no_op_read = false;
    partition_id = FLASHROM_PT_SETTINGS;
    partition_start = START;
    partition_size = SIZE;
    info_result = 0;
    seeded = 0;
}

static uint16_t crc16(const uint8_t *p, unsigned len) {
    /* Independent expression of the Katana CRC recurrence. */
    uint32_t n = 65535;
    for(unsigned i = 0; i < len; ++i) {
        n ^= (uint32_t)p[i] << 8;
        for(unsigned j = 0; j < 8; ++j) {
            bool high = (n & 32768) != 0;
            n = (n << 1) & 65535;
            if(high)
                n ^= 4129;
        }
    }
    return (uint16_t)(n ^ 65535);
}

static void put16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }

static void claim(unsigned logical, const uint8_t payload[60]) {
    assert(seeded < (unsigned)(partition_size / BLOCK - 2));
    uint8_t *block = flash + partition_start + (++seeded) * BLOCK;
    put16(block, (uint16_t)logical);
    memcpy(block + 2, payload, 60);
    put16(block + 62, crc16(block, 62));
    flash[partition_start + partition_size - BLOCK + (seeded - 1) / 8] &= (uint8_t)~(0x80 >> ((seeded - 1) % 8));
}

static const uint8_t *physical(unsigned index) { return flash + partition_start + index * BLOCK; }

static unsigned count_allocated(void) {
    unsigned total = 0;
    bool passed = false;
    for(unsigned i = 0; i < (unsigned)(partition_size / BLOCK - 2); ++i) {
        if(flash[partition_start + partition_size - BLOCK + i/8] & (0x80 >> (i%8)))
            passed = true;
        else {
            assert(!passed);
            ++total;
        }
    }
    return total;
}

static void verify_prefix_unchanged(unsigned count) {
    assert(!memcmp(flash, before, partition_start));
    unsigned end = (unsigned)(partition_start + partition_size);
    assert(!memcmp(flash + end, before + end, CHIP_SIZE - end));
    assert(!memcmp(flash + partition_start, before + partition_start, (count+1) * BLOCK));
    assert(!erase_calls);
}

static size_t find_zone(const char *name) {
    size_t zone;
    assert(receiver_zone_find(name, &zone));
    return zone;
}

static enum receiver_settings_status save_zone(size_t zone) {
    return receiver_settings_save(&(struct receiver_preferences){
        .zone = zone, .checkpoint = true, .ntp_enabled = true, .force_vga = true,
    });
}

static void expect_preferences(size_t zone, bool checkpoint,
                               bool ntp_enabled) {
    int writes = write_calls;
    struct receiver_preferences found = {
        .zone = SIZE_MAX,
        .checkpoint = !checkpoint,
        .ntp_enabled = !ntp_enabled,
    };
    assert(receiver_settings_load(&found) == RECEIVER_SETTINGS_OK);
    assert(found.zone == zone);
    assert(found.checkpoint == checkpoint);
    assert(found.ntp_enabled == ntp_enabled);
    assert(write_calls == writes);
}

static void expect_load(size_t zone) {
    expect_preferences(zone, true, true);
}

static void expect_no_write_status(enum receiver_settings_status status, size_t zone) {
    int writes = write_calls;
    enum receiver_settings_status actual = save_zone(zone);
    if(actual != status)
        fprintf(stderr, "Expected state %d, got %d (alloc=%u, writes=%d, read=%d, info=%d, size=%d, start=%x)\n",
                status, actual, count_allocated(), write_calls, read_calls, info_result, partition_size, partition_start);
    assert(actual == status);
    assert(write_calls == writes);
}

static void verify_block(unsigned index, unsigned logical) {
    const uint8_t *block = physical(index);
    assert(get16(block) == logical);
    assert(get16(block+62) == crc16(block,62));
}

static void test_virgin(void) {
    reset(false);
    size_t ny = find_zone("America/New_York");
    size_t fixed = find_zone("UTC+05:43");
    struct receiver_preferences prefs = {.zone = SIZE_MAX, .checkpoint = false};
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_MISSING);
    assert(!write_calls && prefs.zone == 0 && prefs.checkpoint);
    assert(save_zone(ny) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 7 && count_allocated() == 3);
    assert(!memcmp(flash + START,"KATANA_FLASH____",16));
    assert(flash[START+16] == 3 && flash[START+17] <= 1);
    verify_block(1,27);
    verify_block(2,25);
    verify_block(3,24);
    uint8_t joined[120];
    memcpy(joined, physical(3)+2,60);
    memcpy(joined+60,physical(2)+2,60);
    assert(joined[0] == 1 && joined[1] == 0xff);
    assert(!memcmp(joined+2,"DREAMPILOT",10));
    assert(get16(joined+112)==crc16(joined+2,110));
    expect_load(ny);
    assert(save_zone(ny) == RECEIVER_SETTINGS_OK && write_calls == 7);
    memcpy(before, flash, sizeof(flash));
    assert(save_zone(fixed) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 9 && count_allocated() == 4);
    verify_block(4,27);
    expect_load(fixed);
    verify_prefix_unchanged(3);
}

static void seed_game(unsigned slot, const char *product) {
    uint8_t header[120], payload[60];
    memset(header,0xff,sizeof(header));
    header[0]=1;
    memcpy(header+2,product,10);
    memset(header+12,' ',48);
    memcpy(header+12,"Another game",12);
    memcpy(header+60,"VIDEO SETTINGS",14);
    memset(header+104,0,8);
    put16(header+112,crc16(header+2,110));
    memset(payload,0x37,sizeof(payload));
    claim(slot,header);
    claim(slot+2,payload);
    claim(slot+1,header+60);
    claim(slot+3,payload);
}

static void test_existing_and_full(void) {
    reset(true);
    seed_game(24,"T-1234M   ");
    memcpy(before,flash,sizeof(flash));
    size_t zone = find_zone("Europe/Berlin");
    assert(save_zone(zone) == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 7);
    verify_block(5,31);
    verify_block(6,29);
    verify_block(7,28);
    verify_prefix_unchanged(4);
    expect_load(zone);

    /* Exhaust physical space while keeping room for one update, then fill
       the very last physical user block with the new fourth logical block. */
    seeded = 7;
    uint8_t payload[60];
    memset(payload,0xa3,sizeof(payload));
    while(seeded < USER-1)
        claim(0,payload);
    memcpy(before,flash,sizeof(flash));
    size_t fixed = find_zone("UTC-12:00");
    assert(save_zone(fixed) == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == USER);
    verify_block(USER,31);
    verify_prefix_unchanged(USER-1);
    expect_load(fixed);
    int writes = write_calls;
    assert(save_zone(fixed) == RECEIVER_SETTINGS_OK && write_calls==writes);
    expect_no_write_status(RECEIVER_SETTINGS_FULL,zone);
    expect_load(fixed);

    reset(true);
    for(unsigned i=0;i<100;++i)
        claim(24+4*i+2,payload);
    memcpy(before,flash,sizeof(flash));
    expect_no_write_status(RECEIVER_SETTINGS_FULL,zone);
    verify_prefix_unchanged(100);
}

static void test_interruptions(void) {
    size_t zone = find_zone("America/Los_Angeles"), other = find_zone("Asia/Tokyo");
    /* Each of the seven initial writes can be absent, partially programmed,
       or completely programmed despite reporting an error. */
    for(int write=1;write<=7;++write) {
        for(int prefix=0;prefix<=64;prefix+=16) {
            reset(false);
            fail_write=write;
            fail_prefix=prefix;
            assert(save_zone(zone)==RECEIVER_SETTINGS_IO_ERROR);
            fail_write=0;
            assert(save_zone(zone)==RECEIVER_SETTINGS_OK);
            expect_load(zone);
            assert(!memcmp(flash,before,START));
            assert(!memcmp(flash+START+SIZE,before+START+SIZE,CHIP_SIZE-START-SIZE));
        }
    }
    for(int write=1;write<=2;++write) {
        for(int prefix=0;prefix<=64;prefix+=16) {
            reset(true);
            assert(save_zone(zone)==RECEIVER_SETTINGS_OK);
            memcpy(before,flash,sizeof(flash));
            fail_write=write_calls+write;
            fail_prefix=prefix;
            assert(save_zone(other)==RECEIVER_SETTINGS_IO_ERROR);
            fail_write=0;
            if(write==2 && prefix==64)
                expect_load(other); /* completed write reported an error */
            else
                expect_load(zone);
            assert(save_zone(other)==RECEIVER_SETTINGS_OK);
            expect_load(other);
            verify_prefix_unchanged(3);
        }
    }
}

static void test_invalid_and_hle(void) {
    size_t zone=find_zone("Asia/Tokyo");
    reset(true);
    info_result=-1;
    expect_no_write_status(RECEIVER_SETTINGS_UNAVAILABLE,zone);
    reset(true);
    partition_size=SIZE+BLOCK;
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    partition_start=CHIP_SIZE;
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    partition_start=0x8000;
    memset(flash + partition_start, 0xff, SIZE);
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    fail_read=1;
    expect_no_write_status(RECEIVER_SETTINGS_IO_ERROR,zone);
    reset(true);
    flash[START+17]=2;
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    flash[START+BLOCK+3]=0;
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    flash[MAP]&=0xbf; /* allocated second physical block, first free */
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    uint8_t payload[60]={0};
    claim(USER,payload);
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    seed_game(24,"DREAMPILOT");
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone); /* product collision */
    reset(true);
    hle_reads=true;
    struct receiver_preferences loaded = {.zone = SIZE_MAX, .checkpoint = false};
    assert(receiver_settings_load(&loaded)==RECEIVER_SETTINGS_MISSING);
    assert(loaded.zone == 0 && loaded.checkpoint);
    assert(save_zone(zone)==RECEIVER_SETTINGS_OK);
    expect_load(zone);
    reset(false);
    no_op_read=true;
    expect_no_write_status(RECEIVER_SETTINGS_INVALID,zone);
    reset(true);
    hle_reads=true;
    no_op_read_at=2; /* zero return without copying during verification */
    assert(save_zone(zone)==RECEIVER_SETTINGS_IO_ERROR);
    assert(count_allocated()==1);
    no_op_read_at=0;
    assert(save_zone(zone)==RECEIVER_SETTINGS_OK);
    expect_load(zone);
    reset(true);
    fail_read=2; /* bitmap reserved, but read-back does not succeed */
    assert(save_zone(zone)==RECEIVER_SETTINGS_IO_ERROR);
    assert(count_allocated()==1);
    fail_read=0;
    assert(save_zone(zone)==RECEIVER_SETTINGS_OK);
    expect_load(zone);
}


static void test_preference_upgrade(void) {
    reset(true);
    size_t zone = find_zone("Asia/Tokyo");
    assert(save_zone(zone) == RECEIVER_SETTINGS_OK);

    /* A version-one configuration used the last three payload bytes as padding. */
    uint8_t *record = flash + START + BLOCK;
    record[2 + 8] = 1;
    record[2 + 57] = 0xff;
    record[2 + 58] = 0xff;
    record[2 + 59] = 0xff;
    put16(record + 62, crc16(record, 62));
    memcpy(before, flash, sizeof(flash));
    expect_preferences(zone, true, true);
    int writes = write_calls;
    assert(save_zone(zone) == RECEIVER_SETTINGS_OK && write_calls == writes);

    /* A version-two configuration stored checkpoint at byte 59 and left 57..58 erased. */
    record[2 + 8] = 2;
    record[2 + 57] = 0xff;
    record[2 + 58] = 0xff;
    record[2 + 59] = 0;
    put16(record + 62, crc16(record, 62));
    memcpy(before, flash, sizeof(flash));
    memcpy(before, flash, sizeof(flash));
    expect_preferences(zone, false, true);
    struct receiver_preferences prefs = {
        .zone = zone, .checkpoint = false, .ntp_enabled = true, .force_vga = true,
    };
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK && write_calls == writes);

    /* A version-three configuration stored ntp at 58, checkpoint at 59, and left 57 erased. */
    record[2 + 8] = 3;
    record[2 + 57] = 0xff;
    record[2 + 58] = 1;
    record[2 + 59] = 0;
    put16(record + 62, crc16(record, 62));
    memcpy(before, flash, sizeof(flash));
    memcpy(before, flash, sizeof(flash));
    expect_preferences(zone, false, true);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK && write_calls == writes);

    /* Version-two records must reject checkpoint value 2. */
    record[2 + 8] = 2;
    record[2 + 58] = 0xff;
    record[2 + 59] = 2;
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    record[2 + 59] = 0;
    put16(record + 62, crc16(record, 62));
    memcpy(before, flash, sizeof(flash));

    prefs.zone = zone;
    prefs.checkpoint = false;
    prefs.ntp_enabled = false;
    prefs.force_vga = true;
    prefs.games_layout = RECEIVER_GAMES_LAYOUT_GRID;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(write_calls == writes + 2);
    verify_block(4, 27);
    assert(physical(4)[2 + 8] == 5 && physical(4)[2 + 57] == 0x03 &&
           physical(4)[2 + 58] == 0 && physical(4)[2 + 59] == 0);
    verify_prefix_unchanged(3);
    expect_preferences(zone, false, false);
    struct receiver_preferences loaded = {0};
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.force_vga && loaded.games_layout == RECEIVER_GAMES_LAYOUT_GRID);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK && write_calls == writes + 2);

    prefs.zone = find_zone("UTC-08:00");
    prefs.force_vga = false;
    prefs.games_layout = RECEIVER_GAMES_LAYOUT_LARGE;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    expect_preferences(prefs.zone, false, false);
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(!loaded.force_vga && loaded.games_layout == RECEIVER_GAMES_LAYOUT_LARGE);
    prefs.games_layout = RECEIVER_GAMES_LAYOUT_CAROUSEL;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL);
    prefs.games_layout = RECEIVER_GAMES_LAYOUT_COMPACT;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(!loaded.force_vga && loaded.games_layout == RECEIVER_GAMES_LAYOUT_COMPACT);
    prefs.checkpoint = true;
    prefs.ntp_enabled = true;
    prefs.games_layout = RECEIVER_GAMES_LAYOUT_LIST;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    expect_preferences(prefs.zone, true, true);

    /* Legacy v3 records saved with byte 2 (removed skip-prompt mode) load as
       enabled and remain updatable without locking the settings slot. */
    record = flash + START + count_allocated() * BLOCK;
    record[2 + 8] = 3;
    record[2 + 57] = 0xff;
    record[2 + 59] = 2;
    put16(record + 62, crc16(record, 62));
    expect_preferences(prefs.zone, true, true);
    prefs.checkpoint = false;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    expect_preferences(prefs.zone, false, true);

    /* A checksum-valid record with an unsupported preference value must
       not be mistaken for an ordinary legacy record or overwritten. */
    record = flash + START + count_allocated() * BLOCK;
    record[2 + 59] = 3;
    put16(record + 62, crc16(record, 62));
    writes = write_calls;
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    assert(prefs.zone == 0 && prefs.checkpoint && prefs.ntp_enabled &&
           prefs.force_vga && prefs.games_layout == RECEIVER_GAMES_LAYOUT_LIST);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_INVALID && write_calls == writes);

    record[2 + 59] = 1;
    record[2 + 58] = 2;
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_INVALID && write_calls == writes);

    /* Reject out-of-range v5 options (layout=5 or reserved bit 0x20). */
    record[2 + 58] = 1;
    record[2 + 57] = (5u << 1);
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_INVALID && write_calls == writes);
    record[2 + 57] = 0x20;
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_INVALID && write_calls == writes);

    /* A legacy v4 record must still reject bit 4 (0x10), while a valid v4
       record loads with fast_boot defaulting to false. */
    record[2 + 8] = 4;
    record[2 + 57] = 0x10;
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    record[2 + 57] = 1u | (RECEIVER_GAMES_LAYOUT_GRID << 1);
    put16(record + 62, crc16(record, 62));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_OK);
    assert(prefs.force_vga && !prefs.fast_boot &&
           prefs.games_layout == RECEIVER_GAMES_LAYOUT_GRID);

    /* Saving fast_boot = true persists in a v5 record and round-trips. */
    prefs.fast_boot = true;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.force_vga && loaded.fast_boot &&
           loaded.games_layout == RECEIVER_GAMES_LAYOUT_GRID);
    prefs.fast_boot = false;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_load(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.force_vga && !loaded.fast_boot);
}

static void reset_system(bool formatted) {
    reset(true);
    partition_id = FLASHROM_PT_BLOCK_1;
    partition_start = SYS_START;
    partition_size = SYS_SIZE;
    memset(flash + SYS_START, 0xff, SYS_SIZE);
    if(formatted) {
        memcpy(flash + SYS_START, "KATANA_FLASH____", 16);
        flash[SYS_START + 16] = FLASHROM_PT_BLOCK_1;
        flash[SYS_START + 17] = 0;
    }
    memcpy(before, flash, sizeof(flash));
}

static void seed_system_config(void) {
    uint8_t payload[60];
    for(unsigned i = 0; i < sizeof(payload); ++i)
        payload[i] = (uint8_t)(23 * i + 7);
    claim(FLASHROM_B1_SYSCFG, payload);
    payload[6] ^= 0xff;
    claim(0, payload); /* an unrelated logical record */
    payload[14] ^= 0xff;
    claim(FLASHROM_B1_SYSCFG, payload); /* the most recent valid syscfg */
    memcpy(before, flash, sizeof(flash));
}

static void expect_system_record(unsigned index, int64_t unix_seconds) {
    verify_block(index, FLASHROM_B1_SYSCFG);
    const uint8_t *record = physical(index);
    uint32_t rtc_seconds = (uint32_t)(unix_seconds + INT64_C(631152000));
    uint32_t timestamp = (uint32_t)record[2] | (uint32_t)record[3] << 8 |
        (uint32_t)record[4] << 16 | (uint32_t)record[5] << 24;
    assert(timestamp == rtc_seconds);
    assert(!memcmp(record + 6, before + SYS_START + 3 * BLOCK + 6, 56));
}

static void test_clock_checkpoint(void) {
    const int64_t local_unix_seconds = INT64_C(1797854400);
    const int64_t refresh = RECEIVER_CHECKPOINT_REFRESH_SECONDS;
    reset_system(true);
    seed_system_config();

    assert(receiver_settings_save_checkpoint(local_unix_seconds) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 2 && count_allocated() == 4);
    expect_system_record(4, local_unix_seconds);
    verify_prefix_unchanged(3);
    /* The only changes are the allocated record and its allocation bit. */
    uint8_t expected[BLOCK];
    memcpy(expected, before + SYS_START + 3 * BLOCK, BLOCK);
    uint32_t rtc_seconds = (uint32_t)(local_unix_seconds + INT64_C(631152000));
    for(unsigned i = 0; i < 4; ++i)
        expected[2 + i] = (uint8_t)(rtc_seconds >> (8 * i));
    put16(expected + 62, crc16(expected, 62));
    memcpy(before + SYS_START + 4 * BLOCK, expected, sizeof(expected));
    before[SYS_MAP] &= 0xef;
    assert(!memcmp(flash, before, sizeof(flash)));

    /* Unchanged and small forward advances stay within the refresh window
       and consume no additional flash blocks. */
    assert(receiver_settings_save_checkpoint(local_unix_seconds) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(local_unix_seconds + 6 * 3600) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(local_unix_seconds + refresh - 1) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 2 && count_allocated() == 4);

    /* Advancing by the full refresh interval writes a new checkpoint record. */
    const int64_t next_checkpoint = local_unix_seconds + refresh;
    assert(receiver_settings_save_checkpoint(next_checkpoint) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 4 && count_allocated() == 5);
    expect_system_record(5, next_checkpoint);
    verify_prefix_unchanged(3);

    /* A time adjustment backwards always refreshes immediately so the BIOS
       never sees an RTC earlier than its stored checkpoint. */
    const int64_t rolled_back = next_checkpoint - 3600;
    assert(receiver_settings_save_checkpoint(rolled_back) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 6 && count_allocated() == 6);
    expect_system_record(6, rolled_back);
    verify_prefix_unchanged(3);

    /* Moving back forward by less than the refresh window skips flash writes. */
    assert(receiver_settings_save_checkpoint(next_checkpoint) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 6 && count_allocated() == 6);

    /* The last available physical block may be used, but writes never
       erase or overwrite any allocated record to reclaim space. */
    seeded = 6;
    uint8_t payload[60] = {0};
    while(seeded < SYS_USER - 1)
        claim(0, payload);
    memcpy(before, flash, sizeof(flash));
    const int64_t final_checkpoint = rolled_back + refresh;
    assert(receiver_settings_save_checkpoint(final_checkpoint) == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == SYS_USER);
    expect_system_record(SYS_USER, final_checkpoint);
    verify_prefix_unchanged(SYS_USER - 1);
    int writes = write_calls;
    /* Even when full, in-window forward checks succeed without writing;
       backward moves and full-window jumps report RECEIVER_SETTINGS_FULL. */
    assert(receiver_settings_save_checkpoint(final_checkpoint) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(final_checkpoint + 1) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(final_checkpoint + refresh - 1) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(final_checkpoint - 1) == RECEIVER_SETTINGS_FULL);
    assert(receiver_settings_save_checkpoint(final_checkpoint + refresh) == RECEIVER_SETTINGS_FULL);
    assert(write_calls == writes && !erase_calls);
}

static void expect_checkpoint_failure(enum receiver_settings_status status, int64_t time) {
    int writes = write_calls;
    assert(receiver_settings_save_checkpoint(time) == status);
    assert(write_calls == writes);
    assert(!erase_calls);
}

static void test_checkpoint_errors(void) {
    reset_system(false);
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
    reset_system(true);
    expect_checkpoint_failure(RECEIVER_SETTINGS_MISSING, 0);
    seed_system_config();

    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, -INT64_C(631152001));
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, INT64_C(3663815296));
    info_result = -1;
    expect_checkpoint_failure(RECEIVER_SETTINGS_UNAVAILABLE, 0);
    info_result = 0;
    partition_size = SIZE;
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
    partition_size = SYS_SIZE;
    flash[SYS_START + 16] = FLASHROM_PT_SETTINGS;
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
    flash[SYS_START + 16] = FLASHROM_PT_BLOCK_1;

    fail_read = read_calls + 1;
    expect_checkpoint_failure(RECEIVER_SETTINGS_IO_ERROR, 0);
    fail_read = 0;
    no_op_read = true;
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
    no_op_read = false;
    assert(!memcmp(flash, before, sizeof(flash)));

    /* Invalid CRC copies must never displace the older valid record. */
    flash[SYS_START + 3 * BLOCK + 10] ^= 1;
    memcpy(before, flash, sizeof(flash));
    hle_reads = true;
    assert(receiver_settings_save_checkpoint(0) == RECEIVER_SETTINGS_OK);
    verify_block(4, FLASHROM_B1_SYSCFG);
    assert(!memcmp(physical(4) + 6, physical(1) + 6, 56));
    verify_prefix_unchanged(3);

    reset_system(true);
    seed_system_config();
    flash[SYS_START + 4 * BLOCK + 10] = 0;
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
    reset_system(true);
    seed_system_config();
    flash[SYS_MAP] &= 0xf7; /* allocated fifth record after free fourth */
    expect_checkpoint_failure(RECEIVER_SETTINGS_INVALID, 0);
}

static void test_checkpoint_interruption(void) {
    for(int write = 1; write <= 2; ++write) {
        for(int prefix = 0; prefix <= 64; prefix += 16) {
            reset_system(true);
            seed_system_config();
            fail_write = write;
            fail_prefix = prefix;
            assert(receiver_settings_save_checkpoint(0) == RECEIVER_SETTINGS_IO_ERROR);
            fail_write = 0;
            assert(receiver_settings_save_checkpoint(0) == RECEIVER_SETTINGS_OK);
            expect_system_record(count_allocated(), 0);
            verify_prefix_unchanged(3);
        }
    }

    reset_system(true);
    seed_system_config();
    no_op_read_at = 2;
    assert(receiver_settings_save_checkpoint(0) == RECEIVER_SETTINGS_IO_ERROR);
    assert(count_allocated() == 4);
    no_op_read_at = 0;
    assert(receiver_settings_save_checkpoint(0) == RECEIVER_SETTINGS_OK);
    expect_system_record(5, 0);
    verify_prefix_unchanged(3);
}

static void test_system_settings(void) {
    reset_system(true);
    struct receiver_system_settings loaded = {0};
    assert(receiver_settings_load_system(&loaded) == RECEIVER_SETTINGS_MISSING);
    assert(receiver_settings_save_system(&(struct receiver_system_settings){
        .language = RECEIVER_LANG_ENGLISH, .stereo = true, .autostart = true,
    }) == RECEIVER_SETTINGS_MISSING);

    /* Seed a valid BIOS SYSCFG record with Japanese, Stereo, Autostart On. */
    uint8_t payload[60];
    for(unsigned i = 0; i < sizeof(payload); ++i)
        payload[i] = (uint8_t)(29 * i + 3);
    payload[5] = RECEIVER_LANG_JAPANESE;
    payload[6] = 0; /* stereo */
    payload[7] = 0; /* autostart on */
    claim(FLASHROM_B1_SYSCFG, payload);
    memcpy(before, flash, sizeof(flash));

    assert(receiver_settings_load_system(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.language == RECEIVER_LANG_JAPANESE && loaded.stereo && loaded.autostart);
    assert(write_calls == 0);

    /* Saving unchanged settings consumes no flash blocks. */
    assert(receiver_settings_save_system(&loaded) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 0 && count_allocated() == 1);

    /* Update language, mono, and autostart off, preserving timestamp and all other bytes. */
    struct receiver_system_settings updated = {
        .language = RECEIVER_LANG_ITALIAN, .stereo = false, .autostart = false,
    };
    assert(receiver_settings_save_system(&updated) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 2 && count_allocated() == 2);
    verify_block(2, FLASHROM_B1_SYSCFG);
    const uint8_t *saved = physical(2);
    assert(!memcmp(saved + 2, before + SYS_START + BLOCK + 2, 5));
    assert(saved[2 + 5] == RECEIVER_LANG_ITALIAN && saved[2 + 6] == 1 && saved[2 + 7] == 1);
    assert(!memcmp(saved + 2 + 8, before + SYS_START + BLOCK + 2 + 8, 52));
    verify_prefix_unchanged(1);

    assert(receiver_settings_load_system(&loaded) == RECEIVER_SETTINGS_OK);
    assert(loaded.language == RECEIVER_LANG_ITALIAN && !loaded.stereo && !loaded.autostart);

    /* Invalid language is rejected without writing. */
    int writes = write_calls;
    assert(receiver_settings_save_system(&(struct receiver_system_settings){
        .language = RECEIVER_LANG_COUNT, .stereo = true, .autostart = true,
    }) == RECEIVER_SETTINGS_INVALID);
    assert(write_calls == writes);

    /* A flash record with an invalid language byte is rejected on load. */
    payload[5] = RECEIVER_LANG_COUNT;
    claim(FLASHROM_B1_SYSCFG, payload);
    assert(receiver_settings_load_system(&loaded) == RECEIVER_SETTINGS_INVALID);

    /* Full partition reports RECEIVER_SETTINGS_FULL without erasing. */
    reset_system(true);
    payload[5] = RECEIVER_LANG_ENGLISH;
    payload[6] = 0;
    payload[7] = 0;
    claim(FLASHROM_B1_SYSCFG, payload);
    while(seeded < SYS_USER)
        claim(0, payload);
    writes = write_calls;
    assert(receiver_settings_save_system(&(struct receiver_system_settings){
        .language = RECEIVER_LANG_ENGLISH, .stereo = true, .autostart = true,
    }) == RECEIVER_SETTINGS_OK && write_calls == writes);
    assert(receiver_settings_save_system(&(struct receiver_system_settings){
        .language = RECEIVER_LANG_FRENCH, .stereo = true, .autostart = true,
    }) == RECEIVER_SETTINGS_FULL && write_calls == writes && !erase_calls);
}

static void test_console_name_and_hostname(void) {
    /* Validation checks */
    assert(receiver_settings_valid_name(""));
    assert(receiver_settings_valid_name("Living Room DC"));
    assert(!receiver_settings_valid_name(" leading"));
    assert(!receiver_settings_valid_name("trailing "));
    assert(!receiver_settings_valid_name("bad\nchar"));
    assert(!receiver_settings_valid_name("123456789012345678901234567890123")); /* 33 chars */
    assert(receiver_settings_valid_name("12345678901234567890123456789012")); /* 32 chars */

    assert(receiver_settings_valid_hostname(""));
    assert(receiver_settings_valid_hostname("dc-living"));
    assert(receiver_settings_valid_hostname("dc_01.local"));
    assert(!receiver_settings_valid_hostname("-leading"));
    assert(!receiver_settings_valid_hostname("trailing-"));
    assert(!receiver_settings_valid_hostname(".leading"));
    assert(!receiver_settings_valid_hostname("has space"));
    assert(!receiver_settings_valid_hostname("123456789012345678901234")); /* 24 chars */
    assert(receiver_settings_valid_hostname("12345678901234567890123")); /* 23 chars */

    /* Virgin partition 3: clearing when never set consumes no flash. */
    reset(false);
    char loaded[RECEIVER_NAME_MAX + 1] = "sentinel";
    assert(receiver_settings_load_name(loaded, sizeof(loaded)) == RECEIVER_SETTINGS_MISSING);
    assert(loaded[0] == '\0');
    assert(receiver_settings_save_name("") == RECEIVER_SETTINGS_OK);
    assert(write_calls == 0);

    /* First save initializes partition + writes name block + default config + header. */
    assert(receiver_settings_save_name("Living Room DC") == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_load_name(loaded, sizeof(loaded)) == RECEIVER_SETTINGS_OK);
    assert(!strcmp(loaded, "Living Room DC"));
    struct receiver_preferences prefs = {0};
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_OK);
    assert(prefs.zone == 0 && prefs.checkpoint && prefs.ntp_enabled);
    assert(count_allocated() == 4);

    /* Saving identical name performs no writes. */
    int writes = write_calls;
    assert(receiver_settings_save_name("Living Room DC") == RECEIVER_SETTINGS_OK);
    assert(write_calls == writes && count_allocated() == 4);

    /* Updating name appends only 1 physical block and preserves timezone prefs. */
    size_t nyc = 0;
    assert(receiver_zone_find("America/New_York", &nyc));
    prefs.zone = nyc;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 5);
    assert(receiver_settings_save_name("Desk DC") == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 6);
    assert(receiver_settings_load_name(loaded, sizeof(loaded)) == RECEIVER_SETTINGS_OK);
    assert(!strcmp(loaded, "Desk DC"));
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_OK && prefs.zone == nyc);

    /* Clearing appends a length-0 record and loads back empty. */
    assert(receiver_settings_save_name("") == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 7);
    assert(receiver_settings_load_name(loaded, sizeof(loaded)) == RECEIVER_SETTINGS_OK);
    assert(loaded[0] == '\0');
    writes = write_calls;
    assert(receiver_settings_save_name("") == RECEIVER_SETTINGS_OK && write_calls == writes);

    /* Partition 2 ISP hostname: missing initially, clearing is a no-op. */
    reset_system(true);
    char host[RECEIVER_HOSTNAME_MAX + 1] = "sentinel";
    assert(receiver_settings_load_hostname(host, sizeof(host)) == RECEIVER_SETTINGS_MISSING);
    assert(host[0] == '\0');
    assert(receiver_settings_save_hostname("") == RECEIVER_SETTINGS_OK);
    assert(write_calls == 0);

    /* Creating new 0xE0 block sets SEGA + DHCP + hostname. */
    assert(receiver_settings_save_hostname("dc-living") == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 1);
    verify_block(1, FLASHROM_B1_IP_SETTINGS);
    const uint8_t *isp = physical(1);
    assert(!memcmp(isp + 2, "SEGA", 4) && isp[2 + 4] == FLASHROM_ISP_DHCP);
    assert(!strcmp((const char *)(isp + 2 + 36), "dc-living"));
    assert(receiver_settings_load_hostname(host, sizeof(host)) == RECEIVER_SETTINGS_OK);
    assert(!strcmp(host, "dc-living"));

    /* Saving identical hostname is a no-op. */
    writes = write_calls;
    assert(receiver_settings_save_hostname("dc-living") == RECEIVER_SETTINGS_OK);
    assert(write_calls == writes && count_allocated() == 1);

    /* Updating an existing 0xE0 block preserves static IP / DNS / gateway bytes verbatim. */
    reset_system(true);
    uint8_t existing_e0[60];
    memset(existing_e0, 0, sizeof(existing_e0));
    memcpy(existing_e0, "SEGA", 4);
    existing_e0[4] = 3; /* static IP */
    existing_e0[8] = 192; existing_e0[9] = 168; existing_e0[10] = 1; existing_e0[11] = 42;
    existing_e0[12] = 255; existing_e0[13] = 255; existing_e0[14] = 255; existing_e0[15] = 0;
    existing_e0[28] = 192; existing_e0[29] = 168; existing_e0[30] = 1; existing_e0[31] = 1;
    memcpy(existing_e0 + 36, "old-host", 8);
    claim(FLASHROM_B1_IP_SETTINGS, existing_e0);
    memcpy(before, flash, sizeof(flash));

    assert(receiver_settings_load_hostname(host, sizeof(host)) == RECEIVER_SETTINGS_OK);
    assert(!strcmp(host, "old-host"));
    assert(receiver_settings_save_hostname("new-host") == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 2);
    verify_block(2, FLASHROM_B1_IP_SETTINGS);
    const uint8_t *updated_e0 = physical(2);
    assert(!memcmp(updated_e0 + 2, existing_e0, 36));
    assert(!strcmp((const char *)(updated_e0 + 2 + 36), "new-host"));
    verify_prefix_unchanged(1);

    /* Clearing hostname preserves the static IP fields and zeros hostname bytes. */
    assert(receiver_settings_save_hostname("") == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == 3);
    const uint8_t *cleared_e0 = physical(3);
    assert(!memcmp(cleared_e0 + 2, existing_e0, 36));
    for(unsigned i = 0; i < 24; ++i)
        assert(cleared_e0[2 + 36 + i] == 0);
    assert(receiver_settings_load_hostname(host, sizeof(host)) == RECEIVER_SETTINGS_OK);
    assert(host[0] == '\0');
}

int main(void) {
    test_virgin();
    test_existing_and_full();
    test_interruptions();
    test_invalid_and_hle();
    test_preference_upgrade();
    test_clock_checkpoint();
    test_checkpoint_errors();
    test_checkpoint_interruption();
    test_system_settings();
    test_console_name_and_hostname();
    puts("Receiver flash settings tests passed");
    return 0;
}
