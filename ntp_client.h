#ifndef NTP_CLIENT_H
#define NTP_CLIENT_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/*
 * Query an NTP server and return current UTC Unix timestamp.
 * Safe to call from a FreeRTOS task after Wi-Fi is connected.
 */
bool ntp_sync_time(time_t *out_utc, uint32_t timeout_ms);

#endif /* NTP_CLIENT_H */
