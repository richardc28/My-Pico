#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "hardware/gpio.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "cwa_weather.h"
#include "grove_rgb_lcd.h"
#include "grove_temp_sensor.h"
#include "ntp_client.h"

#ifdef HAS_USER_SECRETS
#include "secrets.h"
#else
#include "secrets.h.example"
#endif

/* Fallback defaults so existing user secrets.h continues to compile without edits */
#ifndef GROVE_BUTTON_GPIO
#define GROVE_BUTTON_GPIO    18   /* Grove Shield D18 (GP18) */
#endif

#ifndef LCD_AWAKE_SECONDS
#define LCD_AWAKE_SECONDS    60   /* Stay lit for 1 minute per button press */
#endif

#define NTP_MAX_RETRIES      3
#define CWA_MAX_RETRIES      3
#define BUTTON_POLL_MS       20
#define BUTTON_DEBOUNCE_TICKS 2   /* 2 * 20ms = 40ms debounce */
#define INDOOR_REFRESH_MS    2000

typedef enum {
    LCD_EVT_STATUS = 0,
    LCD_EVT_WEATHER
} lcd_evt_type_t;

typedef struct {
    lcd_evt_type_t type;
    char line0[GROVE_LCD_COLS + 1];
    char line1[GROVE_LCD_COLS + 1];
    uint8_t r;
    uint8_t g;
    uint8_t b;
    cwa_weather_report_t weather;
} lcd_evt_t;

static QueueHandle_t s_lcd_queue = NULL;
static SemaphoreHandle_t s_log_mutex = NULL;
static SemaphoreHandle_t s_trigger_sem = NULL;

static volatile bool s_session_active = false;
static volatile bool s_net_busy = false;

static void safe_log(const char *fmt, ...) {
    if (s_log_mutex) {
        xSemaphoreTake(s_log_mutex, portMAX_DELAY);
    }
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    if (s_log_mutex) {
        xSemaphoreGive(s_log_mutex);
    }
}

void vApplicationAssert(const char *pcFileName, uint32_t ulLine) {
    printf("ASSERT Failed at %s:%lu\n", pcFileName, (unsigned long)ulLine);
    while (1) {
        __breakpoint();
    }
}

static void lcd_post_status(const char *l0, const char *l1, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_lcd_queue || !s_session_active) {
        return;
    }
    lcd_evt_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = LCD_EVT_STATUS;
    if (l0) {
        snprintf(evt.line0, sizeof(evt.line0), "%s", l0);
    }
    if (l1) {
        snprintf(evt.line1, sizeof(evt.line1), "%s", l1);
    }
    evt.r = r;
    evt.g = g;
    evt.b = b;
    xQueueOverwrite(s_lcd_queue, &evt);
}

static void lcd_post_weather(const cwa_weather_report_t *rep) {
    if (!s_lcd_queue || !rep || !s_session_active) {
        return;
    }
    lcd_evt_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = LCD_EVT_WEATHER;
    evt.weather = *rep;
    xQueueOverwrite(s_lcd_queue, &evt);
}

/* Interruptible delay that exits early if the 60s awake window ends */
static void session_delay_ms(uint32_t ms) {
    uint32_t elapsed = 0;
    while (s_session_active && elapsed < ms) {
        uint32_t step = (ms - elapsed > 100) ? 100 : (ms - elapsed);
        vTaskDelay(pdMS_TO_TICKS(step));
        elapsed += step;
    }
}

/*
 * Format Layout 2 (16x2):
 *   Line 0: "09-19 DRY   20%" (or "12/27 RAIN  80%" for tomorrow)
 *   Line 1: "O:21C 78% I:24.8" (Outdoor avg temp & RH + live Indoor temp)
 */
