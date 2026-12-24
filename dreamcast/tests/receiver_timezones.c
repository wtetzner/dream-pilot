#include "receiver_timezones.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_offset(const char *name, int64_t utc_seconds, int offset) {
    size_t index;
    assert(receiver_zone_find(name, &index));
    assert(receiver_zone_offset(index, utc_seconds) == offset);
}

int main(void) {
    assert(receiver_zone_count() > 400);
    assert(strcmp(receiver_zone_name(0), "UTC") == 0);
    for(size_t i = 0; i < receiver_zone_count(); ++i) {
        size_t index;
        const char *name = receiver_zone_name(i);
        assert(receiver_zone_find(name, &index));
        assert(i == index);
        if(i > 1)
            assert(strcmp(receiver_zone_name(i - 1), name) < 0);
    }
    size_t index;
    assert(!receiver_zone_find("No/Such_Zone", &index));
    assert(receiver_zone_name(SIZE_MAX) == NULL);
    assert(receiver_zone_offset(SIZE_MAX, 0) == 0);
    check_offset("UTC", 1772953200, 0);

    /* US and European transitions, immediately before and after each change. */
    check_offset("America/New_York", 1772953199, -18000);
    check_offset("America/New_York", 1772953200, -14400);
    check_offset("America/New_York", 1793512799, -14400);
    check_offset("America/New_York", 1793512800, -18000);
    check_offset("Europe/London", 1774745999, 0);
    check_offset("Europe/London", 1774746000, 3600);

    /* Southern hemisphere rules, half-hour DST and quarter-hour offsets. */
    check_offset("Australia/Lord_Howe", 1775314799, 39600);
    check_offset("Australia/Lord_Howe", 1775314800, 37800);
    check_offset("Australia/Lord_Howe", 1791041399, 37800);
    check_offset("Australia/Lord_Howe", 1791041400, 39600);
    check_offset("Pacific/Chatham", 1767225600, 49500);
    check_offset("Pacific/Chatham", 1782864000, 45900);

    /* Historical transitions can change offsets by amounts other than hours,
       and some have a transition time or offset that is not minute-aligned. */
    check_offset("Asia/Kathmandu", 504901799, 19800);
    check_offset("Asia/Kathmandu", 504901800, 20700);
    check_offset("Africa/Monrovia", 63593069, -2670);
    check_offset("Africa/Monrovia", 63593070, 0);

    /* Beyond 2038 and through the last year representable by the DC RTC. */
    check_offset("America/New_York", INT64_C(3666581999), -18000);
    check_offset("America/New_York", INT64_C(3666582000), -14400);
    check_offset("America/New_York", INT64_C(3687141599), -14400);
    check_offset("America/New_York", INT64_C(3687141600), -18000);
    check_offset("Australia/Lord_Howe", INT64_C(3660681600), 39600);
    check_offset("Australia/Lord_Howe", INT64_C(3676320000), 37800);

    /* Fixed offsets are stored independently from the named-zone table.
       Every minute offset in the allowed range has a stable round trip. */
    for(int minutes = RECEIVER_ZONE_MIN_OFFSET; minutes <= RECEIVER_ZONE_MAX_OFFSET; ++minutes) {
        size_t fixed = receiver_zone_fixed(minutes);
        int decoded;
        assert(fixed >= receiver_zone_count() && fixed != SIZE_MAX);
        assert(receiver_zone_fixed_minutes(fixed, &decoded));
        assert(decoded == minutes);
        const char *name = receiver_zone_name(fixed);
        assert(receiver_zone_find(name, &index) && index == fixed);
        assert(receiver_zone_offset(fixed, 0) == minutes * 60);
        assert(receiver_zone_offset(fixed, INT64_C(3687141600)) == minutes * 60);
    }
    assert(!receiver_zone_fixed_minutes(0, NULL));
    assert(!receiver_zone_fixed_minutes(SIZE_MAX, NULL));
    assert(receiver_zone_fixed(RECEIVER_ZONE_MIN_OFFSET - 1) == SIZE_MAX);
    assert(receiver_zone_fixed(RECEIVER_ZONE_MAX_OFFSET + 1) == SIZE_MAX);
    assert(strcmp(receiver_zone_name(receiver_zone_fixed(-720)), "UTC-12:00") == 0);
    assert(strcmp(receiver_zone_name(receiver_zone_fixed(840)), "UTC+14:00") == 0);
    assert(strcmp(receiver_zone_name(receiver_zone_fixed(1)), "UTC+00:01") == 0);
    assert(strcmp(receiver_zone_name(receiver_zone_fixed(-1)), "UTC-00:01") == 0);
    assert(receiver_zone_find("UTC+05:30", &index) && index == receiver_zone_fixed(330));
    assert(receiver_zone_find("UTC-08:17", &index) && index == receiver_zone_fixed(-497));
    assert(receiver_zone_find("UTC-00:00", &index) && index == receiver_zone_fixed(0));
    assert(strcmp(receiver_zone_name(index), "UTC+00:00") == 0);
    assert(!receiver_zone_find("UTC+14:01", &index));
    assert(!receiver_zone_find("UTC-12:01", &index));
    assert(!receiver_zone_find("UTC+09:60", &index));
    assert(!receiver_zone_find("UTC+9:00", &index));
    assert(!receiver_zone_find("UTC+09:0a", &index));
    assert(!receiver_zone_find("UTC09:00", &index));

    puts("Receiver timezone tests passed");
    return 0;
}
