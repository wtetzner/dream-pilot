#include "receiver_clock.h"
#include "receiver_ntp.h"
#include "receiver_timezones.h"
#include "kos/thread.h"

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms;
static time_t rtc_time = 1767225600;
static uint64_t rtc_time_at;
static unsigned rtc_attempts, rtc_writes;
static bool fail_rtc_write;
static bool fail_worker_creation;
static unsigned workers_created;
static void *(*worker)(void *);
static void *worker_arg;
static kthread_t fake_thread;
static unsigned queries;
static bool open_socket;
static bool reply_enabled;
static int64_t server_utc;
static uint8_t request[RECEIVER_NTP_PACKET_SIZE];
static struct sockaddr_in sent_to;
static size_t stored_zone;
static bool stored_checkpoint = true;
static bool stored_ntp = true;
static bool stored_force_vga = true;
static bool stored_fast_boot = false;
static uint8_t stored_games_layout = RECEIVER_GAMES_LAYOUT_LIST;
static unsigned checkpoint_writes;
static int64_t checkpoint_time;
static enum receiver_settings_status checkpoint_write_status = RECEIVER_SETTINGS_OK;
static enum receiver_settings_status load_status = RECEIVER_SETTINGS_MISSING;
static enum receiver_settings_status save_status = RECEIVER_SETTINGS_OK;
static unsigned settings_loads, settings_saves;

enum { FAKE_SOCKET = 52 };

/* Mock flash settings. No test writes real flash or host storage. */
enum receiver_settings_status receiver_settings_load(struct receiver_preferences *prefs) {
    ++settings_loads;
    if(load_status == RECEIVER_SETTINGS_OK)
        *prefs = (struct receiver_preferences){
            stored_zone, stored_checkpoint, stored_ntp,
            stored_force_vga, stored_fast_boot, stored_games_layout,
        };
    return load_status;
}

enum receiver_settings_status receiver_settings_save(const struct receiver_preferences *prefs) {
    assert(receiver_zone_name(prefs->zone));
    ++settings_saves;
    if(save_status == RECEIVER_SETTINGS_OK) {
        stored_zone = prefs->zone;
        stored_checkpoint = prefs->checkpoint;
        stored_ntp = prefs->ntp_enabled;
        stored_force_vga = prefs->force_vga;
        stored_fast_boot = prefs->fast_boot;
        stored_games_layout = prefs->games_layout;
        load_status = RECEIVER_SETTINGS_OK;
    }
    return save_status;
}

enum receiver_settings_status receiver_settings_save_checkpoint(int64_t local_unix_seconds) {
    ++checkpoint_writes;
    checkpoint_time = local_unix_seconds;
    assert(checkpoint_time == rtc_time);
    return checkpoint_write_status;
}

/* The main thread controls time and worker completion deterministically. */
uint64_t timer_ms_gettime64(void) {
    return now_ms;
}

uint64_t timer_ns_gettime64(void) {
    return now_ms * UINT64_C(1000000);
}

void thd_sleep(int milliseconds) {
    assert(milliseconds >= 0);
    now_ms += (uint64_t)milliseconds;
}

kthread_t *thd_create(bool detach, void *(*entry)(void *), void *arg) {
    assert(detach && !worker);
    if(fail_worker_creation)
        return NULL;
    worker = entry;
    worker_arg = arg;
    ++workers_created;
    return &fake_thread;
}

/* The receiver_clock.c test target renames libc networking/time symbols to
   these stubs so the tests never send Internet traffic or modify host time. */
time_t clock_test_time(time_t *value) {
    time_t result = rtc_time + (time_t)((now_ms - rtc_time_at) / 1000);
    if(value)
        *value = result;
    return result;
}

int rtc_set_unix_secs(time_t seconds) {
    ++rtc_attempts;
    if(fail_rtc_write)
        return -1;
    ++rtc_writes;
    rtc_time = seconds;
    rtc_time_at = now_ms;
    return 0;
}

int clock_test_socket(int domain, int type, int protocol) {
    assert(domain == AF_INET && type == SOCK_DGRAM && protocol == IPPROTO_UDP);
    assert(!open_socket);
    open_socket = true;
    return FAKE_SOCKET;
}

