#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "cwa_weather.h"
#include "grove_rgb_lcd.h"
#include "ntp_client.h"

#ifdef HAS_USER_SECRETS
#include "secrets.h"
#else
#include "secrets.h.example"
#endif

typedef struct {
    char line0[GROVE_LCD_COLS + 1];
    char line1[GROVE_LCD_COLS + 1];
    uint8_t r;
    uint8_t g;
    uint8_t b;
} lcd_msg_t;

static QueueHandle_t s_lcd_queue = NULL;
static SemaphoreHandle_t s_log_mutex = NULL;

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

static void lcd_post(const char *l0, const char *l1, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_lcd_queue) {
        return;
    }
    lcd_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    if (l0) {
        snprintf(msg.line0, sizeof(msg.line0), "%s", l0);
    }
    if (l1) {
        snprintf(msg.line1, sizeof(msg.line1), "%s", l1);
    }
    msg.r = r;
    msg.g = g;
    msg.b = b;
    xQueueOverwrite(s_lcd_queue, &msg);
}

static void lcd_show_weather(const cwa_weather_report_t *rep) {
    char l0[17];
    char l1[17];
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
        snprintf(l0, sizeof(l0), "%s %s %3d%%", prefix, rain_tag, rep->max_pop);
    } else {
        snprintf(l0, sizeof(l0), "%s %s ---", prefix, rain_tag);
    }

    if (rep->has_temp && rep->has_rh) {
        snprintf(l1, sizeof(l1), "T:%4.1fC RH:%3.0f%%", rep->avg_temp_c, rep->avg_rh_pct);
    } else if (rep->has_temp) {
        snprintf(l1, sizeof(l1), "T:%4.1fC RH: --%%", rep->avg_temp_c);
    } else if (rep->has_rh) {
        snprintf(l1, sizeof(l1), "T:--.-C RH:%3.0f%%", rep->avg_rh_pct);
    } else {
        snprintf(l1, sizeof(l1), "No T/RH Data");
    }

    lcd_post(l0, l1, r, g, b);
}

/* Core 1 task: exclusively owns I2C1 and Grove RGB LCD V3.0 */
static void vLcdDisplayTask(void *pvParameters) {
    (void)pvParameters;

    bool ok = grove_lcd_init(GROVE_LCD_DEFAULT_I2C,
                             GROVE_LCD_DEFAULT_SDA_PIN,
                             GROVE_LCD_DEFAULT_SCL_PIN);
    safe_log("[Core 1] Grove RGB LCD init (I2C1 GP6/GP7): %s\n", ok ? "OK" : "CHECK WIRING");

    grove_lcd_set_rgb(100, 100, 220);
    grove_lcd_print_line(0, "Banqiao Weather");
    grove_lcd_print_line(1, "Booting...");

    lcd_msg_t msg;
    while (true) {
        if (xQueueReceive(s_lcd_queue, &msg, portMAX_DELAY) == pdTRUE) {
            grove_lcd_set_rgb(msg.r, msg.g, msg.b);
            grove_lcd_print_line(0, msg.line0);
            grove_lcd_print_line(1, msg.line1);
            safe_log("[Core 1] LCD -> \"%s\" | \"%s\" (RGB=%u,%u,%u)\n",
                     msg.line0, msg.line1, msg.r, msg.g, msg.b);
        }
    }
}

#define NTP_MAX_RETRIES 3
#define CWA_MAX_RETRIES 3

static void wifi_force_disconnect(void) {
    safe_log("[Core 0] Resetting Wi-Fi link...\n");
    cyw43_arch_lwip_begin();
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    cyw43_arch_lwip_end();
    vTaskDelay(pdMS_TO_TICKS(1000));
}

static bool wifi_ensure_connected(void) {
    if (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP) {
        return true;
    }

    if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
        return false;
    }

    lcd_post("Connecting WiFi", WIFI_SSID, 80, 60, 220);
    safe_log("[Core 0] Connecting to Wi-Fi SSID: %s\n", WIFI_SSID);

    int rc = cyw43_arch_wifi_connect_timeout_ms(WIFI_SSID, WIFI_PASSWORD,
                                                CYW43_AUTH_WPA2_AES_PSK, 20000);
    if (rc != 0) {
        safe_log("[Core 0] Wi-Fi connect failed (rc=%d)\n", rc);
        lcd_post("WiFi Failed!", "Retrying...", 220, 40, 40);
        return false;
    }

    /* Disable Wi-Fi power-save sleep to prevent UDP (NTP) drops and TLS stalls */
    cyw43_arch_lwip_begin();
    cyw43_wifi_pm(&cyw43_state, CYW43_NO_POWERSAVE_MODE);
    cyw43_arch_lwip_end();
    safe_log("[Core 0] Wi-Fi connected (power-save disabled)!\n");
    /* Brief settle delay for router ARP/DHCP before first UDP/DNS packet */
    vTaskDelay(pdMS_TO_TICKS(500));
    return true;
}

/* Demo loop when secrets.h / CWA_API_KEY is not configured yet */
static void run_demo_cycle(const char *hint_line0, const char *hint_line1) {
    lcd_post(hint_line0, hint_line1, 160, 100, 255);
    vTaskDelay(pdMS_TO_TICKS(4000));

    cwa_weather_report_t demo = {0};
    demo.has_pop = true;
    demo.has_temp = true;
    demo.has_rh = true;

    demo.max_pop = 10; demo.avg_temp_c = 25.4f; demo.avg_rh_pct = 62.0f;
    lcd_show_weather(&demo);
    vTaskDelay(pdMS_TO_TICKS(3000));

    demo.max_pop = 40; demo.avg_temp_c = 22.8f; demo.avg_rh_pct = 76.0f;
    lcd_show_weather(&demo);
    vTaskDelay(pdMS_TO_TICKS(3000));

    demo.max_pop = 80; demo.avg_temp_c = 19.6f; demo.avg_rh_pct = 89.0f;
    lcd_show_weather(&demo);
    vTaskDelay(pdMS_TO_TICKS(3000));
}

