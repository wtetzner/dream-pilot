#include "receiver_clock.h"
#include "receiver_ntp.h"
#include "receiver_timezones.h"

#include <arpa/inet.h>
#include <errno.h>
#include <kos/mutex.h>
#include <kos/rtc.h>
#include <kos/thread.h>
#include <kos/timer.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum {
    NTP_TIMEOUT_MS = 5000,
    RTC_RETRY_MS = 5000,
    NTP_REFRESH_MS = 6 * 60 * 60 * 1000,
};

/* Cloudflare's public IPv4 NTP addresses work without DNS, including PPP
   setups which don't supply a DNS server. */
static const char *const ntp_servers[] = {"162.159.200.1", "162.159.200.123"};
static mutex_t clock_lock = MUTEX_INITIALIZER;
static struct {
    struct receiver_preferences preferences, saved_preferences;
    bool preferences_saved;
    enum receiver_settings_status checkpoint_status;
    unsigned connection_generation, failures, next_server;
    bool online, in_flight, have_utc, apply_pending, apply_failed;
    int applied_offset;
    int64_t utc_ms;
    uint64_t sample_at, next_attempt, next_apply;
} clock_state;

/* Only one request runs at a time, so this job remains valid until it finishes. */
static struct {
    unsigned connection_generation, server;
} ntp_job;

static bool ntp_query(unsigned server, int64_t *utc_ms, uint64_t *sample_at) {
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(123)};
    if(inet_pton(AF_INET, ntp_servers[server], &address.sin_addr) != 1)
        return false;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(fd < 0)
        return false;

    uint8_t request[RECEIVER_NTP_PACKET_SIZE];
    uint32_t seconds = (uint32_t)((uint64_t)time(NULL) + UINT64_C(2208988800));
    uint32_t fraction = (uint32_t)timer_ns_gettime64();
    receiver_ntp_request(request, (uint64_t)seconds << 32 | fraction);
    uint64_t started = timer_ms_gettime64();
    bool success = false;
    if(sendto(fd, request, sizeof(request), MSG_DONTWAIT,
              (const struct sockaddr *)&address, sizeof(address)) == sizeof(request)) {
        while(timer_ms_gettime64() - started < NTP_TIMEOUT_MS) {
            uint8_t reply[512];
            struct sockaddr_in source;
            socklen_t source_size = sizeof(source);
            ssize_t bytes = recvfrom(fd, reply, sizeof(reply), MSG_DONTWAIT,
                                     (struct sockaddr *)&source, &source_size);
            uint64_t received = timer_ms_gettime64();
            if(bytes > 0 && source_size == sizeof(source) && source.sin_family == AF_INET &&
               source.sin_port == address.sin_port && source.sin_addr.s_addr == address.sin_addr.s_addr &&
               receiver_ntp_reply(reply, (size_t)bytes, request, received - started, utc_ms)) {
                *sample_at = received;
                success = true;
                break;
            }
            if(bytes < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                break;
            thd_sleep(20);
        }
    }
    close(fd);
    return success;
}

bool receiver_clock_make_unix(const struct receiver_clock_time *local, int64_t *unix_seconds) {
    if(!local || !unix_seconds ||
       local->year < RECEIVER_CLOCK_MIN_YEAR || local->year > RECEIVER_CLOCK_MAX_YEAR ||
       local->month < 1 || local->month > 12 ||
       local->day < 1 || local->day > receiver_clock_days_in_month(local->year, local->month) ||
       local->hour > 23 || local->minute > 59)
        return false;
    int64_t y = (int64_t)local->year - (local->month <= 2 ? 1 : 0);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t m = local->month;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + local->day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    *unix_seconds = days * 86400 + (int64_t)local->hour * 3600 + (int64_t)local->minute * 60;
    return true;
}

