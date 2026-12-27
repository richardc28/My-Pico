#include "cwa_weather.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include "lwip/altcp_tcp.h"
#include "lwip/altcp_tls.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "mbedtls/ssl.h"

#define CWA_HOST             "opendata.cwa.gov.tw"
#define CWA_PORT             443
#define CWA_HTTP_BUF_SIZE    (32 * 1024)
#define CWA_REQ_BUF_SIZE     1024
#define CWA_TIMEOUT_MS       15000
#define TAIWAN_UTC_OFFSET_S  (8 * 3600)

/*
 * URL-encoded ElementName for F-D0047-069:
 * 溫度,相對濕度,3小時降雨機率
 */
#define CWA_ELEMENTS_ENCODED \
    "%E6%BA%AB%E5%BA%A6,%E7%9B%B8%E5%B0%8D%E6%BF%95%E5%BA%A6,3%E5%B0%8F%E6%99%82%E9%99%8D%E9%9B%A8%E6%A9%9F%E7%8E%87"

/* Static buffers and state in BSS to avoid FreeRTOS task stack overflow & dangling callbacks */
static char s_http_buf[CWA_HTTP_BUF_SIZE];
static char s_req_buf[CWA_REQ_BUF_SIZE];
static struct altcp_tls_config *s_tls_cfg = NULL;

typedef struct {
    struct altcp_pcb *pcb;
    const char *request;
    uint32_t active_gen;
    size_t rx_len;
    bool truncated;
    volatile bool in_flight;
    volatile bool complete;
    volatile int error;
} https_state_t;

static https_state_t s_https;

static err_t https_close_locked(bool force_abort) {
    err_t err = ERR_OK;
    s_https.complete = true;
    s_https.in_flight = false;
    if (s_https.pcb != NULL) {
        struct altcp_pcb *pcb = s_https.pcb;
        s_https.pcb = NULL;
        altcp_arg(pcb, NULL);
        altcp_poll(pcb, NULL, 0);
        altcp_recv(pcb, NULL);
        altcp_err(pcb, NULL);
        if (force_abort) {
            altcp_abort(pcb);
            err = ERR_ABRT;
        } else {
            err = altcp_close(pcb);
            if (err != ERR_OK) {
                altcp_abort(pcb);
                err = ERR_ABRT;
            }
        }
    }
    return err;
}

static err_t https_connected_cb(void *arg, struct altcp_pcb *pcb, err_t err) {
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    if (!s_https.in_flight || gen != s_https.active_gen) {
        return ERR_OK;
    }
    if (err != ERR_OK) {
        s_https.error = -1;
        return https_close_locked(true);
    }

    err = altcp_write(pcb, s_https.request, (u16_t)strlen(s_https.request), TCP_WRITE_FLAG_COPY);
    if (err != ERR_OK) {
        s_https.error = -2;
        return https_close_locked(true);
    }
    altcp_output(pcb);
    return ERR_OK;
}

static err_t https_recv_cb(void *arg, struct altcp_pcb *pcb, struct pbuf *p, err_t err) {
    (void)err;
    uint32_t gen = (uint32_t)(uintptr_t)arg;

    if (!s_https.in_flight || gen != s_https.active_gen) {
        if (p) {
            pbuf_free(p);
        }
        return ERR_OK;
    }

    if (!p) {
        /* Clean EOF from server */
        return https_close_locked(false);
    }

    if (p->tot_len > 0) {
        size_t avail = (CWA_HTTP_BUF_SIZE - 1) - s_https.rx_len;
        size_t to_copy = (p->tot_len <= avail) ? p->tot_len : avail;
        if (to_copy > 0) {
            pbuf_copy_partial(p, s_http_buf + s_https.rx_len, (u16_t)to_copy, 0);
            s_https.rx_len += to_copy;
            s_http_buf[s_https.rx_len] = '\0';
        }
        if (p->tot_len > avail) {
            s_https.truncated = true;
        }
        altcp_recved(pcb, p->tot_len);
    }

    pbuf_free(p);
    return ERR_OK;
}

