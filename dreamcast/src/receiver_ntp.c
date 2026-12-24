#include "receiver_ntp.h"

#include <string.h>

#define NTP_UNIX_DELTA UINT64_C(2208988800)
#define UTC_2000 UINT64_C(946684800)
#define RTC_MAX_UNIX (UINT64_C(4294967295) - UINT64_C(631152000))

static uint32_t read_be32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
           (uint32_t)bytes[2] << 8 | bytes[3];
}

void receiver_ntp_request(uint8_t request[RECEIVER_NTP_PACKET_SIZE], uint64_t timestamp) {
    memset(request, 0, RECEIVER_NTP_PACKET_SIZE);
    request[0] = 0x23; /* NTP version 4, client mode. */
    if(!timestamp)
        timestamp = 1;
    for(unsigned i = 0; i < 8; ++i)
        request[40 + i] = (uint8_t)(timestamp >> (56 - i * 8));
}

static bool timestamp_ms(const uint8_t *bytes, int64_t *out) {
    uint64_t seconds = read_be32(bytes);
    uint32_t fraction = read_be32(bytes + 4);
    if(!seconds && !fraction)
        return false;

    /* The RTC represents modern dates through 2086. Unfold the NTP era
       independently of the console clock, including the 2036 rollover. */
    if(seconds < NTP_UNIX_DELTA + UTC_2000)
        seconds += UINT64_C(1) << 32;
    seconds -= NTP_UNIX_DELTA;
    if(seconds < UTC_2000 || seconds > RTC_MAX_UNIX)
        return false;
    *out = (int64_t)(seconds * 1000 + ((uint64_t)fraction * 1000 >> 32));
    return true;
}

bool receiver_ntp_reply(const uint8_t *reply, size_t size,
                        const uint8_t request[RECEIVER_NTP_PACKET_SIZE],
                        uint64_t round_trip_ms, int64_t *utc_ms) {
    if(size < RECEIVER_NTP_PACKET_SIZE || round_trip_ms > 10000)
        return false;
    unsigned version = (reply[0] >> 3) & 7;
    if((reply[0] >> 6) == 3 || (reply[0] & 7) != 4 ||
       (version != 3 && version != 4) || reply[1] < 1 || reply[1] > 15 ||
       memcmp(reply + 24, request + 40, 8))
        return false;

    int64_t received, sent;
    if(!timestamp_ms(reply + 32, &received) || !timestamp_ms(reply + 40, &sent) ||
       sent < received || (uint64_t)(sent - received) > round_trip_ms + 2)
        return false;

    /* Remove the server's processing time before estimating one-way travel.
       The two local timestamps come from the monotonic timer. */
    int64_t travel = (int64_t)round_trip_ms - (sent - received);
    *utc_ms = sent + (travel > 0 ? travel / 2 : 0);
    return true;
}

unsigned receiver_ntp_retry_delay(unsigned failures) {
    static const unsigned delays[] = {5000, 15000, 30000, 60000, 120000, 300000};
    if(!failures)
        return 0;
    unsigned index = failures - 1;
    const unsigned last = sizeof(delays) / sizeof(delays[0]) - 1;
    return delays[index < last ? index : last];
}