static void format_weather_screen(const cwa_weather_report_t *rep,
                                  bool has_indoor, float indoor_c,
                                  char out_l0[17], char out_l1[17],
                                  uint8_t *out_r, uint8_t *out_g, uint8_t *out_b) {
    uint8_t r = 0, g = 180, b = 50;
    const char *rain_tag = "DRY  ";

    if (rep->has_pop) {
        if (rep->max_pop >= RAIN_HIGH_THRESHOLD) {
            rain_tag = "RAIN ";
            r = 255; g = 20; b = 20;      /* Red: likely to rain */
        } else if (rep->max_pop >= RAIN_WARN_THRESHOLD) {
            rain_tag = "MAYBE";
            r = 255; g = 130; b = 0;      /* Orange: possible rain */
        } else {
            rain_tag = "DRY  ";
            r = 0; g = 180; b = 50;       /* Green: unlikely to rain */
        }
    } else {
        rain_tag = "N/A  ";
        r = 120; g = 120; b = 200;
    }

    char prefix[8];
    if (rep->is_tomorrow) {
        snprintf(prefix, sizeof(prefix), "%02d/%02d", rep->target_month, rep->target_day);
    } else {
        snprintf(prefix, sizeof(prefix), "09-19");
    }

    if (rep->has_pop) {
        snprintf(out_l0, 17, "%s %s %3d%%", prefix, rain_tag, rep->max_pop);
    } else {
        snprintf(out_l0, 17, "%s %s ---", prefix, rain_tag);
    }

    char out_part[12];
    if (rep->has_temp && rep->has_rh) {
        int t_out = (int)(rep->avg_temp_c + (rep->avg_temp_c >= 0.0f ? 0.5f : -0.5f));
        int rh_out = (int)(rep->avg_rh_pct + 0.5f);
        if (rh_out >= 100) {
            snprintf(out_part, sizeof(out_part), "O:%2dC100%%", t_out);
        } else {
            snprintf(out_part, sizeof(out_part), "O:%2dC %2d%%", t_out, rh_out);
        }
    } else if (rep->has_temp) {
        int t_out = (int)(rep->avg_temp_c + (rep->avg_temp_c >= 0.0f ? 0.5f : -0.5f));
        snprintf(out_part, sizeof(out_part), "O:%2dC --%%", t_out);
    } else if (rep->has_rh) {
        int rh_out = (int)(rep->avg_rh_pct + 0.5f);
        if (rh_out >= 100) {
            snprintf(out_part, sizeof(out_part), "O:--C100%%");
        } else {
            snprintf(out_part, sizeof(out_part), "O:--C %2d%%", rh_out);
        }
    } else {
        snprintf(out_part, sizeof(out_part), "O:--C --%%");
    }

    char in_part[8];
    if (has_indoor) {
        snprintf(in_part, sizeof(in_part), "I:%4.1f", indoor_c);
    } else {
        snprintf(in_part, sizeof(in_part), "I:--.-");
    }

    snprintf(out_l1, 17, "%s %s", out_part, in_part);
    *out_r = r;
    *out_g = g;
    *out_b = b;
}

static void render_weather_now(const cwa_weather_report_t *rep,
                               char last_l0[17], char last_l1[17],
                               uint8_t *last_r, uint8_t *last_g, uint8_t *last_b,
                               bool force_redraw) {
    float indoor_c = 0.0f;
    bool has_indoor = grove_temp_read_c(GROVE_TEMP_DEFAULT_ADC_CH, &indoor_c);

    char l0[17], l1[17];
    uint8_t r = 0, g = 0, b = 0;
    format_weather_screen(rep, has_indoor, indoor_c, l0, l1, &r, &g, &b);

    if (force_redraw || r != *last_r || g != *last_g || b != *last_b) {
        grove_lcd_set_rgb(r, g, b);
        *last_r = r; *last_g = g; *last_b = b;
    }
    if (force_redraw || strcmp(l0, last_l0) != 0) {
        grove_lcd_print_line(0, l0);
        snprintf(last_l0, 17, "%s", l0);
    }
    if (force_redraw || strcmp(l1, last_l1) != 0) {
        grove_lcd_print_line(1, l1);
        snprintf(last_l1, 17, "%s", l1);
        safe_log("[Core 1] LCD -> \"%s\" | \"%s\" (RGB=%u,%u,%u)\n", l0, l1, r, g, b);
    }
}

/*
 * Core 1 task: exclusively owns:
 *   - I2C1 Grove RGB LCD V3.0 (GP6/GP7)
 *   - ADC0 Grove Temperature Sensor v1.2 (GP26)
 *   - Digital Grove Button v1.1 (D18 / GP18)
 */
