#ifndef RECEIVER_CLOCK_H
#define RECEIVER_CLOCK_H

#include "receiver_settings.h"

#include <stdbool.h>
#include <stddef.h>

enum receiver_clock_status { CLOCK_OFFLINE, CLOCK_SYNCING, CLOCK_RETRYING, CLOCK_SYNCED };

/* Load the saved clock preferences before starting the clock or handling requests. */
void receiver_clock_init(void);

/* Tick from the receiver main thread. The NTP request itself uses a worker.
   allow_rtc_write is false during VMU filesystem or launch operations. */
void receiver_clock_tick(bool online, bool allow_rtc_write);
/* Apply a valid zone for this session and attempt to save it. */
enum receiver_settings_status receiver_clock_select_zone(size_t zone);
size_t receiver_clock_zone(void);
enum receiver_settings_status receiver_clock_set_checkpoint(bool enabled);
bool receiver_clock_checkpoint_enabled(void);
void receiver_clock_read(char clock[6], unsigned *zone, enum receiver_clock_status *status,
                         bool *zone_saved, bool *checkpoint_enabled, bool *checkpoint_saved,
                         enum receiver_settings_status *checkpoint_status);

#endif
