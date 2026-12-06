// 小さな IP の処理（2026-10-10）: DHCP でアドレスを取り、ARP と ping（ICMP echo）に答える。netif.h の netstack_* を出す。
// lwIP（netstack_lwip.c）を使わないとき（-DSGNANO_NET_LWIP=OFF）の代わり。アプリ時間（フラッシュ）。
// 送るのは 1 度に 1 フレーム（ecm の tx_buf）。送信中に答えるべきものが来たら捨てる（相手が再送する）。
#include "net/netif.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define ETH_ARP 0x0806u
#define ETH_IP 0x0800u
#define DHCP_RETRY_MS 3000u

enum { D_IDLE, D_DISCOVER, D_REQUEST, D_BOUND };

static struct {
    uint32_t ip, mask, gw, dns, server, lease_s;
    uint32_t offered;
    uint8_t dhcp;
    uint32_t xid;
    uint32_t sent_ms, bound_ms;
    uint32_t pings;
    bool link;
} N;

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t rd32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}
static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t csum(const uint8_t *p, unsigned n, uint32_t sum) {
    for (; (n > 1u); (n -= 2u), (p += 2))
        sum += rd16(p);
    if (n)
        sum += (((uint32_t)p[0] << 8));
    while ((sum >> 16))
        sum = (((sum & 0xFFFFu) + (sum >> 16)));
    return (uint16_t)(~sum);
}

static void ip_str(uint32_t a, char *s, unsigned n) {
    snprintf(s, n, "%lu.%lu.%lu.%lu", (unsigned long)(a >> 24),
             (unsigned long)((a >> 16) & 255u),
             (unsigned long)((a >> 8) & 255u), (unsigned long)(a & 255u));
}

// イーサネットの頭（宛先・送り元・種類）を書く
static void eth_head(uint8_t *f, const uint8_t *dst, uint16_t type) {
    memcpy(f, dst, 6);
    memcpy((f + 6), link_mac(), 6);
    wr16((f + 12), type);
}

// IPv4 の頭（20 バイト、選択肢なし）を書く。len = IP 全体の長さ
static void ip_head(uint8_t *h, uint8_t proto, uint32_t src, uint32_t dst,
                    unsigned len) {
    static uint16_t id;
    h[0] = 0x45;
    h[1] = 0;
    wr16((h + 2), (uint16_t)len);
    wr16((h + 4), (++id));
    wr16((h + 6), 0x4000u); // DF
    h[8] = 64;
    h[9] = proto;
    wr16((h + 10), 0);
    wr32((h + 12), src);
    wr32((h + 16), dst);
    wr16((h + 10), csum(h, 20, 0));
}

// ---- ARP ----
static void arp_rx(const uint8_t *f, unsigned len) {
    if (((len < 42u) || (!N.ip)))
        return;
    const uint8_t *a = ((f + 14));
    if ((((rd16(a) != 1u) || (rd16((a + 2)) != ETH_IP)) ||
         (rd16((a + 6)) != 1u)))
        return; // イーサネット・IPv4・要求だけ
    if ((rd32((a + 24)) != N.ip))
        return;
    uint8_t *t = link_tx_buf();
    if ((!t))
        return;
    eth_head(t, (a + 8), ETH_ARP);
    uint8_t *r = ((t + 14));
    wr16(r, 1);
    wr16((r + 2), ETH_IP);
    r[4] = 6;
    r[5] = 4;
    wr16((r + 6), 2); // 応答
    memcpy((r + 8), link_mac(), 6);
    wr32((r + 14), N.ip);
    memcpy((r + 18), (a + 8), 6);
    memcpy((r + 24), (a + 14), 4);
    link_send(42);
}

// ---- ICMP echo（ping）----
static void icmp_rx(const uint8_t *f, unsigned len, const uint8_t *ip,
                    unsigned ihl, unsigned ip_len) {
    const uint8_t *ic = ((ip + ihl));
    const unsigned n = ((ip_len - ihl));
    if (((n < 8u) || (ic[0] != 8u)))
        return; // echo request だけ
    uint8_t *t = link_tx_buf();
    if (((!t) || (((14u + 20u) + n) > 1500u)))
        return;
    eth_head(t, (f + 6), ETH_IP);
    ip_head((t + 14), 1, N.ip, rd32((ip + 12)), (20u + n));
    uint8_t *r = ((t + 34));
    memcpy(r, ic, n);
    r[0] = 0;
    r[2] = ((r[3] = 0)); // echo reply
    wr16((r + 2), csum(r, n, 0));
    N.pings++;
    link_send((34u + n));
    (void)len;
}