static void vLcdButtonTask(void *pvParameters) {
    (void)pvParameters;

    bool ok = grove_lcd_init(GROVE_LCD_DEFAULT_I2C,
                             GROVE_LCD_DEFAULT_SDA_PIN,
                             GROVE_LCD_DEFAULT_SCL_PIN);
    /* Start with LCD completely dark until the button is pressed */
    grove_lcd_sleep();

    grove_temp_init(GROVE_TEMP_DEFAULT_GPIO);

    gpio_init(GROVE_BUTTON_GPIO);
    gpio_set_dir(GROVE_BUTTON_GPIO, GPIO_IN);
    gpio_pull_down(GROVE_BUTTON_GPIO);

    float init_temp = 0.0f;
    bool temp_ok = grove_temp_read_c(GROVE_TEMP_DEFAULT_ADC_CH, &init_temp);
    safe_log("[Core 1] Init done | LCD:%s | Temp(GP26):%s(%.1fC) | Button:GP%u (waiting press)\n",
             ok ? "OK" : "CHECK",
             temp_ok ? "OK" : "NONE",
             temp_ok ? init_temp : 0.0f,
             (unsigned)GROVE_BUTTON_GPIO);

    bool lcd_awake = false;
    bool showing_weather = false;
    bool wait_release = gpio_get(GROVE_BUTTON_GPIO);
    uint8_t high_streak = 0;

    uint64_t wake_deadline_us = 0;
    uint64_t next_temp_us = 0;

    cwa_weather_report_t current_weather;
    memset(&current_weather, 0, sizeof(current_weather));

    char last_l0[17] = {0};
    char last_l1[17] = {0};
    uint8_t last_r = 0, last_g = 0, last_b = 0;

    lcd_evt_t evt;
    while (true) {
        BaseType_t got_evt = xQueueReceive(s_lcd_queue, &evt, pdMS_TO_TICKS(BUTTON_POLL_MS));
        uint64_t now_us = time_us_64();

        if (!lcd_awake) {
            /* Discard any stale queue messages while sleeping */
            if (s_net_busy) {
                high_streak = 0;
                continue;
            }

            bool pressed = gpio_get(GROVE_BUTTON_GPIO);
            if (wait_release) {
                if (!pressed) {
                    wait_release = false;
                }
                high_streak = 0;
                continue;
            }

            if (pressed) {
                if (++high_streak >= BUTTON_DEBOUNCE_TICKS) {
                    /* Valid button press -> wake LCD and trigger Core 0 fetch */
                    high_streak = 0;
                    wait_release = true;
                    lcd_awake = true;
                    showing_weather = false;
                    s_session_active = true;
                    wake_deadline_us = now_us + ((uint64_t)LCD_AWAKE_SECONDS * 1000000ULL);

                    grove_lcd_wake();
                    grove_lcd_set_rgb(80, 60, 220);
                    grove_lcd_print_line(0, "Banqiao Weather");
                    grove_lcd_print_line(1, "Starting...");
                    snprintf(last_l0, sizeof(last_l0), "Banqiao Weather");
                    snprintf(last_l1, sizeof(last_l1), "Starting...");
                    last_r = 80; last_g = 60; last_b = 220;

                    safe_log("[Core 1] Button pressed! LCD awake for %ds.\n", LCD_AWAKE_SECONDS);
                    xSemaphoreGive(s_trigger_sem);
                }
            } else {
                high_streak = 0;
            }
            continue;
        }

        /* --- lcd_awake == true: button presses are completely ignored --- */

        if (now_us >= wake_deadline_us) {
            /* 1 minute elapsed -> turn LCD off and return to idle */
            lcd_awake = false;
            showing_weather = false;
            s_session_active = false;
            grove_lcd_sleep();
            last_l0[0] = '\0';
            last_l1[0] = '\0';
            last_r = 0; last_g = 0; last_b = 0;
            wait_release = gpio_get(GROVE_BUTTON_GPIO);
            high_streak = 0;
            safe_log("[Core 1] %ds elapsed -> LCD OFF, waiting for button press.\n",
                     LCD_AWAKE_SECONDS);
            continue;
        }

        if (got_evt == pdTRUE) {
            if (evt.type == LCD_EVT_STATUS) {
                showing_weather = false;
                grove_lcd_set_rgb(evt.r, evt.g, evt.b);
                grove_lcd_print_line(0, evt.line0);
                grove_lcd_print_line(1, evt.line1);
                snprintf(last_l0, sizeof(last_l0), "%s", evt.line0);
                snprintf(last_l1, sizeof(last_l1), "%s", evt.line1);
                last_r = evt.r; last_g = evt.g; last_b = evt.b;
                safe_log("[Core 1] LCD -> \"%s\" | \"%s\" (RGB=%u,%u,%u)\n",
                         evt.line0, evt.line1, evt.r, evt.g, evt.b);
            } else {
                current_weather = evt.weather;
                showing_weather = true;
                render_weather_now(&current_weather, last_l0, last_l1,
                                   &last_r, &last_g, &last_b, true);
                next_temp_us = now_us + ((uint64_t)INDOOR_REFRESH_MS * 1000ULL);
            }
        }

        /* Periodically refresh live indoor temperature while weather is displayed */
        if (showing_weather && now_us >= next_temp_us) {
            render_weather_now(&current_weather, last_l0, last_l1,
                               &last_r, &last_g, &last_b, false);
            next_temp_us = now_us + ((uint64_t)INDOOR_REFRESH_MS * 1000ULL);
        }
    }
}

