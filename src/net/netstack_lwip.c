// IP 処理を lwIP で（2026-10-10）。netif.h の netstack_* を出す。アプリ時間（フラッシュ）にだけ動く（lwipopts.h を参照）。
// 受け取ったフレームは pbuf（PSRAM のヒープ）へ写して lwIP へ。lwIP の送るフレームはリンク層の待ち行列（SRAM）へ写す。
// 確かめ用に TCP の echo（ポート 7）を開いておく
#include "net/netif.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/dhcp.h"
#include "lwip/timeouts.h"
#include "lwip/etharp.h"
#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#include "lwip/mem.h"
#include "netif/ethernet.h"
#include "lwip/apps/sntp.h"
#include "lwip/dns.h"
#include "app/rtc.h"

#include <stdio.h>
#include <string.h>

unsigned char *
    sgnano_lwip_heap; // LWIP_RAM_HEAP_POINTER（PSRAM。起動後に 1 度だけ取って返さない）

static struct netif nif;
static bool inited, link;
static uint32_t shown_ip; // ログに出したアドレス（変わったら出す）
static uint32_t rx_frames, rx_drops, echo_conns, echo_bytes;

u32_t sys_now(void) {
    return to_ms_since_boot(get_absolute_time());
}

// ---- NTP（SNTP、2026-10-10）----
// サーバー: DHCP が配るもの（0 番、sntp_servermode_dhcp）・ntp.nict.jp・pool.ntp.org（名前は DNS で。DNS サーバーも DHCP から）
void sgnano_sntp_set(unsigned long sec, unsigned long usec) {
    const bool first = (!rtc_valid());
    rtc_set_utc((uint32_t)sec, (uint32_t)usec);
    rtc_tm_t t;
    rtc_local((&t), NULL);
    printf("[ntp] %s %04d-%02d-%02d %02d:%02d:%02d JST (step %ld ms)\n",
           (first ? "set" : "adjusted"), t.year, t.mon, t.day, t.hour, t.min,
           t.sec, (long)rtc_last_step_ms());
}
void sgnano_sntp_get(unsigned long *sec, unsigned long *usec) {
    const uint64_t u = rtc_utc_us();
    *sec = (unsigned long)(u / 1000000u);
    *usec = (unsigned long)(u % 1000000u);
}
static void ntp_start(void) {
    if (sntp_enabled())
        return;
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_servermode_dhcp(1);
    sntp_setservername(1, "ntp.nict.jp");
    sntp_setservername(2, "pool.ntp.org");
    sntp_init();
}

bool netstack_ntp_sync(void) {
    if (((!inited) || (!sntp_enabled())))
        return false;
    sntp_stop();
    sntp_init(); // 始め直すと、すぐ問い合わせる（SNTP_STARTUP_DELAY 0）
    return true;
}

void netstack_ntp_describe(char *buf, unsigned n) {
    if (((!inited) || (!sntp_enabled()))) {
        snprintf(buf, n, "NTP: waiting for the network");
        return;
    }
    int k = snprintf(buf, n, "NTP servers:");
    for (u8_t i = 0; (((i < SNTP_MAX_SERVERS) && (k > 0)) && ((unsigned)k < n));
         (i++)) {
        const char *name = sntp_getservername(i);
        const ip_addr_t *a = sntp_getserver(i);
        if (((!name) && ((!a) || ip_addr_isany(a))))
            continue;
        k += snprintf((buf + k), (n - (unsigned)k), " %s%s%s",
                      (name ? name : ipaddr_ntoa(a)),
                      (sntp_getreachability(i) ? "(ok)" : ""), "");
    }
}

// lwIP の乱数（xorshift32。種は起動からの µs と MAC）。暗号の強さは要らない
unsigned long sgnano_lwip_rand(void) {
    static uint32_t x;
    if ((!x)) {
        const uint8_t *m = link_mac();
        x = ((
            (time_us_32() ^ ((((uint32_t)m[3] << 24) | ((uint32_t)m[4] << 16)) |
                             ((uint32_t)m[5] << 8))) ^
            0x9E3779B9u));
        if ((!x))
            x = 1;
    }
    x ^= ((x << 13));
    x ^= ((x >> 17));
    x ^= ((x << 5));
    return x;
}

// lwIP の送るフレーム: リンク層の待ち行列へ写す。空きが無ければ捨てる（TCP は出し直す・ARP / DHCP も出し直す）
static err_t linkoutput(struct netif *n, struct pbuf *p) {
    (void)n;
    if ((p->tot_len > LINK_FRAME_MAX))
        return ERR_ARG;
    uint8_t *t = link_tx_buf();
    if ((!t))
        return ERR_MEM;
    pbuf_copy_partial(p, t, p->tot_len, 0);
    return ((link_send(p->tot_len) ? ERR_OK : ERR_MEM));
}

static err_t nif_init(struct netif *n) {
    n->name[0] = 'e';
    n->name[1] = 'n';
    n->output = etharp_output;
    n->linkoutput = linkoutput;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, link_mac(), 6);
    n->flags =
        (((NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP) | NETIF_FLAG_ETHERNET));
    netif_set_hostname(n, "sgnano");
    return ERR_OK;
}