static void *sync_clock(void *unused) {
    (void)unused;
    int64_t utc_ms;
    uint64_t sample_at;
    unsigned generation = ntp_job.connection_generation;
    bool success = ntp_query(ntp_job.server, &utc_ms, &sample_at);
    uint64_t now = timer_ms_gettime64();
    mutex_lock(&clock_lock);
    clock_state.in_flight = false;
    /* Ignore an answer from a connection or NTP mode that has since changed. */
    if(clock_state.online && clock_state.preferences.ntp_enabled &&
       generation == clock_state.connection_generation) {
        if(success) {
            clock_state.have_utc = true;
            clock_state.utc_ms = utc_ms;
            clock_state.sample_at = sample_at;
            clock_state.apply_pending = true;
            clock_state.next_apply = now;
            clock_state.failures = 0;
            clock_state.next_attempt = now + NTP_REFRESH_MS;
        } else {
            if(clock_state.failures < 6)
                ++clock_state.failures;
            clock_state.next_attempt = now + receiver_ntp_retry_delay(clock_state.failures);
        }
    }
    mutex_unlock(&clock_lock);
    return NULL;
}

void receiver_clock_init(void) {
    mutex_lock(&clock_lock);
    memset(&clock_state, 0, sizeof(clock_state));
    struct receiver_preferences preferences = {
        .zone = 0, .checkpoint = true, .ntp_enabled = true,
        .force_vga = true, .fast_boot = false,
        .games_layout = RECEIVER_GAMES_LAYOUT_LIST,
    };
    clock_state.preferences_saved = receiver_settings_load(&preferences) == RECEIVER_SETTINGS_OK &&
                                    receiver_zone_name(preferences.zone) != NULL;
    clock_state.preferences = clock_state.preferences_saved ? preferences :
        (struct receiver_preferences){
            .zone = 0, .checkpoint = true, .ntp_enabled = true,
            .force_vga = true, .fast_boot = false,
            .games_layout = RECEIVER_GAMES_LAYOUT_LIST,
        };
    clock_state.saved_preferences = clock_state.preferences;
    clock_state.checkpoint_status = RECEIVER_SETTINGS_MISSING;
    mutex_unlock(&clock_lock);
}

void receiver_clock_tick(bool online, bool allow_rtc_write) {
    mutex_lock(&clock_lock);
    uint64_t now = timer_ms_gettime64();
    if(online != clock_state.online) {
        clock_state.online = online;
        ++clock_state.connection_generation;
        if(online) {
            clock_state.failures = 0;
            clock_state.next_server = 0;
            clock_state.next_attempt = now;
        }
    }

    if(!clock_state.preferences.ntp_enabled) {
        mutex_unlock(&clock_lock);
        return;
    }

    if(clock_state.have_utc && allow_rtc_write) {
        /* Retain UTC independently of the local-time-only hardware clock.
           Reapply the selected zone after a change or its DST transition. */
        int64_t utc = (clock_state.utc_ms + (int64_t)(now - clock_state.sample_at) + 500) / 1000;
        int offset = receiver_zone_offset(clock_state.preferences.zone, utc);
        if((clock_state.apply_pending || offset != clock_state.applied_offset) && now >= clock_state.next_apply) {
            if(rtc_set_unix_secs((time_t)(utc + offset)) == 0) {
                clock_state.applied_offset = offset;
                clock_state.apply_pending = false;
                clock_state.apply_failed = false;
                /* The BIOS stores the local RTC time, so refresh the checkpoint
                   only after a successful RTC write based on a trusted sample.
                   This also covers changes in zone or daylight-saving offset. */
                if(clock_state.preferences.checkpoint)
                    clock_state.checkpoint_status = receiver_settings_save_checkpoint(utc + offset);
            } else {
                clock_state.apply_pending = true;
                clock_state.apply_failed = true;
                clock_state.next_apply = now + RTC_RETRY_MS;
            }
        }
    }
    if(online && !clock_state.in_flight && now >= clock_state.next_attempt) {
        clock_state.in_flight = true;
        ntp_job.connection_generation = clock_state.connection_generation;
        ntp_job.server = clock_state.next_server;
        clock_state.next_server = (clock_state.next_server + 1) % (sizeof(ntp_servers) / sizeof(ntp_servers[0]));
        if(!thd_create(true, sync_clock, NULL)) {
            clock_state.in_flight = false;
            if(clock_state.failures < 6)
                ++clock_state.failures;
            clock_state.next_attempt = now + receiver_ntp_retry_delay(clock_state.failures);
        }
    }
    mutex_unlock(&clock_lock);
}