static err_t https_poll_cb(void *arg, struct altcp_pcb *pcb) {
    (void)pcb;
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    if (!s_https.in_flight || gen != s_https.active_gen) {
        return ERR_OK;
    }
    s_https.error = -3;
    return https_close_locked(true);
}

static void https_err_cb(void *arg, err_t err) {
    (void)err;
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    if (!s_https.in_flight || gen != s_https.active_gen) {
        return;
    }
    /* Note: lwIP already freed pcb before invoking err callback */
    s_https.pcb = NULL;
    s_https.error = -4;
    s_https.in_flight = false;
    s_https.complete = true;
}

static void https_connect_ip_locked(const ip_addr_t *ipaddr) {
    if (!s_https.in_flight || !s_https.pcb) {
        return;
    }
    err_t err = altcp_connect(s_https.pcb, ipaddr, CWA_PORT, https_connected_cb);
    if (err != ERR_OK) {
        s_https.error = -5;
        https_close_locked(true);
    }
}

static void https_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
    (void)name;
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    if (!s_https.in_flight || gen != s_https.active_gen) {
        return;
    }
    if (ipaddr) {
        https_connect_ip_locked(ipaddr);
    } else {
        s_https.error = -6;
        https_close_locked(true);
    }
}

static cwa_status_t https_get_cwa(const char *path, int *out_http_status, const char **out_body) {
    snprintf(s_req_buf, sizeof(s_req_buf),
             "GET %s HTTP/1.0\r\n"
             "Host: %s\r\n"
             "User-Agent: Pico2W-Weather/1.0\r\n"
             "Accept: application/json\r\n"
             "Accept-Encoding: identity\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, CWA_HOST);

    s_http_buf[0] = '\0';

    if (!s_tls_cfg) {
        s_tls_cfg = altcp_tls_create_config_client(NULL, 0);
        if (!s_tls_cfg) {
            return CWA_ERR_TLS_INIT;
        }
    }

    cyw43_arch_lwip_begin();
    s_https.active_gen++;
    uint32_t my_gen = s_https.active_gen;
    s_https.request = s_req_buf;
    s_https.rx_len = 0;
    s_https.truncated = false;
    s_https.error = 0;
    s_https.complete = false;
    s_https.in_flight = true;

    s_https.pcb = altcp_tls_new(s_tls_cfg, IPADDR_TYPE_ANY);
    if (!s_https.pcb) {
        s_https.in_flight = false;
        cyw43_arch_lwip_end();
        return CWA_ERR_TLS_INIT;
    }

    altcp_arg(s_https.pcb, (void *)(uintptr_t)my_gen);
    altcp_poll(s_https.pcb, https_poll_cb, 28); /* ~14s lwIP poll timeout */
    altcp_recv(s_https.pcb, https_recv_cb);
    altcp_err(s_https.pcb, https_err_cb);

    /* SNI is required by opendata.cwa.gov.tw */
    mbedtls_ssl_set_hostname((mbedtls_ssl_context *)altcp_tls_context(s_https.pcb), CWA_HOST);

    ip_addr_t server_ip;
    err_t err = dns_gethostbyname(CWA_HOST, &server_ip, https_dns_cb, (void *)(uintptr_t)my_gen);
    if (err == ERR_OK) {
        https_connect_ip_locked(&server_ip);
    } else if (err != ERR_INPROGRESS) {
        s_https.error = -7;
        https_close_locked(true);
    }
    cyw43_arch_lwip_end();

    uint32_t elapsed = 0;
    while (!s_https.complete && elapsed < CWA_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(50));
        elapsed += 50;
    }

    if (!s_https.complete) {
        cyw43_arch_lwip_begin();
        https_close_locked(true);
        cyw43_arch_lwip_end();
        return CWA_ERR_TIMEOUT;
    }

    if (s_https.error != 0 && s_https.rx_len == 0) {
        return CWA_ERR_CONNECT;
    }

    /* Parse HTTP status line: "HTTP/1.x 200 OK" */
    int http_code = 0;
    if (strncmp(s_http_buf, "HTTP/", 5) == 0) {
        const char *sp = strchr(s_http_buf, ' ');
        if (sp) {
            http_code = atoi(sp + 1);
        }
    }
    if (out_http_status) {
        *out_http_status = http_code;
    }

    if (http_code == 401 || http_code == 403) {
        return CWA_ERR_HTTP_UNAUTHORIZED;
    }
    if (http_code != 200) {
        return CWA_ERR_HTTP_STATUS;
    }

    const char *body = strstr(s_http_buf, "\r\n\r\n");
    if (!body) {
        return CWA_ERR_PARSE;
    }
    body += 4;
    if (out_body) {
        *out_body = body;
    }
    return CWA_OK;
}

