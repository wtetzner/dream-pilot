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

struct receiver_preferences {
    size_t zone;
    bool update_checkpoint;
};

/* Console-local preferences in the system flash's game settings partition.
   Loading initializes the output to UTC and updates enabled if no saved
   settings can be read. */
enum receiver_settings_status receiver_settings_load(struct receiver_preferences *prefs);
enum receiver_settings_status receiver_settings_save(const struct receiver_preferences *prefs);
const char *receiver_settings_error(enum receiver_settings_status status);

/* Refresh the BIOS system settings timestamp in partition 2, preserving all
   other settings. The supplied time is the local wall clock in Unix seconds. */
enum receiver_settings_status receiver_settings_save_checkpoint(int64_t local_unix_seconds);

#endif
