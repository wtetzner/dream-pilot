#ifndef RECEIVER_SETTINGS_H
#define RECEIVER_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum receiver_settings_status {
    RECEIVER_SETTINGS_OK,
    RECEIVER_SETTINGS_MISSING,
    RECEIVER_SETTINGS_UNAVAILABLE,
    RECEIVER_SETTINGS_FULL,
    RECEIVER_SETTINGS_IO_ERROR,
    RECEIVER_SETTINGS_INVALID,
};

enum receiver_system_language {
    RECEIVER_LANG_JAPANESE = 0,
    RECEIVER_LANG_ENGLISH = 1,
    RECEIVER_LANG_GERMAN = 2,
    RECEIVER_LANG_FRENCH = 3,
    RECEIVER_LANG_SPANISH = 4,
    RECEIVER_LANG_ITALIAN = 5,
    RECEIVER_LANG_COUNT = 6,
};

enum receiver_games_layout {
    RECEIVER_GAMES_LAYOUT_LIST = 0,
    RECEIVER_GAMES_LAYOUT_GRID = 1,
    RECEIVER_GAMES_LAYOUT_COMPACT = 2,
    RECEIVER_GAMES_LAYOUT_CAROUSEL = 3,
    RECEIVER_GAMES_LAYOUT_LARGE = 4,
    RECEIVER_GAMES_LAYOUT_COUNT = 5,
};

struct receiver_preferences {
    size_t zone;
    bool checkpoint;
    bool ntp_enabled;
    bool force_vga;
    bool fast_boot;
    uint8_t games_layout;
};

struct receiver_system_settings {
    unsigned language;
    bool stereo;
    bool autostart;
};

/* Console-local preferences in the system flash's game settings partition.
   Loading initializes the output to UTC with NTP and checkpoint updates
   enabled if no saved settings can be read. */
enum receiver_settings_status receiver_settings_load(struct receiver_preferences *prefs);
enum receiver_settings_status receiver_settings_save(const struct receiver_preferences *prefs);
const char *receiver_settings_error(enum receiver_settings_status status);

enum {
    /* Refresh the BIOS checkpoint on forward progression at most once every
       14 days (safely inside the stock BIOS's ~30-day forward window);
       backward adjustments always write immediately so the BIOS never sees
       the RTC earlier than its stored checkpoint. */
    RECEIVER_CHECKPOINT_REFRESH_SECONDS = 14 * 24 * 60 * 60,
    RECEIVER_NAME_MAX = 32,
    RECEIVER_HOSTNAME_MAX = 23,
};

/* Refresh the BIOS system settings timestamp in partition 2 when the clock
   moves behind the stored checkpoint or forward by at least
   RECEIVER_CHECKPOINT_REFRESH_SECONDS, preserving all other settings. The
   supplied time is the local wall clock in Unix seconds. */
enum receiver_settings_status receiver_settings_save_checkpoint(int64_t local_unix_seconds);

/* Read and update the BIOS language, audio, and auto-start settings stored in
   partition 2 (FLASHROM_B1_SYSCFG), preserving the timestamp and all other bytes. */
enum receiver_settings_status receiver_settings_load_system(struct receiver_system_settings *settings);
enum receiver_settings_status receiver_settings_save_system(const struct receiver_system_settings *settings);
const char *receiver_settings_system_error(enum receiver_settings_status status);

/* Validate and persist DreamPilot's console display name in partition 3
   (FLASHROM_PT_SETTINGS, DREAMPILOT slot block 2). An empty string clears it. */
bool receiver_settings_valid_name(const char *name);
enum receiver_settings_status receiver_settings_load_name(char *out, size_t size);
enum receiver_settings_status receiver_settings_save_name(const char *name);
const char *receiver_settings_name_error(enum receiver_settings_status status);

/* Validate and persist the Sega / KOS ISP hostname in partition 2
   (FLASHROM_B1_IP_SETTINGS, block 0xE0), preserving all IP settings. */
bool receiver_settings_valid_hostname(const char *hostname);
enum receiver_settings_status receiver_settings_load_hostname(char *out, size_t size);
enum receiver_settings_status receiver_settings_save_hostname(const char *hostname);
const char *receiver_settings_hostname_error(enum receiver_settings_status status);

#endif