// ---- DHCP ----
static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void dhcp_send(uint8_t type) {
    uint8_t *t = link_tx_buf();
    if ((!t))
        return;
    memset(t, 0, (((14u + 20u) + 8u) + 300u));
    eth_head(t, bcast, ETH_IP);
    uint8_t *u = ((t + 34)), *b = ((u + 8));
    b[0] = 1;
    b[1] = 1;
    b[2] = 6; // 要求・イーサネット・アドレス長 6
    wr32((b + 4), N.xid);
    wr16((b + 10),
         0x8000u); // ブロードキャストで返してもらう（まだアドレスが無い）
    memcpy((b + 28), link_mac(), 6);
    wr32((b + 236), 0x63825363u); // magic cookie
    uint8_t *o = ((b + 240));
    *o++ = 53;
    *o++ = 1;
    *o++ = type; // 1 = DISCOVER、3 = REQUEST
    *o++ = 61;
    *o++ = 7;
    *o++ = 1;
    memcpy(o, link_mac(), 6);
    o += 6; // client identifier
    if ((type == 3)) {
        *o++ = 50;
        *o++ = 4;
        wr32(o, N.offered);
        o += 4; // 求めるアドレス
        *o++ = 54;
        *o++ = 4;
        wr32(o, N.server);
        o += 4; // サーバ
    }
    *o++ = 12;
    *o++ = 6;
    memcpy(o, "sgnano", 6);
    o += 6; // ホスト名
    *o++ = 55;
    *o++ = 4;
    *o++ = 1;
    *o++ = 3;
    *o++ = 6;
    *o++ = 51; // 欲しいもの: マスク・ルータ・DNS・リース
    *o++ = 255;
    unsigned blen = (unsigned)(o - b);
    if ((blen < 300u))
        blen = 300u; // BOOTP の最短
    const unsigned ulen = ((8u + blen));
    wr16(u, 68);
    wr16((u + 2), 67);
    wr16((u + 4), (uint16_t)ulen);
    wr16((u + 6), 0); // UDP の和は省く（IPv4 では 0 でよい）
    ip_head((t + 14), 17, 0, 0xFFFFFFFFu, (20u + ulen));
    if (link_send((34u + ulen)))
        N.sent_ms = to_ms_since_boot(get_absolute_time());
}

static void dhcp_start(void) {
    N.ip = 0;
    N.dhcp = D_DISCOVER;
    N.xid = (((time_us_32() ^ ((uint32_t)link_mac()[5] << 24)) ^ 0x5A5A0000u));
    N.sent_ms = 0; // すぐ送る
}

static void dhcp_rx(const uint8_t *b, unsigned n) {
    if (((((n < 240u) || (b[0] != 2u)) || (rd32((b + 4)) != N.xid)) ||
         (rd32((b + 236)) != 0x63825363u)))
        return;
    if ((memcmp((b + 28), link_mac(), 6) != 0))
        return;
    uint8_t type = 0;
    uint32_t mask = 0, gw = 0, dns = 0, server = 0, lease = 0;
    for (unsigned i = 240; ((i < n) && (b[i] != 255u));) {
        if ((b[i] == 0)) {
            i++;
            continue;
        }
        if ((((i + 1u) >= n) || (((i + 2u) + b[(i + 1)]) > n)))
            break;
        const uint8_t c = b[i], l = b[(i + 1)];
        const uint8_t *v = (((b + i) + 2));
        if (((c == 53) && (l >= 1)))
            type = v[0];
        else if (((c == 1) && (l >= 4)))
            mask = rd32(v);
        else if (((c == 3) && (l >= 4)))
            gw = rd32(v);
        else if (((c == 6) && (l >= 4)))
            dns = rd32(v);
        else if (((c == 54) && (l >= 4)))
            server = rd32(v);
        else if (((c == 51) && (l >= 4)))
            lease = rd32(v);
        i += ((2u + l));
    }
    char s[20];
    if (((type == 2) && (N.dhcp == D_DISCOVER))) { // OFFER -> REQUEST
        N.offered = rd32((b + 16));
        N.server = server;
        ip_str(N.offered, s, sizeof s);
        printf("[net] DHCP offer %s\n", s);
        N.dhcp = D_REQUEST;
        N.sent_ms = 0;
    } else if (((type == 5) && (N.dhcp == D_REQUEST))) { // ACK
        N.ip = rd32((b + 16));
        N.mask = mask;
        N.gw = gw;
        N.dns = dns;
        N.lease_s = ((lease ? lease : 3600u));
        N.dhcp = D_BOUND;
        N.bound_ms = to_ms_since_boot(get_absolute_time());
        char g[20];
        ip_str(N.ip, s, sizeof s);
        ip_str(N.gw, g, sizeof g);
        printf("[net] DHCP bound: %s mask %08lX gw %s lease %lu s\n", s,
               (unsigned long)N.mask, g, (unsigned long)N.lease_s);
    } else if (((type == 6) && (N.dhcp == D_REQUEST))) { // NAK: 初めから
        printf("[net] DHCP NAK\n");
        dhcp_start();
    }
}

