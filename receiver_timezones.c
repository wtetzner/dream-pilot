#include "receiver_timezones.h"

#include <string.h>

struct zone_transition {
    uint32_t utc_seconds;
    int32_t offset;
};

struct zone_definition {
    const char *name;
    uint32_t first_transition;
    uint32_t transition_count;
};

#include "receiver_timezones_data.h"

size_t receiver_zone_count(void) {
    return sizeof(zones) / sizeof(zones[0]);
}

size_t receiver_zone_fixed(int minutes) {
    if(minutes < RECEIVER_ZONE_MIN_OFFSET || minutes > RECEIVER_ZONE_MAX_OFFSET)
        return SIZE_MAX;
    return receiver_zone_count() + (size_t)(minutes - RECEIVER_ZONE_MIN_OFFSET);
}

bool receiver_zone_fixed_minutes(size_t index, int *minutes) {
    if(index < receiver_zone_count())
        return false;
    size_t fixed = index - receiver_zone_count();
    if(fixed >= sizeof(fixed_offset_names) / sizeof(fixed_offset_names[0]))
        return false;
    if(minutes)
        *minutes = (int)fixed + RECEIVER_ZONE_MIN_OFFSET;
    return true;
}

const char *receiver_zone_name(size_t index) {
    if(index < receiver_zone_count())
        return zones[index].name;
    if(receiver_zone_fixed_minutes(index, NULL))
        return fixed_offset_names[index - receiver_zone_count()];
    return NULL;
}

static bool decimal_digit(char c) {
    return c >= '0' && c <= '9';
}

static bool find_fixed_zone(const char *name, size_t *index) {
    /* The wire and display form always uses UTC followed by a signed HH:MM. */
    if(strlen(name) != 9 || strncmp(name, "UTC", 3) != 0 ||
       (name[3] != '+' && name[3] != '-') || name[6] != ':' ||
       !decimal_digit(name[4]) || !decimal_digit(name[5]) ||
       !decimal_digit(name[7]) || !decimal_digit(name[8]))
        return false;
    int hours = (name[4] - '0') * 10 + name[5] - '0';
    int minutes = (name[7] - '0') * 10 + name[8] - '0';
    if(minutes >= 60)
        return false;
    int offset = hours * 60 + minutes;
    if(name[3] == '-')
        offset = -offset;
    size_t fixed = receiver_zone_fixed(offset);
    if(fixed == SIZE_MAX)
        return false;
    *index = fixed;
    return true;
}

bool receiver_zone_find(const char *name, size_t *index) {
    if(!name || !index)
        return false;
    if(strcmp(name, zones[0].name) == 0) {
        *index = 0;
        return true;
    }
    if(find_fixed_zone(name, index))
        return true;
    size_t low = 1;
    size_t high = receiver_zone_count();
    while(low < high) {
        size_t middle = low + (high - low) / 2;
        int cmp = strcmp(name, zones[middle].name);
        if(cmp == 0) {
            *index = middle;
            return true;
        }
        if(cmp < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return false;
}

int receiver_zone_offset(size_t index, int64_t utc_seconds) {
    if(index >= receiver_zone_count()) {
        int minutes;
        return receiver_zone_fixed_minutes(index, &minutes) ? minutes * 60 : 0;
    }

    const struct zone_definition *zone = &zones[index];
    const struct zone_transition *transitions = zone_transitions + zone->first_transition;
    size_t low = 0;
    size_t high = zone->transition_count;
    /* Every sequence starts with its offset at the beginning of coverage. */
    while(low + 1 < high) {
        size_t middle = low + (high - low) / 2;
        if(utc_seconds < transitions[middle].utc_seconds)
            high = middle;
        else
            low = middle;
    }
    return transitions[low].offset;
}