/* Find a JSON object key ("Key" followed by optional whitespace and ':') in [start, end) */
static const char *find_json_key(const char *start, const char *end, const char *key_quoted) {
    size_t klen = strlen(key_quoted);
    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, key_quoted);
        if (!hit || hit >= end) {
            return NULL;
        }
        const char *q = hit + klen;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) {
            q++;
        }
        if (q < end && *q == ':') {
            return hit;
        }
        p = hit + klen;
    }
    return NULL;
}

/* Extract the JSON string value for a given key inside [start, end) */
static const char *find_json_str_value(const char *start, const char *end,
                                       const char *key_quoted,
                                       char *out_buf, size_t out_size) {
    const char *p = find_json_key(start, end, key_quoted);
    if (!p || p >= end) {
        return NULL;
    }
    p += strlen(key_quoted);
    while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')) {
        p++;
    }
    if (p >= end || *p != '"') {
        return NULL;
    }
    p++; /* skip opening quote */

    size_t i = 0;
    while (p < end && *p != '"') {
        if (*p == '\\' && (p + 1) < end) {
            p++;
        }
        if (i + 1 < out_size) {
            out_buf[i++] = *p;
        }
        p++;
    }
    out_buf[i] = '\0';
    return (p < end) ? (p + 1) : end;
}

/* Parse "YYYY-MM-DDTHH:MM" into date string and minute-of-day */
static bool parse_iso_timestamp(const char *ts, char out_date[11], int *out_minutes) {
    if (!ts || strlen(ts) < 16) {
        return false;
    }
    if (ts[4] != '-' || ts[7] != '-' || (ts[10] != 'T' && ts[10] != ' ') || ts[13] != ':') {
        return false;
    }
    memcpy(out_date, ts, 10);
    out_date[10] = '\0';
    int hour = (ts[11] - '0') * 10 + (ts[12] - '0');
    int min  = (ts[14] - '0') * 10 + (ts[15] - '0');
    if (hour < 0 || hour > 23 || min < 0 || min > 59) {
        return false;
    }
    *out_minutes = hour * 60 + min;
    return true;
}

/* Compare YYYY-MM-DD strings and return -1, 0, +1 */
static int cmp_date_str(const char *a, const char *b) {
    int r = strncmp(a, b, 10);
    return (r < 0) ? -1 : (r > 0 ? 1 : 0);
}

static bool extract_number_in_slice(const char *slice_start, const char *slice_end,
                                    const char *primary_key, float *out_val) {
    char val_str[32];
    const char *found = find_json_str_value(slice_start, slice_end, primary_key,
                                            val_str, sizeof(val_str));
    if (!found) {
        /* Fallback for legacy CWA schema ("value": "...") */
        found = find_json_str_value(slice_start, slice_end, "\"value\"",
                                    val_str, sizeof(val_str));
    }
    if (!found || val_str[0] == '\0') {
        return false;
    }
    char *endptr = NULL;
    float v = strtof(val_str, &endptr);
    if (endptr == val_str) {
        return false;
    }
    *out_val = v;
    return true;
}