/* Core 0 task: Wi-Fi, NTP sync, and CWA Banqiao HTTPS weather fetch */
static void vWeatherNetTask(void *pvParameters) {
    (void)pvParameters;

    /* Give Core 1 a moment to initialize LCD first */
    vTaskDelay(pdMS_TO_TICKS(500));

    if (cyw43_arch_init_with_country(CYW43_COUNTRY_TAIWAN) != 0) {
        safe_log("[Core 0] cyw43_arch_init failed!\n");
        lcd_post("CYW43 Init Fail", "Check Board", 255, 0, 0);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }

    cyw43_arch_enable_sta_mode();
    cyw43_arch_lwip_begin();
    cyw43_wifi_pm(&cyw43_state, CYW43_NO_POWERSAVE_MODE);
    cyw43_arch_lwip_end();
    safe_log("[Core 0] CYW43 STA mode enabled.\n");

    if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
        safe_log("[Core 0] secrets.h not configured yet -> running LCD demo cycle.\n");
        while (true) {
            run_demo_cycle("Demo: Set WiFi", "in secrets.h");
        }
    }

    while (true) {
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);

        if (!wifi_ensure_connected()) {
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        /* 1. Sync time via NTP with multi-attempt retry */
        time_t utc_now = 0;
        bool ntp_ok = false;
        for (int attempt = 1; attempt <= NTP_MAX_RETRIES; attempt++) {
            char step_line[17];
            snprintf(step_line, sizeof(step_line), "Syncing NTP %d/%d", attempt, NTP_MAX_RETRIES);
            lcd_post(step_line, "Taiwan (UTC+8)", 0, 140, 220);
            safe_log("[Core 0] %s...\n", step_line);

            if (ntp_sync_time(&utc_now, 14000)) {
                ntp_ok = true;
                break;
            }
            safe_log("[Core 0] NTP attempt %d/%d failed.\n", attempt, NTP_MAX_RETRIES);
            if (attempt < NTP_MAX_RETRIES) {
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
        }

        if (!ntp_ok) {
            safe_log("[Core 0] NTP failed after %d retries -> reconnecting Wi-Fi...\n",
                     NTP_MAX_RETRIES);
            lcd_post("NTP Sync Failed", "Reconnect WiFi", 220, 120, 0);
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
            wifi_force_disconnect();
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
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
            safe_log("[Core 0] Wi-Fi + NTP OK, waiting for CWA_API_KEY in secrets.h\n");
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
            run_demo_cycle("Set CWA_API_KEY", time_line);
            continue;
        }

        /* 2. Fetch CWA Banqiao weather with multi-attempt retry */
        cwa_weather_report_t report;
        cwa_status_t st = CWA_ERR_TIMEOUT;
        for (int attempt = 1; attempt <= CWA_MAX_RETRIES; attempt++) {
            char step_line[17];
            snprintf(step_line, sizeof(step_line), "Fetch CWA %d/%d", attempt, CWA_MAX_RETRIES);
            lcd_post(step_line, "Banqiao 09-19", 180, 180, 220);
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
                vTaskDelay(pdMS_TO_TICKS(3000));
            }
        }
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);

        if (st == CWA_OK) {
            safe_log("[Core 0] Banqiao (%02d/%02d 09-19): MaxPoP=%d%%, AvgT=%.1fC, AvgRH=%.0f%%\n",
                     report.target_month, report.target_day,
                     report.max_pop, report.avg_temp_c, report.avg_rh_pct);
            lcd_show_weather(&report);

            /* Sleep until next scheduled refresh */
            uint32_t wait_ms = (uint32_t)WEATHER_REFRESH_MINUTES * 60UL * 1000UL;
            vTaskDelay(pdMS_TO_TICKS(wait_ms));
        } else {
            char err_line[17];
            snprintf(err_line, sizeof(err_line), "%s (%d)", cwa_status_str(st), report.http_status);
            safe_log("[Core 0] CWA fetch error after retries: %s (http=%d)\n",
                     cwa_status_str(st), report.http_status);
            lcd_post("CWA Fetch Error", err_line, 255, 60, 0);
            if (st != CWA_ERR_HTTP_UNAUTHORIZED && st != CWA_ERR_NO_KEY) {
                wifi_force_disconnect();
            }
            vTaskDelay(pdMS_TO_TICKS(15000));
        }
    }
}

int main(void) {
    stdio_init_all();

    /* Brief delay so USB serial monitor can attach if connected */
    for (int i = 0; i < 3; i++) {
        sleep_ms(1000);
    }

    s_log_mutex = xSemaphoreCreateMutex();
    s_lcd_queue = xQueueCreate(1, sizeof(lcd_msg_t));

    TaskHandle_t xCore0TaskHandle = NULL;
    TaskHandle_t xCore1TaskHandle = NULL;

    /* Core 0: Wi-Fi + NTP + CWA HTTPS client */
    xTaskCreate(vWeatherNetTask, "Weather_Net", 4096, NULL, 2, &xCore0TaskHandle);
    vTaskCoreAffinitySet(xCore0TaskHandle, (1 << 0));

    /* Core 1: Grove RGB LCD V3.0 display controller */
    xTaskCreate(vLcdDisplayTask, "LCD_Display", 1024, NULL, 1, &xCore1TaskHandle);
    vTaskCoreAffinitySet(xCore1TaskHandle, (1 << 1));

    vTaskStartScheduler();

    while (true) {
        tight_loop_contents();
    }
    return 0;
}