static void wifi_disconnect_clean(void) {
    safe_log("[Core 0] Disconnecting Wi-Fi for idle standby...\n");
    cyw43_arch_lwip_begin();
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    cyw43_arch_lwip_end();
    vTaskDelay(pdMS_TO_TICKS(300));
}

static bool wifi_connect_fresh(int try_idx) {
    if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
        return false;
    }

    if (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP) {
        return true;
    }

    char l0[17];
    snprintf(l0, sizeof(l0), "WiFi Join %d/2", try_idx);
    lcd_post_status(l0, WIFI_SSID, 80, 60, 220);
    safe_log("[Core 0] Connecting to Wi-Fi SSID: %s (try %d/2)\n", WIFI_SSID, try_idx);

    int rc = cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASSWORD,
                                           CYW43_AUTH_WPA2_AES_PSK);
    if (rc != 0) {
        safe_log("[Core 0] wifi_connect_async error (rc=%d)\n", rc);
        lcd_post_status("WiFi Start Err", "Retrying...", 220, 40, 40);
        return false;
    }

    /* Non-blocking FreeRTOS poll so Core 0 never stalls inside SDK wait loops */
    uint64_t start_us = time_us_64();
    int last_sec = -1;
    while (s_session_active) {
        int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
        if (link == CYW43_LINK_UP) {
            /* Disable Wi-Fi power-save only AFTER link is established */
            cyw43_arch_lwip_begin();
            cyw43_wifi_pm(&cyw43_state, CYW43_NO_POWERSAVE_MODE);
            cyw43_arch_lwip_end();
            safe_log("[Core 0] Wi-Fi connected (power-save disabled)!\n");
            session_delay_ms(400);
            return s_session_active;
        }
        if (link < 0) {
            safe_log("[Core 0] Wi-Fi link failed (status=%d)\n", link);
            lcd_post_status("WiFi Failed!", "Retrying...", 220, 40, 40);
            return false;
        }

        uint32_t elapsed_ms = (uint32_t)((time_us_64() - start_us) / 1000ULL);
        if (elapsed_ms >= 15000) {
            safe_log("[Core 0] Wi-Fi connect timed out (status=%d)\n", link);
            lcd_post_status("WiFi Timeout!", "Retrying...", 220, 40, 40);
            return false;
        }

        int sec = (int)(elapsed_ms / 1000U);
        if (sec != last_sec) {
            last_sec = sec;
            char l1[17];
            snprintf(l1, sizeof(l1), "%.10s %2ds", WIFI_SSID, sec);
            lcd_post_status(l0, l1, 80, 60, 220);
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }

    return false;
}

