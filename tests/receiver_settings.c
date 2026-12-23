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
        .zone = zone, .update_checkpoint = true,
    });
}

static void expect_preferences(size_t zone, bool update_checkpoint) {
    int writes = write_calls;
    struct receiver_preferences found = {.zone = SIZE_MAX, .update_checkpoint = !update_checkpoint};
    assert(receiver_settings_load(&found) == RECEIVER_SETTINGS_OK);
    assert(found.zone == zone);
    assert(found.update_checkpoint == update_checkpoint);
    assert(write_calls == writes);
}

static void expect_load(size_t zone) {
    expect_preferences(zone, true);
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
    struct receiver_preferences prefs = {.zone = SIZE_MAX, .update_checkpoint = false};
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_MISSING);
    assert(!write_calls && prefs.zone == 0 && prefs.update_checkpoint);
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
    struct receiver_preferences loaded = {.zone = SIZE_MAX, .update_checkpoint = false};
    assert(receiver_settings_load(&loaded)==RECEIVER_SETTINGS_MISSING);
    assert(loaded.zone == 0 && loaded.update_checkpoint);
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

    /* A version-one configuration used the last payload byte as padding. */
    uint8_t *record = flash + START + BLOCK;
    record[2 + 8] = 1;
    record[2 + 59] = 0xff;
    put16(record + 62, crc16(record, 62));
    memcpy(before, flash, sizeof(flash));
    expect_preferences(zone, true);
    int writes = write_calls;
    assert(save_zone(zone) == RECEIVER_SETTINGS_OK && write_calls == writes);

    struct receiver_preferences prefs = {.zone = zone, .update_checkpoint = false};
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    assert(write_calls == writes + 2);
    verify_block(4, 27);
    assert(physical(4)[2 + 8] == 2 && physical(4)[2 + 59] == 0);
    verify_prefix_unchanged(3);
    expect_preferences(zone, false);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);

    prefs.zone = find_zone("UTC-08:00");
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    expect_preferences(prefs.zone, false);
    prefs.update_checkpoint = true;
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_OK);
    expect_preferences(prefs.zone, true);

    /* A checksum-valid record with an unsupported preference value must
       not be mistaken for an ordinary legacy record or overwritten. */
    record = flash + START + count_allocated() * BLOCK;
    record[2 + 59] = 2;
    put16(record + 62, crc16(record, 62));
    writes = write_calls;
    assert(receiver_settings_load(&prefs) == RECEIVER_SETTINGS_INVALID);
    assert(prefs.zone == 0 && prefs.update_checkpoint);
    assert(receiver_settings_save(&prefs) == RECEIVER_SETTINGS_INVALID && write_calls == writes);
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

    assert(receiver_settings_save_checkpoint(local_unix_seconds) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 2 && count_allocated() == 4);
    /* A time adjustment backwards also needs to refresh the BIOS record. */
    assert(receiver_settings_save_checkpoint(local_unix_seconds - 3600) == RECEIVER_SETTINGS_OK);
    assert(write_calls == 4 && count_allocated() == 5);
    expect_system_record(5, local_unix_seconds - 3600);
    verify_prefix_unchanged(3);

    /* The last available physical block may be used, but writes never
       erase or overwrite any allocated record to reclaim space. */
    seeded = 5;
    uint8_t payload[60] = {0};
    while(seeded < SYS_USER - 1)
        claim(0, payload);
    memcpy(before, flash, sizeof(flash));
    assert(receiver_settings_save_checkpoint(local_unix_seconds) == RECEIVER_SETTINGS_OK);
    assert(count_allocated() == SYS_USER);
    expect_system_record(SYS_USER, local_unix_seconds);
    verify_prefix_unchanged(SYS_USER - 1);
    int writes = write_calls;
    assert(receiver_settings_save_checkpoint(local_unix_seconds) == RECEIVER_SETTINGS_OK);
    assert(receiver_settings_save_checkpoint(local_unix_seconds + 1) == RECEIVER_SETTINGS_FULL);
    assert(write_calls == writes);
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

int main(void) {
    test_virgin();
    test_existing_and_full();
    test_interruptions();
    test_invalid_and_hle();
    test_preference_upgrade();
    test_clock_checkpoint();
    test_checkpoint_errors();
    test_checkpoint_interruption();
    puts("Receiver flash settings tests passed");
    return 0;
}
