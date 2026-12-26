#ifndef CWA_WEATHER_H
#define CWA_WEATHER_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    CWA_OK = 0,
    CWA_ERR_NO_KEY,
    CWA_ERR_TLS_INIT,
    CWA_ERR_CONNECT,
    CWA_ERR_TIMEOUT,
    CWA_ERR_HTTP_UNAUTHORIZED,
    CWA_ERR_HTTP_STATUS,
    CWA_ERR_PARSE
} cwa_status_t;

typedef struct {
    int max_pop;          /* Maximum rainfall probability (%) during 09:00~19:00 */
    float avg_temp_c;     /* Average temperature (Celsius) during 09:00~19:00 */
    float avg_rh_pct;     /* Average relative humidity (%) during 09:00~19:00 */
    bool has_pop;
    bool has_temp;
    bool has_rh;
    bool is_tomorrow;     /* True if showing tomorrow's 09:00~19:00 (e.g. booted after 19:00) */
    int target_month;
    int target_day;
    int http_status;
} cwa_weather_report_t;

/*
 * Fetch 09:00~19:00 weather forecast from CWA Open Data (HTTPS).
 * - api_key: CWA authorization key (e.g. "CWA-...")
 * - dataset_id: e.g. "F-D0047-069" (New Taipei City 3-day / 3-hour forecast)
 * - location_encoded: URL-encoded district name, e.g. "%E6%9D%BF%E6%A9%8B%E5%8D%80" (Banqiao)
 * - utc_now: current UTC timestamp from NTP
 */
cwa_status_t cwa_fetch_daytime_weather(const char *api_key,
                                       const char *dataset_id,
                                       const char *location_encoded,
                                       time_t utc_now,
                                       cwa_weather_report_t *out_report);

const char *cwa_status_str(cwa_status_t st);

#endif /* CWA_WEATHER_H */
