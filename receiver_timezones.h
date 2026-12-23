#ifndef RECEIVER_TIMEZONES_H
#define RECEIVER_TIMEZONES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RECEIVER_ZONE_MIN_OFFSET = -12 * 60,
    RECEIVER_ZONE_MAX_OFFSET = 14 * 60,
};

/* Index zero is UTC. The remaining named zones are sorted alphabetically.
   Fixed-offset zone indices come after the named zone count. */
size_t receiver_zone_count(void);
const char *receiver_zone_name(size_t index);
bool receiver_zone_find(const char *name, size_t *index);
/* Convert fixed-offset zone indices to/from minutes east of UTC. An offset
   outside the supported range returns SIZE_MAX. */
bool receiver_zone_fixed_minutes(size_t index, int *minutes);
size_t receiver_zone_fixed(int minutes);

/* Seconds east of UTC at the given Unix time. The generated transition table
   covers 1970 through 2086 (the last possible year of the Dreamcast RTC).
   Outside that range the earliest/latest known offset is used. */
int receiver_zone_offset(size_t index, int64_t utc_seconds);

#endif