ssize_t clock_test_sendto(int fd, const void *bytes, size_t len, int flags,
                         const struct sockaddr *addr, socklen_t addrlen) {
    assert(fd == FAKE_SOCKET && open_socket && len == sizeof(request));
    assert(flags == MSG_DONTWAIT && addrlen == sizeof(sent_to));
    memcpy(request, bytes, len);
    memcpy(&sent_to, addr, addrlen);
    assert(sent_to.sin_family == AF_INET && ntohs(sent_to.sin_port) == 123);
    ++queries;
    return (ssize_t)len;
}

static void ntp_timestamp(uint8_t *out, int64_t unix_seconds) {
    uint32_t seconds = (uint32_t)(unix_seconds + INT64_C(2208988800));
    for(unsigned i = 0; i < 4; ++i)
        out[i] = (uint8_t)(seconds >> (24 - 8 * i));
    memset(out + 4, 0, 4);
}

ssize_t clock_test_recvfrom(int fd, void *bytes, size_t len, int flags,
                           struct sockaddr *addr, socklen_t *addrlen) {
    assert(fd == FAKE_SOCKET && open_socket && flags == MSG_DONTWAIT);
    assert(len >= RECEIVER_NTP_PACKET_SIZE && *addrlen >= sizeof(sent_to));
    if(!reply_enabled) {
        errno = EAGAIN;
        return -1;
    }
    uint8_t *reply = bytes;
    memset(reply, 0, RECEIVER_NTP_PACKET_SIZE);
    reply[0] = 0x24; /* Version 4, server mode. */
    reply[1] = 2;
    memcpy(reply + 24, request + 40, 8);
    ntp_timestamp(reply + 32, server_utc);
    ntp_timestamp(reply + 40, server_utc);
    memcpy(addr, &sent_to, sizeof(sent_to));
    *addrlen = sizeof(sent_to);
    return RECEIVER_NTP_PACKET_SIZE;
}

int clock_test_close(int fd) {
    assert(fd == FAKE_SOCKET && open_socket);
    open_socket = false;
    return 0;
}

static void finish_worker(bool success, int64_t utc_seconds) {
    assert(worker);
    reply_enabled = success;
    server_utc = utc_seconds;
    void *(*entry)(void *) = worker;
    worker = NULL;
    entry(worker_arg);
    assert(!open_socket);
}

static void expect_server(const char *ip) {
    struct in_addr address;
    assert(inet_pton(AF_INET, ip, &address) == 1);
    assert(sent_to.sin_addr.s_addr == address.s_addr);
}

static void expect_status(enum receiver_clock_status expected) {
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(snap.status == expected);
    assert(snap.zone == receiver_clock_zone());
}

static void expect_display(const char *expected) {
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(strcmp(snap.clock, expected) == 0);
}

static void expect_zone(size_t expected, bool saved) {
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(snap.zone == expected && snap.zone_saved == saved);
    assert(receiver_clock_zone() == expected);
}

static void expect_checkpoint(bool enabled, bool saved,
                              enum receiver_settings_status expected) {
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(snap.checkpoint == enabled && snap.checkpoint_saved == saved);
    assert(snap.checkpoint_status == expected);
    assert(receiver_clock_checkpoint_enabled() == enabled);
}

static void expect_ntp(bool enabled, bool saved) {
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(snap.ntp_enabled == enabled && snap.ntp_saved == saved);
    assert(receiver_clock_ntp_enabled() == enabled);
}