/* Demo loop when secrets.h / CWA_API_KEY is not configured yet */
static void run_demo_while_awake(const char *hint_line0, const char *hint_line1) {
    cwa_weather_report_t demo = {0};
    demo.has_pop = true;
    demo.has_temp = true;
    demo.has_rh = true;

    while (s_session_active) {
        lcd_post_status(hint_line0, hint_line1, 160, 100, 255);
        session_delay_ms(3500);
        if (!s_session_active) break;

        demo.max_pop = 10; demo.avg_temp_c = 25.4f; demo.avg_rh_pct = 62.0f;
        lcd_post_weather(&demo);
        session_delay_ms(4000);
        if (!s_session_active) break;

        demo.max_pop = 40; demo.avg_temp_c = 22.8f; demo.avg_rh_pct = 76.0f;
        lcd_post_weather(&demo);
        session_delay_ms(4000);
        if (!s_session_active) break;

        demo.max_pop = 80; demo.avg_temp_c = 19.6f; demo.avg_rh_pct = 89.0f;
        lcd_post_weather(&demo);
        session_delay_ms(4000);
    }
}

static void run_single_weather_session(void) {
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);

    if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
        safe_log("[Core 0] secrets.h not configured -> demo mode for this awake window.\n");
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
        run_demo_while_awake("Demo: Set WiFi", "in secrets.h");
        return;
    }

    /* 1. Connect Wi-Fi (up to 2 tries within the 60s window) */
    bool wifi_ok = false;
    for (int try_i = 1; try_i <= 2 && s_session_active; try_i++) {
        if (wifi_connect_fresh(try_i)) {
            wifi_ok = true;
            break;
        }
        if (try_i < 2 && s_session_active) {
            wifi_disconnect_clean();
            session_delay_ms(2000);
        }
    }
    if (!wifi_ok || !s_session_active) {
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
        return;
    }

    /* 2. Sync time via NTP (up to 3 retries) */
    time_t utc_now = 0;
    bool ntp_ok = false;
    for (int attempt = 1; attempt <= NTP_MAX_RETRIES && s_session_active; attempt++) {
        char step_line[17];
        snprintf(step_line, sizeof(step_line), "Syncing NTP %d/%d", attempt, NTP_MAX_RETRIES);
        lcd_post_status(step_line, "Taiwan (UTC+8)", 0, 140, 220);
        safe_log("[Core 0] %s...\n", step_line);

        if (ntp_sync_time(&utc_now, 10000)) {
            ntp_ok = true;
            break;
        }
        safe_log("[Core 0] NTP attempt %d/%d failed.\n", attempt, NTP_MAX_RETRIES);
        if (attempt < NTP_MAX_RETRIES) {
            session_delay_ms(1500);
        }
    }

    if (!ntp_ok || !s_session_active) {
        if (s_session_active) {
            lcd_post_status("NTP Sync Failed", "Press Again", 220, 120, 0);
        }
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
        return;
    }

    time_t tw_now = utc_now + 8 * 3600;
    struct tm tw_tm = {0};
    struct tm *tmp_tm = gmtime(&tw_now);
    if (tmp_tm) {
        tw_tm = *tmp_tm;
    }
    safe_log("[Core 0] Taiwan Time: %04d-%02d-%02d %02d:%02d:%02d\n",
             tw_tm.tm_year + 1900, tw_tm.tm_mon + 1, tw_tm.tm_mday,
             tw_tm.tm_hour, tw_tm.tm_min, tw_tm.tm_sec);

    if (strcmp(CWA_API_KEY, "YOUR_CWA_API_KEY") == 0) {
        char time_line[17];
        snprintf(time_line, sizeof(time_line), "%02d/%02d %02d:%02d OK",
                 tw_tm.tm_mon + 1, tw_tm.tm_mday, tw_tm.tm_hour, tw_tm.tm_min);
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
        run_demo_while_awake("Set CWA_API_KEY", time_line);
        return;
    }

    /* 3. Fetch CWA Banqiao weather (up to 3 retries) */
    cwa_weather_report_t report;
    cwa_status_t st = CWA_ERR_TIMEOUT;
    for (int attempt = 1; attempt <= CWA_MAX_RETRIES && s_session_active; attempt++) {
        char step_line[17];
        snprintf(step_line, sizeof(step_line), "Fetch CWA %d/%d", attempt, CWA_MAX_RETRIES);
        lcd_post_status(step_line, "Banqiao 09-19", 180, 180, 220);
        safe_log("[Core 0] %s...\n", step_line);

        st = cwa_fetch_daytime_weather(CWA_API_KEY,
                                       CWA_DATASET_ID,
                                       CWA_LOCATION_ENCODED,
                                       utc_now,
                                       &report);
        if (st == CWA_OK || st == CWA_ERR_HTTP_UNAUTHORIZED || st == CWA_ERR_NO_KEY) {
            break;
        }
        safe_log("[Core 0] CWA attempt %d/%d failed: %s (http=%d)\n",
                 attempt, CWA_MAX_RETRIES, cwa_status_str(st), report.http_status);
        if (attempt < CWA_MAX_RETRIES) {
            session_delay_ms(2000);
        }
    }

    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);

    if (!s_session_active) {
        return;
    }

    if (st == CWA_OK) {
        safe_log("[Core 0] Banqiao (%02d/%02d 09-19): MaxPoP=%d%%, AvgT=%.1fC, AvgRH=%.0f%%\n",
                 report.target_month, report.target_day,
                 report.max_pop, report.avg_temp_c, report.avg_rh_pct);
        lcd_post_weather(&report);
    } else {
        char err_line[17];
        snprintf(err_line, sizeof(err_line), "%s (%d)", cwa_status_str(st), report.http_status);
        safe_log("[Core 0] CWA fetch error: %s (http=%d)\n",
                 cwa_status_str(st), report.http_status);
        lcd_post_status("CWA Fetch Error", err_line, 255, 60, 0);
    }
}