static void parse_point_element(const char *sec_start, const char *sec_end,
                                const char *target_date,
                                const char *value_key,
                                float *out_sum, int *out_count) {
    const char *cursor = sec_start;
    while (cursor < sec_end) {
        const char *dt_pos = find_json_key(cursor, sec_end, "\"DataTime\"");
        const char *key_used = "\"DataTime\"";
        if (!dt_pos) {
            dt_pos = find_json_key(cursor, sec_end, "\"dataTime\"");
            key_used = "\"dataTime\"";
        }
        if (!dt_pos) {
            break;
        }

        char ts_str[32];
        const char *after_dt = find_json_str_value(dt_pos, sec_end, key_used,
                                                   ts_str, sizeof(ts_str));
        if (!after_dt) {
            cursor = dt_pos + strlen(key_used);
            continue;
        }

        /* Limit value lookup to this single Time entry (up to next DataTime) */
        const char *next_dt = find_json_key(after_dt, sec_end, "\"DataTime\"");
        if (!next_dt) {
            next_dt = find_json_key(after_dt, sec_end, "\"dataTime\"");
        }
        const char *entry_end = next_dt ? next_dt : sec_end;

        char d_str[11];
        int mins = 0;
        if (parse_iso_timestamp(ts_str, d_str, &mins)) {
            /* Include points inside [09:00, 19:00] on target_date */
            if (cmp_date_str(d_str, target_date) == 0 && mins >= (9 * 60) && mins <= (19 * 60)) {
                float val = 0.0f;
                if (extract_number_in_slice(after_dt, entry_end, value_key, &val)) {
                    *out_sum += val;
                    (*out_count)++;
                }
            }
        }

        cursor = entry_end;
    }
}

static void parse_pop_element(const char *sec_start, const char *sec_end,
                              const char *target_date,
                              int *out_max_pop, bool *out_has_pop) {
    const char *cursor = sec_start;
    while (cursor < sec_end) {
        const char *st_pos = find_json_key(cursor, sec_end, "\"StartTime\"");
        const char *key_used = "\"StartTime\"";
        if (!st_pos) {
            st_pos = find_json_key(cursor, sec_end, "\"startTime\"");
            key_used = "\"startTime\"";
        }
        if (!st_pos) {
            break;
        }

        char start_ts[32], end_ts[32];
        const char *after_st = find_json_str_value(st_pos, sec_end, key_used,
                                                   start_ts, sizeof(start_ts));
        if (!after_st) {
            cursor = st_pos + strlen(key_used);
            continue;
        }

        const char *next_st = find_json_key(after_st, sec_end, "\"StartTime\"");
        if (!next_st) {
            next_st = find_json_key(after_st, sec_end, "\"startTime\"");
        }
        const char *entry_end = next_st ? next_st : sec_end;

        const char *after_et = find_json_str_value(after_st, entry_end, "\"EndTime\"",
                                                   end_ts, sizeof(end_ts));
        if (!after_et) {
            after_et = find_json_str_value(after_st, entry_end, "\"endTime\"",
                                           end_ts, sizeof(end_ts));
        }

        char s_date[11], e_date[11];
        int s_min = 0, e_min = 0;
        if (after_et &&
            parse_iso_timestamp(start_ts, s_date, &s_min) &&
            parse_iso_timestamp(end_ts, e_date, &e_min)) {
            int s_cmp = cmp_date_str(s_date, target_date);
            int e_cmp = cmp_date_str(e_date, target_date);

            /* Map slot to relative minutes from target_date 00:00 */
            int rel_start = (s_cmp < 0) ? -1440 : (s_cmp > 0 ? 2880 : s_min);
            int rel_end   = (e_cmp < 0) ? -1440 : (e_cmp > 0 ? (24 * 60 + e_min) : e_min);

            /* Check overlap with [09:00, 19:00] => [540, 1140] */
            if (rel_start < (19 * 60) && rel_end > (9 * 60)) {
                float pop_f = 0.0f;
                if (extract_number_in_slice(after_et, entry_end,
                                            "\"ProbabilityOfPrecipitation\"", &pop_f)) {
                    int pop_i = (int)(pop_f + 0.5f);
                    if (!(*out_has_pop) || pop_i > *out_max_pop) {
                        *out_max_pop = pop_i;
                        *out_has_pop = true;
                    }
                }
            }
        }

        cursor = entry_end;
    }
}