int main(void) {
    size_t new_york;
    assert(receiver_zone_find("America/New_York", &new_york));

    /* A missing or unreadable entry defaults to UTC. Startup only reads,
       even if the settings are unusable. */
    receiver_clock_init();
    expect_zone(0, false);
    assert(settings_loads == 1 && !settings_saves);
    expect_checkpoint(true, false, RECEIVER_SETTINGS_MISSING);
    load_status = RECEIVER_SETTINGS_IO_ERROR;
    receiver_clock_init();
    expect_zone(0, false);
    stored_zone = SIZE_MAX;
    load_status = RECEIVER_SETTINGS_OK;
    receiver_clock_init();
    expect_zone(0, false);
    assert(settings_loads == 3 && !settings_saves);

    /* Recover the saved named zone before starting the NTP worker. */
    stored_zone = new_york;
    receiver_clock_init();
    expect_zone(new_york, true);
    assert(receiver_clock_select_zone(new_york) == RECEIVER_SETTINGS_OK);
    assert(settings_loads == 4 && !settings_saves);
    receiver_clock_tick(false, true);
    assert(!workers_created && !rtc_attempts);
    expect_status(CLOCK_OFFLINE);

    /* A failed save still changes the session's time zone. The same
       explicit selection retries persistence, while NTP ticks never do. */
    save_status = RECEIVER_SETTINGS_FULL;
    assert(receiver_clock_select_zone(0) == RECEIVER_SETTINGS_FULL);
    expect_zone(0, false);
    assert(settings_saves == 1 && stored_zone == new_york);
    receiver_clock_tick(false, true);
    assert(settings_saves == 1);
    assert(receiver_clock_select_zone(SIZE_MAX) == RECEIVER_SETTINGS_INVALID);
    expect_zone(0, false);
    assert(settings_saves == 1);
    save_status = RECEIVER_SETTINGS_OK;
    assert(receiver_clock_select_zone(0) == RECEIVER_SETTINGS_OK);
    assert(receiver_clock_select_zone(0) == RECEIVER_SETTINGS_OK);
    expect_zone(0, true);
    assert(settings_saves == 2 && stored_zone == 0);
    receiver_clock_init();
    expect_zone(0, true);
    assert(settings_loads == 5 && settings_saves == 2);

    /* The first connection starts an immediate request, but switching away
       and back while it is pending invalidates its result. */
    receiver_clock_tick(true, true);
    assert(workers_created == 1 && worker);
    expect_status(CLOCK_SYNCING);
    receiver_clock_tick(true, true);
    assert(workers_created == 1);
    receiver_clock_tick(false, true);
    expect_status(CLOCK_OFFLINE);
    receiver_clock_tick(true, true);
    finish_worker(true, 1772950000);
    assert(!rtc_attempts);
    receiver_clock_tick(true, true);
    assert(workers_created == 2 && worker && !rtc_attempts);

    /* The worker times out after five seconds, then retries with backoff
       and an alternate server. A failed thread creation is also retried. */
    uint64_t started = now_ms;
    finish_worker(false, 0);
    assert(now_ms == started + 5000);
    expect_server("162.159.200.1");
    expect_status(CLOCK_RETRYING);
    now_ms += 4999;
    receiver_clock_tick(true, true);
    assert(workers_created == 2 && !worker);
    ++now_ms;
    receiver_clock_tick(true, true);
    assert(workers_created == 3 && worker);
    finish_worker(false, 0);
    expect_server("162.159.200.123");
    now_ms += 14999;
    receiver_clock_tick(true, true);
    assert(workers_created == 3 && !worker);
    ++now_ms;
    fail_worker_creation = true;
    receiver_clock_tick(true, true);
    assert(workers_created == 3 && !worker);
    expect_status(CLOCK_RETRYING);
    fail_worker_creation = false;
    now_ms += 29999;
    receiver_clock_tick(true, true);
    assert(workers_created == 3 && !worker);
    ++now_ms;
    receiver_clock_tick(true, true);
    assert(workers_created == 4 && worker);

    /* Successful synchronization retains UTC without writing during a VMU
       operation; a failed hardware clock write has its own retry interval. */
    int64_t first_utc = INT64_C(1772953140); /* 2026-03-08 06:59:00 UTC. */
    finish_worker(true, first_utc);
    uint64_t synchronized_at = now_ms;
    assert(!rtc_attempts);
    expect_status(CLOCK_SYNCING);
    receiver_clock_tick(true, false);
    assert(!rtc_attempts);
    fail_rtc_write = true;
    receiver_clock_tick(true, true);
    assert(rtc_attempts == 1 && !rtc_writes && !checkpoint_writes);
    expect_status(CLOCK_RETRYING);
    fail_rtc_write = false;
    now_ms += 4999;
    receiver_clock_tick(true, true);
    assert(rtc_attempts == 1);
    ++now_ms;
    receiver_clock_tick(true, true);
    assert(rtc_attempts == 2 && rtc_writes == 1 && rtc_time == first_utc + 5);
    assert(checkpoint_writes == 1 && checkpoint_time == rtc_time);
    expect_checkpoint(true, true, RECEIVER_SETTINGS_OK);
    expect_display("06:59");
    expect_status(CLOCK_SYNCED);
    assert(settings_saves == 2);

    /* Selecting a zone changes wall time even offline, and a later DST
       transition is calculated from the retained UTC sample. */
    receiver_clock_tick(false, true);
    assert(receiver_clock_select_zone(new_york) == RECEIVER_SETTINGS_OK);
    expect_zone(new_york, true);
    assert(settings_saves == 3 && stored_zone == new_york);
    receiver_clock_tick(false, false);
    assert(rtc_writes == 1);
    receiver_clock_tick(false, true);
    assert(rtc_writes == 2 && rtc_time == first_utc + 5 - 18000);
    expect_display("01:59");
    assert(receiver_clock_select_zone(new_york) == RECEIVER_SETTINGS_OK);
    receiver_clock_tick(false, true);
    assert(rtc_writes == 2 && settings_saves == 3);
    now_ms = synchronized_at + 59000;
    receiver_clock_tick(false, true);
    assert(rtc_writes == 2);
    expect_display("01:59");
    now_ms = synchronized_at + 60000;
    receiver_clock_tick(false, false);
    assert(rtc_writes == 2);
    receiver_clock_tick(false, true);
    assert(rtc_writes == 3 && rtc_time == first_utc + 60 - 14400);
    expect_display("03:00");
    expect_status(CLOCK_OFFLINE);

    /* Reconnection starts a fresh request; a healthy clock refreshes at
       six-hour intervals without bombarding the NTP server. */
    receiver_clock_tick(true, true);
    assert(workers_created == 5 && worker);
    finish_worker(true, first_utc + 60);
    expect_server("162.159.200.1");
    uint64_t refreshed_at = now_ms;
    receiver_clock_tick(true, true);
    assert(rtc_writes == 4 && rtc_time == first_utc + 60 - 14400);
    expect_status(CLOCK_SYNCED);
    now_ms = refreshed_at + 6 * 60 * 60 * 1000 - 1;
    receiver_clock_tick(true, true);
    assert(workers_created == 5 && !worker);
    ++now_ms;
    receiver_clock_tick(true, true);
    assert(workers_created == 6 && worker);
    finish_worker(true, first_utc + 60 + 6 * 60 * 60);
    receiver_clock_tick(true, true);
    assert(rtc_writes == 5);
    expect_status(CLOCK_SYNCED);
    assert(queries == 6 && settings_saves == 3);

    /* Fixed offsets use the same UTC sample without DST or another request. */
    size_t fixed = receiver_zone_fixed(5 * 60 + 43);
    assert(fixed != SIZE_MAX);
    assert(receiver_clock_select_zone(fixed) == RECEIVER_SETTINGS_OK);
    expect_zone(fixed, true);
    assert(settings_saves == 4 && stored_zone == fixed);
    receiver_clock_tick(true, true);
    assert(receiver_clock_zone() == fixed && !strcmp(receiver_zone_name(fixed), "UTC+05:43"));
    assert(rtc_writes == 6 && rtc_time == first_utc + 60 + 6 * 60 * 60 + 5 * 3600 + 43 * 60);
    assert(queries == 6 && settings_saves == 4);

    /* Simulate a fresh startup load of the last fixed offset. It doesn't
       allocate another flash record. */
    receiver_clock_init();
    expect_zone(fixed, true);
    expect_status(CLOCK_OFFLINE);
    assert(settings_loads == 6 && settings_saves == 4);
    receiver_clock_tick(true, true);
    assert(workers_created == 7 && worker);
    finish_worker(true, first_utc);
    receiver_clock_tick(true, true);
    assert(rtc_time == first_utc + 5 * 3600 + 43 * 60);
    assert(rtc_writes == 7 && queries == 7 && settings_saves == 4);

    /* A persistence failure after synchronization still applies the chosen
       offset, and retrying the same choice only touches the settings. */
    save_status = RECEIVER_SETTINGS_IO_ERROR;
    assert(receiver_clock_select_zone(new_york) == RECEIVER_SETTINGS_IO_ERROR);
    expect_zone(new_york, false);
    receiver_clock_tick(true, true);
    assert(rtc_time == first_utc - 18000 && rtc_writes == 8);
    assert(stored_zone == fixed && settings_saves == 5);
    save_status = RECEIVER_SETTINGS_OK;
    assert(receiver_clock_select_zone(new_york) == RECEIVER_SETTINGS_OK);
    expect_zone(new_york, true);
    receiver_clock_tick(true, true);
    assert(stored_zone == new_york && settings_saves == 6 && rtc_writes == 8);

    assert(checkpoint_writes == rtc_writes && checkpoint_time == rtc_time);

    /* Disable checkpoint updates while keeping RTC synchronization enabled.
       The independently saved preferences survive a restart. */
    assert(receiver_clock_set_checkpoint(false) == RECEIVER_SETTINGS_OK);
    expect_checkpoint(false, true, RECEIVER_SETTINGS_MISSING);
    assert(!stored_checkpoint && stored_zone == new_york && settings_saves == 7);
    assert(receiver_clock_set_checkpoint(false) == RECEIVER_SETTINGS_OK);
    assert(settings_saves == 7);
    receiver_clock_init();
    expect_checkpoint(false, true, RECEIVER_SETTINGS_MISSING);
    receiver_clock_tick(true, true);
    finish_worker(true, first_utc);
    receiver_clock_tick(true, true);
    assert(rtc_writes == 9 && checkpoint_writes == 8 && rtc_time == first_utc - 18000);
    expect_status(CLOCK_SYNCED);

    /* Re-enabling with a current UTC sample updates the checkpoint. A
       persistence error affects only the saved preference; a BIOS flash
       error does not undo a successful RTC correction. */
    save_status = RECEIVER_SETTINGS_FULL;
    assert(receiver_clock_set_checkpoint(true) == RECEIVER_SETTINGS_FULL);
    expect_checkpoint(true, false, RECEIVER_SETTINGS_MISSING);
    checkpoint_write_status = RECEIVER_SETTINGS_FULL;
    receiver_clock_tick(true, false);
    assert(rtc_writes == 9 && checkpoint_writes == 8);
    receiver_clock_tick(true, true);
    assert(rtc_writes == 10 && checkpoint_writes == 9);
    expect_checkpoint(true, false, RECEIVER_SETTINGS_FULL);
    expect_status(CLOCK_SYNCED);
    save_status = RECEIVER_SETTINGS_OK;
    assert(receiver_clock_set_checkpoint(true) == RECEIVER_SETTINGS_OK);
    expect_checkpoint(true, true, RECEIVER_SETTINGS_FULL);
    assert(stored_checkpoint && stored_zone == new_york);
    receiver_clock_tick(true, true);
    assert(rtc_writes == 10 && checkpoint_writes == 9);

    /* Validate Gregorian calendar math and leap-year boundaries. */
    assert(receiver_clock_days_in_month(2000, 2) == 29);
    assert(receiver_clock_days_in_month(2024, 2) == 29);
    assert(receiver_clock_days_in_month(2025, 2) == 28);
    assert(receiver_clock_days_in_month(2026, 4) == 30);
    int64_t unix_secs = -1;
    assert(receiver_clock_make_unix(&(struct receiver_clock_time){1970, 1, 1, 0, 0, true}, &unix_secs) &&
           unix_secs == 0);
    assert(receiver_clock_make_unix(&(struct receiver_clock_time){2000, 2, 29, 0, 0, true}, &unix_secs) &&
           unix_secs == INT64_C(951782400));
    assert(receiver_clock_make_unix(&(struct receiver_clock_time){2026, 12, 23, 9, 53, true}, &unix_secs));
    time_t check_t = (time_t)unix_secs;
    struct tm check_tm;
    assert(gmtime_r(&check_t, &check_tm) && check_tm.tm_year + 1900 == 2026 &&
           check_tm.tm_mon + 1 == 12 && check_tm.tm_mday == 23 &&
           check_tm.tm_hour == 9 && check_tm.tm_min == 53 && check_tm.tm_sec == 0);
    assert(!receiver_clock_make_unix(&(struct receiver_clock_time){2025, 2, 29, 0, 0, true}, &unix_secs));
    assert(!receiver_clock_make_unix(&(struct receiver_clock_time){1969, 12, 31, 23, 59, true}, &unix_secs));
    assert(!receiver_clock_make_unix(&(struct receiver_clock_time){2086, 1, 1, 0, 0, true}, &unix_secs));

    /* Switching to manual mode cancels in-flight NTP replies and stops polling. */
    checkpoint_write_status = RECEIVER_SETTINGS_OK;
    now_ms += 6 * 60 * 60 * 1000;
    receiver_clock_tick(true, true);
    assert(worker != NULL);
    assert(receiver_clock_set_ntp(false) == RECEIVER_SETTINGS_OK);
    expect_ntp(false, true);
    expect_status(CLOCK_MANUAL);
    assert(!stored_ntp);
    unsigned before_writes = rtc_writes;
    unsigned before_checkpoints = checkpoint_writes;
    finish_worker(true, first_utc + 999999);
    receiver_clock_tick(true, true);
    assert(rtc_writes == before_writes && checkpoint_writes == before_checkpoints && !worker);
    expect_status(CLOCK_MANUAL);

    /* Manual clock writes RTC, updates checkpoint when enabled, and stays manual across restart. */
    enum receiver_settings_status prefs_res = RECEIVER_SETTINGS_INVALID;
    enum receiver_settings_status cp_res = RECEIVER_SETTINGS_INVALID;
    struct receiver_clock_time manual = {2026, 12, 23, 14, 45, true};
    assert(receiver_clock_set_manual(&manual, &prefs_res, &cp_res));
    assert(prefs_res == RECEIVER_SETTINGS_OK && cp_res == RECEIVER_SETTINGS_OK);
    assert(rtc_writes == before_writes + 1 && checkpoint_writes == before_checkpoints + 1);
    expect_display("14:45");
    struct receiver_clock_snapshot snap;
    receiver_clock_read(&snap);
    assert(snap.local.valid && snap.local.year == 2026 && snap.local.month == 12 &&
           snap.local.day == 23 && snap.local.hour == 14 && snap.local.minute == 45);

    /* Manual clock persists disabled NTP across restart and never starts NTP queries. */
    unsigned before_workers = workers_created;
    receiver_clock_init();
    expect_ntp(false, true);
    expect_status(CLOCK_MANUAL);
    receiver_clock_tick(true, true);
    assert(workers_created == before_workers && !worker);

    /* Re-enabling NTP starts syncing immediately on the next tick. */
    assert(receiver_clock_set_ntp(true) == RECEIVER_SETTINGS_OK);
    expect_ntp(true, true);
    receiver_clock_tick(true, true);
    assert(workers_created == before_workers + 1 && worker != NULL);
    finish_worker(true, first_utc);
    receiver_clock_tick(true, true);
    expect_status(CLOCK_SYNCED);

    /* Setting manual clock while NTP is active switches to manual mode; a failed RTC write leaves NTP active. */
    fail_rtc_write = true;
    assert(!receiver_clock_set_manual(&manual, &prefs_res, &cp_res));
    expect_ntp(true, true);
    fail_rtc_write = false;
    assert(receiver_clock_set_manual(&manual, &prefs_res, &cp_res));
    expect_ntp(false, true);
    expect_status(CLOCK_MANUAL);
    assert(prefs_res == RECEIVER_SETTINGS_OK && cp_res == RECEIVER_SETTINGS_OK);

    puts("Receiver clock lifecycle tests passed");
    return 0;
}