static enum receiver_settings_status save_preferences(void) {
    if(clock_state.preferences_saved &&
       clock_state.saved_preferences.zone == clock_state.preferences.zone &&
       clock_state.saved_preferences.checkpoint == clock_state.preferences.checkpoint &&
       clock_state.saved_preferences.ntp_enabled == clock_state.preferences.ntp_enabled &&
       clock_state.saved_preferences.force_vga == clock_state.preferences.force_vga &&
       clock_state.saved_preferences.fast_boot == clock_state.preferences.fast_boot &&
       clock_state.saved_preferences.games_layout == clock_state.preferences.games_layout)
        return RECEIVER_SETTINGS_OK;

    enum receiver_settings_status status = receiver_settings_save(&clock_state.preferences);
    if(status == RECEIVER_SETTINGS_OK) {
        clock_state.saved_preferences = clock_state.preferences;
        clock_state.preferences_saved = true;
    }
    return status;
}

enum receiver_settings_status receiver_clock_select_zone(size_t zone) {
    if(!receiver_zone_name(zone))
        return RECEIVER_SETTINGS_INVALID;
    mutex_lock(&clock_lock);
    if(zone != clock_state.preferences.zone) {
        clock_state.preferences.zone = zone;
        clock_state.apply_pending = clock_state.preferences.ntp_enabled && clock_state.have_utc;
        clock_state.next_apply = 0;
    }
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

size_t receiver_clock_zone(void) {
    mutex_lock(&clock_lock);
    size_t zone = clock_state.preferences.zone;
    mutex_unlock(&clock_lock);
    return zone;
}

enum receiver_settings_status receiver_clock_set_ntp(bool enabled) {
    mutex_lock(&clock_lock);
    if(enabled != clock_state.preferences.ntp_enabled) {
        clock_state.preferences.ntp_enabled = enabled;
        ++clock_state.connection_generation;
        clock_state.failures = 0;
        clock_state.apply_failed = false;
        if(!enabled) {
            clock_state.have_utc = false;
            clock_state.apply_pending = false;
        } else {
            clock_state.next_server = 0;
            clock_state.next_attempt = 0;
        }
    }
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

bool receiver_clock_ntp_enabled(void) {
    mutex_lock(&clock_lock);
    bool enabled = clock_state.preferences.ntp_enabled;
    mutex_unlock(&clock_lock);
    return enabled;
}

bool receiver_clock_set_manual(const struct receiver_clock_time *local,
                               enum receiver_settings_status *prefs_status,
                               enum receiver_settings_status *checkpoint_status) {
    int64_t seconds;
    if(!receiver_clock_make_unix(local, &seconds))
        return false;
    mutex_lock(&clock_lock);
    if(rtc_set_unix_secs((time_t)seconds) != 0) {
        mutex_unlock(&clock_lock);
        return false;
    }
    if(clock_state.preferences.ntp_enabled) {
        clock_state.preferences.ntp_enabled = false;
        ++clock_state.connection_generation;
    }
    clock_state.have_utc = false;
    clock_state.apply_pending = false;
    clock_state.apply_failed = false;
    clock_state.failures = 0;
    enum receiver_settings_status saved = save_preferences();
    enum receiver_settings_status cp = RECEIVER_SETTINGS_MISSING;
    if(clock_state.preferences.checkpoint) {
        cp = receiver_settings_save_checkpoint(seconds);
        clock_state.checkpoint_status = cp;
    }
    mutex_unlock(&clock_lock);
    if(prefs_status)
        *prefs_status = saved;
    if(checkpoint_status)
        *checkpoint_status = cp;
    return true;
}

enum receiver_settings_status receiver_clock_set_checkpoint(bool enabled) {
    mutex_lock(&clock_lock);
    if(enabled != clock_state.preferences.checkpoint) {
        clock_state.preferences.checkpoint = enabled;
        clock_state.checkpoint_status = RECEIVER_SETTINGS_MISSING;
        if(enabled && clock_state.preferences.ntp_enabled && clock_state.have_utc) {
            clock_state.apply_pending = true;
            clock_state.next_apply = 0;
        }
    }
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

bool receiver_clock_checkpoint_enabled(void) {
    mutex_lock(&clock_lock);
    bool enabled = clock_state.preferences.checkpoint;
    mutex_unlock(&clock_lock);
    return enabled;
}

enum receiver_settings_status receiver_clock_set_force_vga(bool enabled) {
    mutex_lock(&clock_lock);
    clock_state.preferences.force_vga = enabled;
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

bool receiver_clock_force_vga_enabled(void) {
    mutex_lock(&clock_lock);
    bool enabled = clock_state.preferences.force_vga;
    mutex_unlock(&clock_lock);
    return enabled;
}

enum receiver_settings_status receiver_clock_set_fast_boot(bool enabled) {
    mutex_lock(&clock_lock);
    clock_state.preferences.fast_boot = enabled;
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

bool receiver_clock_fast_boot_enabled(void) {
    mutex_lock(&clock_lock);
    bool enabled = clock_state.preferences.fast_boot;
    mutex_unlock(&clock_lock);
    return enabled;
}

enum receiver_settings_status receiver_clock_set_games_layout(uint8_t layout) {
    if(layout >= RECEIVER_GAMES_LAYOUT_COUNT)
        return RECEIVER_SETTINGS_INVALID;
    mutex_lock(&clock_lock);
    clock_state.preferences.games_layout = layout;
    enum receiver_settings_status status = save_preferences();
    mutex_unlock(&clock_lock);
    return status;
}

uint8_t receiver_clock_games_layout(void) {
    mutex_lock(&clock_lock);
    uint8_t layout = clock_state.preferences.games_layout;
    mutex_unlock(&clock_lock);
    return layout;
}

void receiver_clock_read(struct receiver_clock_snapshot *out) {
    memset(out, 0, sizeof(*out));
    mutex_lock(&clock_lock);
    out->zone = (unsigned)clock_state.preferences.zone;
    out->zone_saved = clock_state.preferences_saved &&
                      clock_state.saved_preferences.zone == clock_state.preferences.zone;
    out->ntp_enabled = clock_state.preferences.ntp_enabled;
    out->ntp_saved = clock_state.preferences_saved &&
                     clock_state.saved_preferences.ntp_enabled == clock_state.preferences.ntp_enabled;
    out->checkpoint = clock_state.preferences.checkpoint;
    out->checkpoint_saved = clock_state.preferences_saved &&
        clock_state.saved_preferences.checkpoint == clock_state.preferences.checkpoint;
    out->force_vga = clock_state.preferences.force_vga;
    out->force_vga_saved = clock_state.preferences_saved &&
        clock_state.saved_preferences.force_vga == clock_state.preferences.force_vga;
    out->fast_boot = clock_state.preferences.fast_boot;
    out->fast_boot_saved = clock_state.preferences_saved &&
        clock_state.saved_preferences.fast_boot == clock_state.preferences.fast_boot;
    out->games_layout = clock_state.preferences.games_layout;
    out->games_layout_saved = clock_state.preferences_saved &&
        clock_state.saved_preferences.games_layout == clock_state.preferences.games_layout;
    out->checkpoint_status = clock_state.checkpoint_status;
    if(!clock_state.preferences.ntp_enabled)
        out->status = CLOCK_MANUAL;
    else if(!clock_state.online)
        out->status = CLOCK_OFFLINE;
    else if(clock_state.in_flight || (clock_state.apply_pending && !clock_state.apply_failed))
        out->status = CLOCK_SYNCING;
    else if(clock_state.failures || clock_state.apply_failed)
        out->status = CLOCK_RETRYING;
    else
        out->status = clock_state.have_utc ? CLOCK_SYNCED : CLOCK_SYNCING;
    time_t local = time(NULL); /* KOS's RTC is already local wall time. */
    mutex_unlock(&clock_lock);
    struct tm tm;
    if(local == (time_t)-1 || !gmtime_r(&local, &tm) || !strftime(out->clock, sizeof(out->clock), "%H:%M", &tm))
        memcpy(out->clock, "--:--", 6);
    else {
        int year = tm.tm_year + 1900;
        if(year >= RECEIVER_CLOCK_MIN_YEAR && year <= RECEIVER_CLOCK_MAX_YEAR) {
            out->local = (struct receiver_clock_time){
                .year = (uint16_t)year,
                .month = (uint8_t)(tm.tm_mon + 1),
                .day = (uint8_t)tm.tm_mday,
                .hour = (uint8_t)tm.tm_hour,
                .minute = (uint8_t)tm.tm_min,
                .valid = true,
            };
        }
    }
}
