#include "receiver_ntp.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void put_be32(uint8_t *p, uint32_t value) {
    for(unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (24 - i * 8));
}

static void put_timestamp(uint8_t *p, uint64_t unix_seconds, uint32_t fraction) {
    put_be32(p, (uint32_t)(unix_seconds + UINT64_C(2208988800)));
    put_be32(p + 4, fraction);
}

int main(void) {
    uint8_t request[RECEIVER_NTP_PACKET_SIZE], reply[RECEIVER_NTP_PACKET_SIZE] = {0};
    receiver_ntp_request(request, UINT64_C(0x123456789abcdef0));
    assert(request[0] == 0x23 && request[40] == 0x12 && request[47] == 0xf0);
    for(unsigned i = 1; i < 40; ++i)
        assert(!request[i]);

    reply[0] = 0x24;
    reply[1] = 2;
    memcpy(reply + 24, request + 40, 8);
    put_timestamp(reply + 32, 1767225600, 0x40000000);
    put_timestamp(reply + 40, 1767225600, 0x80000000);
    int64_t utc_ms;
    assert(receiver_ntp_reply(reply, sizeof(reply), request, 450, &utc_ms));
    assert(utc_ms == INT64_C(1767225600600));

    assert(!receiver_ntp_reply(reply, 47, request, 450, &utc_ms));
    reply[24] ^= 1;
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 450, &utc_ms));
    reply[24] ^= 1;
    reply[0] = 0xe4;
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 450, &utc_ms));
    reply[0] = 0x23;
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 450, &utc_ms));
    reply[0] = 0x24;
    reply[1] = 0;
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 450, &utc_ms));
    reply[1] = 2;
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 100, &utc_ms));

    /* An invalid or dead original RTC must not break post-2036 NTP dates. */
    put_timestamp(reply + 32, 2085978495, 0xe0000000);
    put_timestamp(reply + 40, 2085978496, 0x20000000);
    assert(receiver_ntp_reply(reply, sizeof(reply), request, 500, &utc_ms));
    assert(utc_ms == INT64_C(2085978496250));
    memset(reply + 40, 0, 8);
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 500, &utc_ms));
    put_timestamp(reply + 32, 0, 1);
    put_timestamp(reply + 40, 0, 2);
    assert(!receiver_ntp_reply(reply, sizeof(reply), request, 100, &utc_ms));

    assert(receiver_ntp_retry_delay(0) == 0);
    assert(receiver_ntp_retry_delay(1) == 5000);
    assert(receiver_ntp_retry_delay(2) == 15000);
    assert(receiver_ntp_retry_delay(6) == 300000);
    assert(receiver_ntp_retry_delay(1000) == 300000);
    puts("NTP packet and retry tests passed.");
}