// ---- TCP の echo（ポート 7）: 受け取ったものをそのまま返す ----
// 送れない分（送信の窓が足りない）は pbuf のまま持ち、送れた知らせ（tcp_sent）で続きを送る。受け取りの窓は送れた分だけ開ける
// （相手は返事が追いつくまで待つ）。1 本の接続につき 1 つの pbuf の鎖（arg）
static void echo_push(struct tcp_pcb *pcb) {
    struct pbuf **q = (struct pbuf **)pcb->callback_arg;
    while ((q && (*q))) {
        struct pbuf *p = (*q);
        const u16_t room = tcp_sndbuf(pcb);
        if ((!room))
            break;
        const u16_t k = (u16_t)((p->len < room) ? p->len : room);
        if ((tcp_write(pcb, p->payload, k, TCP_WRITE_FLAG_COPY) != ERR_OK))
            break;
        echo_bytes += k;
        tcp_recved(pcb, k);
        if ((k < p->len)) {
            pbuf_remove_header(p, k);
            break;
        } // 窓が尽きた: 残りは次の tcp_sent で
        *q = p->next;
        if ((*q))
            pbuf_ref((*q));
        pbuf_free(p);
    }
    tcp_output(pcb);
}
static err_t echo_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)arg;
    (void)len;
    echo_push(pcb);
    return ERR_OK;
}
static void echo_close(struct tcp_pcb *pcb) {
    struct pbuf **q = (struct pbuf **)pcb->callback_arg;
    if (q) {
        if ((*q))
            pbuf_free((*q));
        mem_free(q);
    }
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_close(pcb);
}
static void echo_err(void *arg,
                     err_t err) { // pcb はもう無い（lwIP が片付けた）
    (void)err;
    struct pbuf **q = (struct pbuf **)arg;
    if (q) {
        if ((*q))
            pbuf_free((*q));
        mem_free(q);
    }
}
static err_t echo_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p,
                       err_t err) {
    struct pbuf **q = (struct pbuf **)arg;
    if (((!p) || (err != ERR_OK))) {
        if (p)
            pbuf_free(p);
        echo_close(pcb);
        return ERR_OK;
    } // 相手が閉じた
    if ((*q))
        pbuf_cat((*q), p);
    else
        *q = p; // 鎖の後ろへ
    echo_push(pcb);
    return ERR_OK;
}
static err_t echo_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)arg;
    if (((err != ERR_OK) || (!pcb)))
        return ERR_VAL;
    struct pbuf **q = mem_malloc(sizeof *q);
    if ((!q))
        return ERR_MEM;
    *q = NULL;
    echo_conns++;
    tcp_arg(pcb, q);
    tcp_recv(pcb, echo_recv);
    tcp_sent(pcb, echo_sent);
    tcp_err(pcb, echo_err);
    return ERR_OK;
}
static void echo_start(void) {
    struct tcp_pcb *pcb = tcp_new();
    if (((!pcb) || (tcp_bind(pcb, IP_ADDR_ANY, 7) != ERR_OK))) {
        printf("[net] could not open the echo port\n");
        return;
    }
    pcb = tcp_listen(pcb);
    tcp_accept(pcb, echo_accept);
}

// 初めてリンクが上がったとき: ヒープを取り、lwIP を始める
static bool init_once(void) {
    if (inited)
        return true;
    sgnano_lwip_heap =
        pmem_alloc((MEM_SIZE + 64u), 8, VMEM_HEAP_HIGH, "lwip heap");
    if ((!sgnano_lwip_heap)) {
        printf("[net] no PSRAM for the lwIP heap\n");
        return false;
    }
    lwip_init();
    netif_add((&nif), IP4_ADDR_ANY, IP4_ADDR_ANY, IP4_ADDR_ANY, NULL, nif_init,
              ethernet_input);
    netif_set_default((&nif));
    netif_set_up((&nif));
    echo_start();
    inited = true;
    printf("[net] lwIP %s started (heap %u KB in PSRAM)\n", LWIP_VERSION_STRING,
           (unsigned)(MEM_SIZE / 1024u));
    return true;
}

void netstack_link(bool up) {
    if ((!init_once()))
        return;
    link = up;
    if (up) {
        netif_set_link_up((&nif));
        dhcp_start((&nif));
    } else {
        dhcp_release_and_stop((&nif));
        netif_set_link_down((&nif));
        shown_ip = 0;
    }
}

void netstack_input(const uint8_t *frame, unsigned len) {
    if (((!inited) || (!len)))
        return;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if ((!p)) {
        rx_drops++;
        return;
    }
    pbuf_take(p, frame, (u16_t)len);
    rx_frames++;
    if ((nif.input(p, (&nif)) != ERR_OK))
        pbuf_free(p);
}

void netstack_tick(void) {
    if ((!inited))
        return;
    sys_check_timeouts();
    const uint32_t ip = ip4_addr_get_u32(netif_ip4_addr((&nif)));
    if ((ip != shown_ip)) {
        shown_ip = ip;
        if (ip) {
            printf("[net] DHCP bound: %s\n",
                   ip4addr_ntoa(netif_ip4_addr((&nif))));
            ntp_start();
        }
    }
}

void netstack_describe(char *buf, unsigned n) {
    if ((!inited)) {
        snprintf(buf, n, "lwIP: not started");
        return;
    }
    const uint32_t ip = ip4_addr_get_u32(netif_ip4_addr((&nif)));
    if ((!ip)) {
        snprintf(buf, n, "DHCP: %s", (link ? "waiting" : "link down"));
        return;
    }
    char a[16], g[16];
    snprintf(a, sizeof a, "%s", ip4addr_ntoa(netif_ip4_addr((&nif))));
    snprintf(g, sizeof g, "%s", ip4addr_ntoa(netif_ip4_gw((&nif))));
    unsigned bits = 0;
    for (uint32_t m = lwip_ntohl(ip4_addr_get_u32(netif_ip4_netmask((&nif))));
         (m & 0x80000000u); (m <<= 1))
        bits++;
    snprintf(buf, n, "%s/%u gw %s, echo %lu conn %lu B", a, bits, g,
             (unsigned long)echo_conns, (unsigned long)echo_bytes);
}
