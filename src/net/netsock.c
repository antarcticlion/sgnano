// mruby の Socket 用の TCP クライアント（2026-10-30）。説明は netsock.h。
// lwIP は NO_SYS。ここは Ruby のタスク（優先度 9）から呼び、待つ間は眠ってアプリのループへ譲る。
// 受信は LAN のタスクの tcp_recv から環へ写す（作り手と読み手は別のタスクなので、印だけを volatile にする）。
#include "net/netsock.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include "pico/stdlib.h"
#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/netif.h"
#include <stdio.h>
#include <string.h>

#define RX_BYTES 8192u // TCP_WND (4*MSS = 5840) より大きい

struct netsock {
    struct tcp_pcb *pcb;
    volatile bool connected, closed, failed;
    volatile uint32_t rx_head, rx_tail,
        rx_acked; // rx_acked = already credited to lwIP
    uint8_t *rx;
    ip_addr_t peer;
    uint16_t peer_port;
    const char *why;
    volatile bool dns_done;
    volatile int8_t dns_err;
    ip_addr_t dns_ip;
};

static void net_lock(void) {
    unsigned old;
    (void)mb_task_set_preempt_limit(mb_self(), 0, (&old));
    (void)old;
}
static void net_unlock(void) {
    (void)mb_task_set_preempt_limit(mb_self(), MB_PREEMPT_LIMIT_NONE, NULL);
}

static void fail(netsock_t *s, const char *why) {
    s->failed = true;
    s->closed = true;
    if ((!s->why))
        s->why = why;
}

static err_t cb_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p,
                     err_t err) {
    (void)pcb;
    netsock_t *s = arg;
    if ((!s)) {
        if (p)
            pbuf_free(p);
        return ERR_OK;
    }
    if (((!p) || (err != ERR_OK))) {
        if (p)
            pbuf_free(p);
        s->closed = true;
        return ERR_OK;
    }
    uint32_t head = s->rx_head, tail = s->rx_tail;
    const uint32_t room = ((RX_BYTES - (head - tail)));
    uint32_t copy = (((p->tot_len < room) ? p->tot_len : room));
    for (struct pbuf *q = p; (q && copy); (q = q->next)) {
        uint32_t k = (((q->len < copy) ? q->len : copy));
        uint32_t at = ((head & (RX_BYTES - 1u))),
                 first = ((((RX_BYTES - at) < k) ? (RX_BYTES - at) : k));
        memcpy((s->rx + at), q->payload, first);
        if ((first < k))
            memcpy(s->rx, ((const uint8_t *)q->payload + first), (k - first));
        head += k;
        copy -= k;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    s->rx_head = head;
    // Give TCP window credit as soon as the ring has room, not only when the
    // application calls read().  This keeps ACKs flowing while Ruby/Python is
    // busy and lets the sender fill the 64 KB/s USB pipe.
    uint32_t acked = s->rx_acked;
    if ((((head - tail) <= (RX_BYTES - (4u * 1460u))) && (head != acked))) {
        uint32_t ack = ((head - acked));
        if ((ack > 0xFFFFu))
            ack = 0xFFFFu;
        s->rx_acked = ((acked + ack));
        tcp_recved(pcb, (u16_t)ack);
    }
    pbuf_free(p);
    return ERR_OK;
}
static err_t cb_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)arg;
    (void)pcb;
    (void)len;
    return ERR_OK;
}
static err_t cb_connected(void *arg, struct tcp_pcb *pcb, err_t err) {
    netsock_t *s = arg;
    (void)pcb;
    if ((!s))
        return ERR_OK;
    if ((err == ERR_OK))
        s->connected = true;
    else
        fail(s, "connection failed");
    return ERR_OK;
}
static void cb_err(void *arg, err_t err) {
    netsock_t *s = arg;
    (void)err;
    if ((!s))
        return;
    s->pcb = NULL;
    fail(s, "connection reset");
}

static void cb_dns(const char *name, const ip_addr_t *ip, void *arg) {
    (void)name;
    netsock_t *s = arg;
    if ((!s))
        return;
    if (ip) {
        s->dns_ip = (*ip);
        s->dns_done = true;
    } else {
        s->dns_err = -1;
        s->dns_done = true;
    }
}

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

