#include "ntp_client.h"

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"

#define NTP_PORT             123
#define NTP_MSG_LEN          48
#define NTP_DELTA            2208988800UL /* Seconds between 1900-01-01 and 1970-01-01 */
#define NTP_RESEND_PERIOD_MS 1500

static const char *k_ntp_servers[] = {
    "time.stdtime.gov.tw",
    "tw.pool.ntp.org",
    "pool.ntp.org",
    "time.google.com"
};

/*
 * Static state + generation ID so a late lwIP DNS/UDP callback after timeout
 * can NEVER dereference dead stack memory.
 */
typedef struct {
    ip_addr_t server_ip;
    struct udp_pcb *pcb;
    uint32_t active_gen;
    volatile bool in_flight;
    volatile bool dns_ready;
    volatile bool done;
    volatile bool ok;
    volatile time_t utc_time;
} ntp_state_t;

static ntp_state_t s_ntp;

static void ntp_send_request_locked(void) {
    if (!s_ntp.in_flight || !s_ntp.pcb || !s_ntp.dns_ready) {
        return;
    }

    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, NTP_MSG_LEN, PBUF_RAM);
    if (!p) {
        return;
    }

    uint8_t *req = (uint8_t *)p->payload;
    memset(req, 0, NTP_MSG_LEN);
    req[0] = 0x1B; /* LI=0, VN=3, Mode=3 (client) */

    (void)udp_sendto(s_ntp.pcb, p, &s_ntp.server_ip, NTP_PORT);
    pbuf_free(p);
}

static void ntp_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
    (void)name;
    uint32_t gen = (uint32_t)(uintptr_t)arg;

    /* Ignore stale callbacks from previous timed-out attempts */
    if (!s_ntp.in_flight || gen != s_ntp.active_gen) {
        return;
    }

    if (ipaddr) {
        s_ntp.server_ip = *ipaddr;
        s_ntp.dns_ready = true;
        ntp_send_request_locked();
    } else {
        s_ntp.ok = false;
        s_ntp.done = true;
    }
}

static void ntp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr, u16_t port) {
    (void)pcb;
    uint32_t gen = (uint32_t)(uintptr_t)arg;

    if (!p) {
        return;
    }

    if (!s_ntp.in_flight || gen != s_ntp.active_gen) {
        pbuf_free(p);
        return;
    }

    uint8_t mode = pbuf_get_at(p, 0) & 0x07;
    uint8_t stratum = pbuf_get_at(p, 1);

    if (s_ntp.dns_ready &&
        ip_addr_cmp(addr, &s_ntp.server_ip) &&
        port == NTP_PORT &&
        p->tot_len >= NTP_MSG_LEN &&
        mode == 0x04 &&
        stratum != 0) {
        uint8_t sec_buf[4] = {0};
        pbuf_copy_partial(p, sec_buf, sizeof(sec_buf), 40);
        uint32_t sec_1900 = ((uint32_t)sec_buf[0] << 24) |
                            ((uint32_t)sec_buf[1] << 16) |
                            ((uint32_t)sec_buf[2] << 8)  |
                            (uint32_t)sec_buf[3];
        if (sec_1900 > NTP_DELTA) {
            s_ntp.utc_time = (time_t)(sec_1900 - NTP_DELTA);
            s_ntp.ok = true;
            s_ntp.done = true;
        }
    }

    pbuf_free(p);
}

static bool ntp_query_once(const char *host, time_t *out_utc, uint32_t timeout_ms) {
    cyw43_arch_lwip_begin();
    s_ntp.active_gen++;
    uint32_t my_gen = s_ntp.active_gen;
    s_ntp.in_flight = true;
    s_ntp.dns_ready = false;
    s_ntp.done = false;
    s_ntp.ok = false;
    s_ntp.utc_time = 0;

    s_ntp.pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
    if (!s_ntp.pcb) {
        s_ntp.in_flight = false;
        cyw43_arch_lwip_end();
        return false;
    }

    udp_recv(s_ntp.pcb, ntp_recv_cb, (void *)(uintptr_t)my_gen);

    err_t err = dns_gethostbyname(host, &s_ntp.server_ip, ntp_dns_cb, (void *)(uintptr_t)my_gen);
    if (err == ERR_OK) {
        s_ntp.dns_ready = true;
        ntp_send_request_locked();
    } else if (err != ERR_INPROGRESS) {
        s_ntp.done = true;
        s_ntp.ok = false;
    }
    cyw43_arch_lwip_end();

    uint32_t elapsed = 0;
    uint32_t since_resend = 0;
    while (!s_ntp.done && elapsed < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        elapsed += 50;
        since_resend += 50;

        /* Periodically resend UDP packet in case the first packet was dropped by ARP/Wi-Fi */
        if (since_resend >= NTP_RESEND_PERIOD_MS && s_ntp.dns_ready && !s_ntp.done) {
            since_resend = 0;
            cyw43_arch_lwip_begin();
            ntp_send_request_locked();
            cyw43_arch_lwip_end();
        }
    }

    cyw43_arch_lwip_begin();
    s_ntp.in_flight = false;
    if (s_ntp.pcb) {
        udp_recv(s_ntp.pcb, NULL, NULL);
        udp_remove(s_ntp.pcb);
        s_ntp.pcb = NULL;
    }
    bool success = s_ntp.done && s_ntp.ok;
    time_t result = s_ntp.utc_time;
    cyw43_arch_lwip_end();

    if (success) {
        *out_utc = result;
        return true;
    }
    return false;
}

bool ntp_sync_time(time_t *out_utc, uint32_t timeout_ms) {
    if (!out_utc) {
        return false;
    }

    size_t count = sizeof(k_ntp_servers) / sizeof(k_ntp_servers[0]);
    uint32_t per_try = timeout_ms / (uint32_t)count;
    if (per_try < 3500) {
        per_try = 3500;
    }

    for (size_t i = 0; i < count; i++) {
        if (ntp_query_once(k_ntp_servers[i], out_utc, per_try)) {
            return true;
        }
    }
    return false;
}