// ---- 受け取り ----
void netstack_input(const uint8_t *f, unsigned len) {
    const uint16_t type = rd16((f + 12));
    if ((type == ETH_ARP)) {
        arp_rx(f, len);
        return;
    }
    if (((type != ETH_IP) || (len < 34u)))
        return;
    const uint8_t *ip = ((f + 14));
    if (((ip[0] >> 4) != 4u))
        return;
    const unsigned ihl = (((ip[0] & 15u) * 4u)), ip_len = rd16((ip + 2));
    if ((((ihl < 20u) || (ip_len < ihl)) || ((14u + ip_len) > len)))
        return;
    if ((rd16((ip + 6)) & 0x3FFFu))
        return; // 分割されたものは扱わない
    const uint32_t dst = rd32((ip + 16));
    if ((((ip[9] == 1) && N.ip) && (dst == N.ip))) {
        icmp_rx(f, len, ip, ihl, ip_len);
        return;
    }
    if (((ip[9] == 17) && (ip_len >= (ihl + 8u)))) {
        const uint8_t *u = ((ip + ihl));
        if (((rd16((u + 2)) == 68u) && (rd16(u) == 67u)))
            dhcp_rx((u + 8), ((ip_len - ihl) - 8u));
    }
}

void netstack_link(bool up) {
    N.link = up;
    if (up)
        dhcp_start();
    else {
        N.ip = 0;
        N.dhcp = D_IDLE;
    }
}

void netstack_tick(void) {
    if (((!N.link) || (!link_up())))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((N.dhcp == D_BOUND)) { // リースの半分で取り直す（簡単に: 初めから）
        if (((now - N.bound_ms) > (N.lease_s * 500u)))
            dhcp_start();
        return;
    }
    if ((((N.dhcp == D_DISCOVER) || (N.dhcp == D_REQUEST)) &&
         ((!N.sent_ms) || ((now - N.sent_ms) > DHCP_RETRY_MS)))) {
        if ((N.sent_ms && (N.dhcp == D_REQUEST)))
            N.dhcp = D_DISCOVER; // REQUEST に返事が無い: DISCOVER からやり直す
        dhcp_send(((N.dhcp == D_DISCOVER) ? 1 : 3));
    }
}

void netstack_describe(char *buf, unsigned n) {
    char s[20], g[20];
    if ((N.dhcp == D_BOUND)) {
        unsigned bits = 0;
        for (uint32_t m = N.mask; (m & 0x80000000u); (m <<= 1))
            bits++;
        ip_str(N.ip, s, sizeof s);
        ip_str(N.gw, g, sizeof g);
        snprintf(buf, n, "%s/%u gw %s, ping %lu", s, bits, g,
                 (unsigned long)N.pings);
    } else
        snprintf(buf, n, "DHCP: %s",
                 ((N.dhcp == D_DISCOVER)
                      ? "discovering"
                      : ((N.dhcp == D_REQUEST) ? "requesting" : "idle")));
}

void netstack_ntp_describe(char *buf, unsigned n) {
    snprintf(buf, n, "NTP: not available (built without lwIP)");
}
bool netstack_ntp_sync(void) {
    return false;
}