static bool parse_cwa_json(const char *json, const char *target_date, cwa_weather_report_t *rep) {
    const char *json_end = json + strlen(json);
    const char *rec = find_json_key(json, json_end, "\"records\"");
    const char *cursor = rec ? rec : json;

    float temp_sum = 0.0f;
    int temp_cnt = 0;
    float rh_sum = 0.0f;
    int rh_cnt = 0;

    while (cursor < json_end) {
        const char *el_pos = find_json_key(cursor, json_end, "\"ElementName\"");
        const char *key_used = "\"ElementName\"";
        if (!el_pos) {
            el_pos = find_json_key(cursor, json_end, "\"elementName\"");
            key_used = "\"elementName\"";
        }
        if (!el_pos) {
            break;
        }

        char el_name[64];
        const char *after_name = find_json_str_value(el_pos, json_end,
                                                     key_used,
                                                     el_name, sizeof(el_name));
        if (!after_name) {
            cursor = el_pos + strlen(key_used);
            continue;
        }

        const char *next_el = find_json_key(after_name, json_end, "\"ElementName\"");
        if (!next_el) {
            next_el = find_json_key(after_name, json_end, "\"elementName\"");
        }
        const char *sec_end = next_el ? next_el : json_end;

        /* Match Chinese UTF-8 names (new CWA schema) or short codes (legacy) */
        if (strcmp(el_name, "\xE6\xBA\xAB\xE5\xBA\xA6") == 0 || strcmp(el_name, "T") == 0) {
            /* 溫度 */
            parse_point_element(after_name, sec_end, target_date,
                                "\"Temperature\"", &temp_sum, &temp_cnt);
        } else if (strcmp(el_name, "\xE7\x9B\xB8\xE5\xB0\x8D\xE6\xBF\x95\xE5\xBA\xA6") == 0 ||
                   strcmp(el_name, "RH") == 0) {
            /* 相對濕度 */
            parse_point_element(after_name, sec_end, target_date,
                                "\"RelativeHumidity\"", &rh_sum, &rh_cnt);
        } else if (strstr(el_name, "\xE9\x99\x8D\xE9\x9B\xA8\xE6\xA9\x9F\xE7\x8E\x87") != NULL ||
                   strncmp(el_name, "PoP", 3) == 0) {
            /* 3小時降雨機率 / PoP6h */
            parse_pop_element(after_name, sec_end, target_date,
                              &rep->max_pop, &rep->has_pop);
        }

        cursor = sec_end;
    }

    if (temp_cnt > 0) {
        rep->avg_temp_c = temp_sum / (float)temp_cnt;
        rep->has_temp = true;
    }
    if (rh_cnt > 0) {
        rep->avg_rh_pct = rh_sum / (float)rh_cnt;
        rep->has_rh = true;
    }

    return rep->has_pop || rep->has_temp || rep->has_rh;
}