netsock_t *netsock_open(const char *host, uint16_t port, uint32_t timeout_ms,
                        const char **why) {
    *why = NULL;
    struct netif *nif = netif_default;
    if ((((!nif) || (!netif_is_up(nif))) ||
         ip4_addr_isany_val((*netif_ip4_addr(nif))))) {
        *why = "the network is not ready (no IP address)";
        return NULL;
    }
    netsock_t *s = pmem_alloc(sizeof *s, 4, VMEM_PLANE, "netsock");
    if ((!s)) {
        *why = "no PSRAM";
        return NULL;
    }
    memset(s, 0, sizeof *s);
    s->rx = pmem_alloc(RX_BYTES, 4, VMEM_PLANE, "netsock rx");
    if ((!s->rx)) {
        pmem_free(s);
        *why = "no PSRAM";
        return NULL;
    }

    ip_addr_t ip;
    const uint32_t t0 = now_ms();
    if ((!ipaddr_aton(host, (&ip)))) {
        s->dns_done = false;
        s->dns_err = 0;
        net_lock();
        const err_t e = dns_gethostbyname(host, (&s->dns_ip), cb_dns, s);
        net_unlock();
        if ((e == ERR_OK)) {
            s->dns_done = true;
        } else if ((e != ERR_INPROGRESS)) {
            pmem_free(s->rx);
            pmem_free(s);
            *why = "could not resolve the name";
            return NULL;
        }
        while ((!s->dns_done)) {
            if (((now_ms() - t0) >= timeout_ms)) {
                pmem_free(s->rx);
                pmem_free(s);
                *why = "name resolution timed out";
                return NULL;
            }
            (void)mb_sleep_us(1000);
        }
        if ((s->dns_err || ip_addr_isany_val(s->dns_ip))) {
            pmem_free(s->rx);
            pmem_free(s);
            *why = "could not resolve the name";
            return NULL;
        }
        ip = s->dns_ip;
    }
    s->peer = ip;
    s->peer_port = port;
    net_lock();
    s->pcb = tcp_new();
    if ((!s->pcb)) {
        net_unlock();
        pmem_free(s->rx);
        pmem_free(s);
        *why = "no TCP control block";
        return NULL;
    }
    tcp_arg(s->pcb, s);
    tcp_recv(s->pcb, cb_recv);
    tcp_sent(s->pcb, cb_sent);
    tcp_err(s->pcb, cb_err);
    tcp_nagle_disable(s->pcb);
    const err_t ce = tcp_connect(s->pcb, (&ip), port, cb_connected);
    net_unlock();
    if ((ce != ERR_OK)) {
        net_lock();
        tcp_abort(s->pcb);
        net_unlock();
        s->pcb = NULL;
        pmem_free(s->rx);
        pmem_free(s);
        *why = "could not start the connection";
        return NULL;
    }
    while (((!s->connected) && (!s->failed))) {
        if (((now_ms() - t0) >= timeout_ms)) {
            net_lock();
            if (s->pcb)
                tcp_abort(s->pcb);
            net_unlock();
            s->pcb = NULL;
            pmem_free(s->rx);
            pmem_free(s);
            *why = "connection timed out";
            return NULL;
        }
        (void)mb_sleep_us(1000);
    }
    if ((s->failed || (!s->connected))) {
        net_lock();
        if (s->pcb)
            tcp_abort(s->pcb);
        net_unlock();
        s->pcb = NULL;
        pmem_free(s->rx);
        pmem_free(s);
        *why = ((s->why ? s->why : "connection failed"));
        return NULL;
    }
    return s;
}

int netsock_write(netsock_t *s, const void *buf, unsigned n,
                  uint32_t timeout_ms) {
    if ((((!s) || (!s->pcb)) || s->failed))
        return -1;
    const uint8_t *p = buf;
    unsigned left = n;
    const uint32_t t0 = now_ms();
    while (left) {
        net_lock();
        const u16_t room = tcp_sndbuf(s->pcb);
        if (room) {
            const u16_t k = (u16_t)((left < room) ? left : room);
            const err_t e = tcp_write(s->pcb, p, k, TCP_WRITE_FLAG_COPY);
            if ((e == ERR_OK)) {
                (void)tcp_output(s->pcb);
                p += k;
                left -= k;
            }
            net_unlock();
            if ((e == ERR_OK))
                continue;
            if ((e != ERR_MEM))
                return -1;
        } else
            net_unlock();
        if (((now_ms() - t0) >= timeout_ms))
            return -1;
        (void)mb_sleep_us(1000);
    }
    return (int)n;
}

int netsock_read(netsock_t *s, void *buf, unsigned n, uint32_t timeout_ms) {
    if ((!s))
        return -2;
    const uint32_t t0 = now_ms();
    for (;;) {
        uint32_t head = s->rx_head, tail = s->rx_tail;
        if ((head != tail)) {
            uint32_t have = ((head - tail));
            if ((have > n))
                have = n;
            uint32_t at = ((tail & (RX_BYTES - 1u))),
                     first =
                         ((((RX_BYTES - at) < have) ? (RX_BYTES - at) : have));
            memcpy(buf, (s->rx + at), first);
            if ((first < have))
                memcpy(((uint8_t *)buf + first), s->rx, (have - first));
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            s->rx_tail = ((tail + have));
            const uint32_t acked = s->rx_acked;
            if ((s->pcb && ((int32_t)(s->rx_tail - acked) > 0))) {
                uint32_t ack = ((s->rx_tail - acked));
                if ((ack > 0xFFFFu))
                    ack = 0xFFFFu;
                s->rx_acked = ((acked + ack));
                net_lock();
                tcp_recved(s->pcb, (u16_t)ack);
                net_unlock();
            }
            return (int)have;
        }
        if (s->failed)
            return -2;
        if (s->closed)
            return 0;
        if (((now_ms() - t0) >= timeout_ms))
            return -1;
        (void)mb_sleep_us(1000);
    }
}

unsigned netsock_available(const netsock_t *s) {
    return ((s ? (s->rx_head - s->rx_tail) : 0));
}
bool netsock_closed(const netsock_t *s) {
    return ((((!s) || s->closed) || s->failed));
}
const char *netsock_error(netsock_t *s) {
    return (((s && s->why) ? s->why : "network error"));
}

void netsock_close(netsock_t *s) {
    if ((!s))
        return;
    net_lock();
    if (s->pcb) {
        tcp_arg(s->pcb, NULL);
        tcp_recv(s->pcb, NULL);
        tcp_sent(s->pcb, NULL);
        tcp_err(s->pcb, NULL);
        if ((tcp_close(s->pcb) != ERR_OK))
            tcp_abort(s->pcb);
        s->pcb = NULL;
    }
    net_unlock();
    if (s->rx)
        pmem_free(s->rx);
    pmem_free(s);
}

void netsock_peer(netsock_t *s, char *buf, unsigned n, uint16_t *port) {
    if ((!s)) {
        if (n)
            buf[0] = 0;
        if (port)
            *port = 0;
        return;
    }
    snprintf(buf, n, "%s", ipaddr_ntoa((&s->peer)));
    if (port)
        *port = s->peer_port;
}
