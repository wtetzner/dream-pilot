#ifndef RECEIVER_NTP_H
#define RECEIVER_NTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RECEIVER_NTP_PACKET_SIZE = 48 };

void receiver_ntp_request(uint8_t request[RECEIVER_NTP_PACKET_SIZE], uint64_t timestamp);
/* Estimate UTC at receipt, even if the console's original time was wrong. */
bool receiver_ntp_reply(const uint8_t *reply, size_t size,
                        const uint8_t request[RECEIVER_NTP_PACKET_SIZE],
                        uint64_t round_trip_ms, int64_t *utc_ms);
unsigned receiver_ntp_retry_delay(unsigned failures);

#endif