static cwa_status_t fetch_for_date(const char *api_key,
                                   const char *dataset_id,
                                   const char *location_encoded,
                                   const struct tm *target_tm,
                                   bool is_tomorrow,
                                   cwa_weather_report_t *out_report) {
    char date_str[16];
    snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d",
             target_tm->tm_year + 1900, target_tm->tm_mon + 1, target_tm->tm_mday);

    char path[512];
    snprintf(path, sizeof(path),
             "/api/v1/rest/datastore/%s"
             "?Authorization=%s"
             "&format=JSON"
             "&LocationName=%s"
             "&ElementName=%s"
             "&timeFrom=%sT06:00:00"
             "&timeTo=%sT21:00:00",
             dataset_id, api_key, location_encoded, CWA_ELEMENTS_ENCODED,
             date_str, date_str);

    int http_code = 0;
    const char *body = NULL;
    cwa_status_t st = https_get_cwa(path, &http_code, &body);
    out_report->http_status = http_code;
    if (st != CWA_OK) {
        return st;
    }

    out_report->is_tomorrow = is_tomorrow;
    out_report->target_month = target_tm->tm_mon + 1;
    out_report->target_day = target_tm->tm_mday;

    if (!parse_cwa_json(body, date_str, out_report)) {
        return CWA_ERR_PARSE;
    }
    return CWA_OK;
}

cwa_status_t cwa_fetch_daytime_weather(const char *api_key,
                                       const char *dataset_id,
                                       const char *location_encoded,
                                       time_t utc_now,
                                       cwa_weather_report_t *out_report) {
    if (!out_report) {
        return CWA_ERR_PARSE;
    }
    memset(out_report, 0, sizeof(*out_report));

    if (!api_key || api_key[0] == '\0' || strcmp(api_key, "YOUR_CWA_API_KEY") == 0) {
        return CWA_ERR_NO_KEY;
    }

    time_t tw_now = utc_now + TAIWAN_UTC_OFFSET_S;
    struct tm tw_tm;
    struct tm *tmp_tm = gmtime(&tw_now);
    if (!tmp_tm) {
        return CWA_ERR_PARSE;
    }
    tw_tm = *tmp_tm;

    /* If it is already 19:00 or later in Taiwan, automatically query tomorrow's 09:00~19:00 */
    bool is_tomorrow = false;
    time_t target_epoch = tw_now;
    if (tw_tm.tm_hour >= 19) {
        is_tomorrow = true;
        target_epoch += 86400;
    }

    struct tm target_tm;
    tmp_tm = gmtime(&target_epoch);
    if (!tmp_tm) {
        return CWA_ERR_PARSE;
    }
    target_tm = *tmp_tm;

    cwa_status_t st = fetch_for_date(api_key, dataset_id, location_encoded,
                                     &target_tm, is_tomorrow, out_report);

    /* Fallback: if booted near 18:00~19:00 and today's slots already passed, try tomorrow */
    if (st == CWA_ERR_PARSE && !is_tomorrow) {
        memset(out_report, 0, sizeof(*out_report));
        target_epoch += 86400;
        tmp_tm = gmtime(&target_epoch);
        if (!tmp_tm) {
            return CWA_ERR_PARSE;
        }
        target_tm = *tmp_tm;
        st = fetch_for_date(api_key, dataset_id, location_encoded,
                            &target_tm, true, out_report);
    }

    return st;
}

const char *cwa_status_str(cwa_status_t st) {
    switch (st) {
        case CWA_OK:                    return "OK";
        case CWA_ERR_NO_KEY:            return "NO_API_KEY";
        case CWA_ERR_TLS_INIT:          return "TLS_INIT_ERR";
        case CWA_ERR_CONNECT:           return "NET_CONN_ERR";
        case CWA_ERR_TIMEOUT:           return "NET_TIMEOUT";
        case CWA_ERR_HTTP_UNAUTHORIZED: return "API_KEY_401";
        case CWA_ERR_HTTP_STATUS:       return "HTTP_ERR";
        case CWA_ERR_PARSE:             return "PARSE_ERR";
        default:                        return "UNKNOWN_ERR";
    }
}