/* Core 0 task: waits for button trigger, fetches weather, disconnects when LCD sleeps */
static void vWeatherNetTask(void *pvParameters) {
    (void)pvParameters;

    /* Give Core 1 a brief moment to initialize LCD and put it to sleep first */
    vTaskDelay(pdMS_TO_TICKS(300));

    if (cyw43_arch_init_with_country(CYW43_COUNTRY_TAIWAN) != 0) {
        safe_log("[Core 0] cyw43_arch_init failed!\n");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }

    cyw43_arch_enable_sta_mode();
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
    safe_log("[Core 0] CYW43 ready. Standby until button press on GP%u.\n",
             (unsigned)GROVE_BUTTON_GPIO);

    while (true) {
        /* Block with zero Wi-Fi activity until Core 1 signals a button press */
        if (xSemaphoreTake(s_trigger_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        s_net_busy = true;

        run_single_weather_session();

        /* Wait until Core 1 turns the LCD off after LCD_AWAKE_SECONDS */
        while (s_session_active) {
            vTaskDelay(pdMS_TO_TICKS(200));
        }

        /* Cleanly disconnect Wi-Fi so the next button press starts a fresh connection */
        wifi_disconnect_clean();
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);

        /* Drain any stale token before re-arming button detection */
        (void)xSemaphoreTake(s_trigger_sem, 0);
        s_net_busy = false;
        safe_log("[Core 0] Standby ready for next button press.\n");
    }
}

int main(void) {
    stdio_init_all();

    /* Brief delay so USB serial monitor can attach if connected */
    for (int i = 0; i < 2; i++) {
        sleep_ms(1000);
    }

    s_log_mutex = xSemaphoreCreateMutex();
    s_trigger_sem = xSemaphoreCreateBinary();
    s_lcd_queue = xQueueCreate(1, sizeof(lcd_evt_t));

    TaskHandle_t xCore0TaskHandle = NULL;
    TaskHandle_t xCore1TaskHandle = NULL;

    /* Core 0: Wi-Fi + NTP + CWA HTTPS client (on-demand per button press) */
    xTaskCreate(vWeatherNetTask, "Weather_Net", 4096, NULL, 2, &xCore0TaskHandle);
    vTaskCoreAffinitySet(xCore0TaskHandle, (1 << 0));

    /* Core 1: Grove Button v1.1 + Grove RGB LCD V3.0 + Grove Temperature Sensor v1.2 */
    xTaskCreate(vLcdButtonTask, "LCD_Btn_Temp", 1024, NULL, 1, &xCore1TaskHandle);
    vTaskCoreAffinitySet(xCore1TaskHandle, (1 << 1));

    vTaskStartScheduler();

    while (true) {
        tight_loop_contents();
    }
    return 0;
}
