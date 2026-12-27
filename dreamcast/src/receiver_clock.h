#ifndef RECEIVER_CLOCK_H
#define RECEIVER_CLOCK_H

#include "receiver_settings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RECEIVER_CLOCK_MIN_YEAR = 1970,
    RECEIVER_CLOCK_MAX_YEAR = 2085,
};

enum receiver_clock_status {
    CLOCK_MANUAL,
    CLOCK_OFFLINE,
    CLOCK_SYNCING,
    CLOCK_RETRYING,
    CLOCK_SYNCED,
};

struct receiver_clock_time {
    uint16_t year;
    uint8_t month, day, hour, minute;
    bool valid;
};

struct receiver_clock_snapshot {
    char clock[6];
    struct receiver_clock_time local;
    unsigned zone;
    enum receiver_clock_status status;
    bool zone_saved;
    bool ntp_enabled, ntp_saved;
    bool checkpoint, checkpoint_saved;
    bool force_vga, force_vga_saved;
    bool fast_boot, fast_boot_saved;
    uint8_t games_layout;
    bool games_layout_saved;
    enum receiver_settings_status checkpoint_status;
};

static inline unsigned receiver_clock_days_in_month(unsigned year, unsigned month) {
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if(month < 1 || month > 12)
        return 0;
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : days[month - 1];
}

/* Convert a local Gregorian wall time in [1970, 2085] to Unix seconds. */
bool receiver_clock_make_unix(const struct receiver_clock_time *local, int64_t *unix_seconds);

/* Load the saved clock preferences before starting the clock or handling requests. */
void receiver_clock_init(void);

/* Tick from the receiver main thread. The NTP request itself uses a worker.
   allow_rtc_write is false during VMU filesystem or launch operations. */
void receiver_clock_tick(bool online, bool allow_rtc_write);
/* Apply a valid zone for this session and attempt to save it. */
enum receiver_settings_status receiver_clock_select_zone(size_t zone);
size_t receiver_clock_zone(void);
enum receiver_settings_status receiver_clock_set_ntp(bool enabled);
bool receiver_clock_ntp_enabled(void);
/* Write the RTC to the given local wall time, switch to manual mode, save
   preferences, and refresh the BIOS checkpoint when enabled. Caller must
   serialize RTC access with VMU operations. Returns false if the RTC write
   or timestamp validation fails. */
bool receiver_clock_set_manual(const struct receiver_clock_time *local,
                               enum receiver_settings_status *prefs_status,
                               enum receiver_settings_status *checkpoint_status);
enum receiver_settings_status receiver_clock_set_checkpoint(bool enabled);
bool receiver_clock_checkpoint_enabled(void);
enum receiver_settings_status receiver_clock_set_force_vga(bool enabled);
bool receiver_clock_force_vga_enabled(void);
enum receiver_settings_status receiver_clock_set_fast_boot(bool enabled);
bool receiver_clock_fast_boot_enabled(void);
enum receiver_settings_status receiver_clock_set_games_layout(uint8_t layout);
uint8_t receiver_clock_games_layout(void);
void receiver_clock_read(struct receiver_clock_snapshot *out);

#endif
