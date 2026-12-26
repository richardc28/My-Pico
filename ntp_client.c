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

#define NTP_PORT    123
#define NTP_MSG_LEN 48
#define NTP_DELTA   2208988800UL /* Seconds between 1900-01-01 and 1970-01-01 */

static const char *k_ntp_servers[] = {
    "tw.pool.ntp.org",
    "pool.ntp.org",
    "time.google.com"
};

typedef struct {
    ip_addr_t server_ip;
    struct udp_pcb *pcb;
    volatile bool done;
    volatile bool ok;
    volatile time_t utc_time;
} ntp_state_t;

static void ntp_send_request(ntp_state_t *st) {
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, NTP_MSG_LEN, PBUF_RAM);
    if (!p) {
        st->ok = false;
        st->done = true;
        return;
    }

    uint8_t *req = (uint8_t *)p->payload;
    memset(req, 0, NTP_MSG_LEN);
    req[0] = 0x1B; /* LI=0, VN=3, Mode=3 (client) */

    err_t err = udp_sendto(st->pcb, p, &st->server_ip, NTP_PORT);
    pbuf_free(p);

    if (err != ERR_OK) {
        st->ok = false;
        st->done = true;
    }
}

static void ntp_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
    (void)name;
    ntp_state_t *st = (ntp_state_t *)arg;
    if (ipaddr) {
        st->server_ip = *ipaddr;
        ntp_send_request(st);
    } else {
        st->ok = false;
        st->done = true;
    }
}

static void ntp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr, u16_t port) {
    (void)pcb;
    ntp_state_t *st = (ntp_state_t *)arg;

    if (!p) {
        return;
    }

    uint8_t mode = pbuf_get_at(p, 0) & 0x07;
    uint8_t stratum = pbuf_get_at(p, 1);

    if (ip_addr_cmp(addr, &st->server_ip) &&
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
            st->utc_time = (time_t)(sec_1900 - NTP_DELTA);
            st->ok = true;
            st->done = true;
        }
    }

    pbuf_free(p);
}

static bool ntp_query_once(const char *host, time_t *out_utc, uint32_t timeout_ms) {
    ntp_state_t st;
    memset(&st, 0, sizeof(st));

    cyw43_arch_lwip_begin();
    st.pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
    if (!st.pcb) {
        cyw43_arch_lwip_end();
        return false;
    }

    udp_recv(st.pcb, ntp_recv_cb, &st);

    err_t err = dns_gethostbyname(host, &st.server_ip, ntp_dns_cb, &st);
    if (err == ERR_OK) {
        ntp_send_request(&st);
    } else if (err != ERR_INPROGRESS) {
        st.done = true;
        st.ok = false;
    }
    cyw43_arch_lwip_end();

    uint32_t elapsed = 0;
    while (!st.done && elapsed < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        elapsed += 50;
    }

    cyw43_arch_lwip_begin();
    udp_recv(st.pcb, NULL, NULL);
    udp_remove(st.pcb);
    st.pcb = NULL;
    cyw43_arch_lwip_end();

    if (st.done && st.ok) {
        *out_utc = st.utc_time;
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
    if (per_try < 3000) {
        per_try = 3000;
    }

    for (size_t i = 0; i < count; i++) {
        if (ntp_query_once(k_ntp_servers[i], out_utc, per_try)) {
            return true;
        }
    }
    return false;
}
