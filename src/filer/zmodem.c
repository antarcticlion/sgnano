// ZMODEM の送受信（2026-10-16）。説明は zmodem.h。フラッシュ（実機では FB を隠して、開始後の長い仕事から呼ぶ）。
// 決まりは Chuck Forsberg の ZMODEM（1988）と lrzsz の振る舞いに合わせた:
// - 見出し（header）: 16 進（ZHEX、CRC16）・2 進（ZBIN、CRC16）・2 進（ZBIN32、CRC32）。送るときは 16 進は制御のもの、データの頭は 2 進
// - データのパケット（subpacket）: ZDLE で逃がした中身 + ZDLE + 終わりの種類（ZCRCE/G/Q/W） + CRC
// - 受け取る側は ZRINIT で受け場の大きさ（rx_buf）を知らせる。送り手はその数ごとに ZCRCW で止まって ZACK を待つので、
//   ハードのフロー制御が無い UART でも受け場があふれない
// - 誤り（CRC・時間切れ・位置のずれ）は ZRPOS（受け取れた位置から送り直して）で直す
#include "zmodem.h"
#include <stdio.h>
#include <string.h>

#define ZPAD '*'
#define ZDLE 0x18
#define ZDLEE (ZDLE ^ 0x40)
#define ZBIN 'A'
#define ZHEX 'B'
#define ZBIN32 'C'

enum {
    ZRQINIT,
    ZRINIT,
    ZSINIT,
    ZACK,
    ZFILE,
    ZSKIP,
    ZNAK,
    ZABORT,
    ZFIN,
    ZRPOS,
    ZDATA,
    ZEOF,
    ZFERR,
    ZCRC,
    ZCHALLENGE,
    ZCOMPL,
    ZCAN,
    ZFREECNT,
    ZCOMMAND,
    ZSTDERR
};
#define ZCRCE 'h'
#define ZCRCG 'i'
#define ZCRCQ 'j'
#define ZCRCW 'k'
#define ZRUB0 'l'
#define ZRUB1 'm'
#define CANFDX 0x01
#define CANOVIO 0x02
#define CANFC32 0x20
#define ZCBIN 1

// 内部の結果（読み取り）
#define R_TIMEOUT (-1)
#define R_CANCEL (-2)
#define R_ERROR (-3)  // CRC・形の誤り
#define R_ABORT (-4)  // 相手が CAN を 5 つ送った
#define GOT_END 0x100 // zdl_read: ZDLE + 終わりの種類（下位 8 ビットが種類）

#define SUB_MAX 1024u // 送るパケットの大きさ（lrzsz の上限と同じ）
#define RX_SUB_MAX                                                             \
    2048u // 受け取るパケットの上限（lrzsz は 1024 まで。余裕を見る）
#define HDR_TIMEOUT_MS 10000u
#define ACK_TIMEOUT_MS 3000u // 送りの途中の ZACK
#define BYTE_TIMEOUT_MS 5000u

typedef struct {
    const zm_io_t *io;
    int cancount;   // 続けて来た CAN（ZDLE）の数
    bool crc32;     // いまのデータが CRC32 か（ZDATA の見出しの形に合わせる）
    bool tx32;      // 送るときに CRC32 を使う（相手が CANFC32）
    uint8_t hdr[4]; // 受け取った見出しの 4 バイト
    uint8_t buf[RX_SUB_MAX];
} zm_t;

// ---- CRC ----
static uint16_t crc16_upd(uint16_t crc, uint8_t c) {
    crc ^= (((uint16_t)c << 8));
    for (int i = 0; (i < 8); (i++))
        crc = (((crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                : (uint16_t)(crc << 1)));
    return crc;
}
static uint32_t crc32_upd(uint32_t crc, uint8_t c) {
    crc ^= c;
    for (int i = 0; (i < 8); (i++))
        crc = (((crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1)));
    return crc;
}

// ---- 送る ----
static void out(zm_t *z, const uint8_t *p, unsigned n) {
    z->io->put(z->io->u, p, n);
}
static void out1(zm_t *z, uint8_t c) {
    out(z, (&c), 1);
}

// 逃がす: ZDLE・XON / XOFF・DLE（上位ビットつきも）・CR（telnet が CR の後を変えることがあるので、いつも逃がす）
static bool must_escape(uint8_t c) {
    switch (c) {
    case ZDLE:
    case 0x10:
    case 0x90:
    case 0x11:
    case 0x91:
    case 0x13:
    case 0x93:
    case 0x0D:
    case 0x8D:
        return true;
    default:
        return false;
    }
}
static void out_esc(zm_t *z, uint8_t c) {
    if (must_escape(c)) {
        const uint8_t e[2] = {ZDLE, (uint8_t)(c ^ 0x40)};
        out(z, e, 2);
    } else if ((c == 0x7F)) {
        const uint8_t e[2] = {ZDLE, ZRUB0};
        out(z, e, 2);
    } else if ((c == 0xFF)) {
        const uint8_t e[2] = {ZDLE, ZRUB1};
        out(z, e, 2);
    } else
        out1(z, c);
}
// 中身を逃がして送る（1 バイトずつ put を呼ばないよう、溜めてから）
static void out_esc_n(zm_t *z, const uint8_t *p, unsigned n) {
    uint8_t tmp[256];
    unsigned k = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        const uint8_t c = p[i];
        if (((k + 2u) > sizeof tmp)) {
            out(z, tmp, k);
            k = 0;
        }
        if (must_escape(c)) {
            tmp[(k++)] = ZDLE;
            tmp[(k++)] = (uint8_t)(c ^ 0x40);
        } else if ((c == 0x7F)) {
            tmp[(k++)] = ZDLE;
            tmp[(k++)] = ZRUB0;
        } else if ((c == 0xFF)) {
            tmp[(k++)] = ZDLE;
            tmp[(k++)] = ZRUB1;
        } else
            tmp[(k++)] = c;
    }
    if (k)
        out(z, tmp, k);
}

static void pos_hdr(uint8_t h[4], uint32_t pos) {
    h[0] = (uint8_t)pos;
    h[1] = (uint8_t)(pos >> 8);
    h[2] = (uint8_t)(pos >> 16);
    h[3] = (uint8_t)(pos >> 24);
}
static uint32_t hdr_pos(const uint8_t h[4]) {
    return (
        ((((uint32_t)h[0] | ((uint32_t)h[1] << 8)) | ((uint32_t)h[2] << 16)) |
         ((uint32_t)h[3] << 24)));
}

static void send_hex_hdr(zm_t *z, int type, const uint8_t h[4]) {
    static const char hx[] = "0123456789abcdef";
    char s[32];
    unsigned k = 0;
    s[(k++)] = ZPAD;
    s[(k++)] = ZPAD;
    s[(k++)] = ZDLE;
    s[(k++)] = ZHEX;
    uint16_t crc = 0;
    const uint8_t b[5] = {(uint8_t)type, h[0], h[1], h[2], h[3]};
    for (int i = 0; (i < 5); (i++)) {
        s[(k++)] = hx[(b[i] >> 4)];
        s[(k++)] = hx[(b[i] & 15)];
        crc = crc16_upd(crc, b[i]);
    }
    s[(k++)] = hx[((crc >> 12) & 15)];
    s[(k++)] = hx[((crc >> 8) & 15)];
    s[(k++)] = hx[((crc >> 4) & 15)];
    s[(k++)] = hx[(crc & 15)];
    s[(k++)] = 0x0D;
    s[(k++)] = (char)0x8A;
    if (((type != ZFIN) && (type != ZACK)))
        s[(k++)] = 0x11; // XON（lrzsz と同じ）
    out(z, (const uint8_t *)s, k);
}

static void send_bin_hdr(zm_t *z, int type, const uint8_t h[4]) {
    const uint8_t pre[3] = {ZPAD, ZDLE, (uint8_t)(z->tx32 ? ZBIN32 : ZBIN)};
    out(z, pre, 3);
    const uint8_t b[5] = {(uint8_t)type, h[0], h[1], h[2], h[3]};
    if (z->tx32) {
        uint32_t crc = 0xFFFFFFFFu;
        for (int i = 0; (i < 5); (i++)) {
            out_esc(z, b[i]);
            crc = crc32_upd(crc, b[i]);
        }
        crc = (~crc);
        for (int i = 0; (i < 4); (i++)) {
            out_esc(z, (uint8_t)crc);
            crc >>= 8;
        }
    } else {
        uint16_t crc = 0;
        for (int i = 0; (i < 5); (i++)) {
            out_esc(z, b[i]);
            crc = crc16_upd(crc, b[i]);
        }
        out_esc(z, (uint8_t)(crc >> 8));
        out_esc(z, (uint8_t)crc);
    }
}

static void send_data(zm_t *z, const uint8_t *p, unsigned n, uint8_t end) {
    out_esc_n(z, p, n);
    const uint8_t e[2] = {ZDLE, end};
    out(z, e, 2);
    if (z->tx32) {
        uint32_t crc = 0xFFFFFFFFu;
        for (unsigned i = 0; (i < n); (i++))
            crc = crc32_upd(crc, p[i]);
        crc = (~crc32_upd(crc, end));
        for (int i = 0; (i < 4); (i++)) {
            out_esc(z, (uint8_t)crc);
            crc >>= 8;
        }
    } else {
        uint16_t crc = 0;
        for (unsigned i = 0; (i < n); (i++))
            crc = crc16_upd(crc, p[i]);
        crc = crc16_upd(crc, end);
        out_esc(z, (uint8_t)(crc >> 8));
        out_esc(z, (uint8_t)crc);
    }
    if ((end == ZCRCW))
        out1(z, 0x11); // XON（lrzsz と同じ）
}

static void send_cancel(zm_t *z) {
    static const uint8_t c[18] = {0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
                                  0x18, 0x18, 0x18, 0x18, 8,    8,
                                  8,    8,    8,    8,    8,    8};
    out(z, c, sizeof c);
    z->io->flush(z->io->u);
}

// ---- 受け取る ----
static int rd(zm_t *z, unsigned ms) {
    const int c = z->io->getc(z->io->u, ms);
    return (
        ((c == ZM_TIMEOUT) ? R_TIMEOUT : ((c == ZM_CANCEL) ? R_CANCEL : c)));
}
// XON / XOFF を捨てて 1 バイト
static int rd_noxon(zm_t *z, unsigned ms) {
    for (;;) {
        const int c = rd(z, ms);
        if ((c < 0))
            return c;
        const int b = ((c & 0x7F));
        if (((b == 0x11) || (b == 0x13)))
            continue;
        return c;
    }
}
// 逃がしを戻した 1 バイト（ZDLE + 終わりの種類なら GOT_END | 種類）
static int zdl_read(zm_t *z) {
    int c = rd(z, BYTE_TIMEOUT_MS);
    if ((c < 0))
        return c;
    if ((c != ZDLE)) {
        if ((((c & 0x7F) == 0x11) || ((c & 0x7F) == 0x13)))
            return zdl_read(z); // XON / XOFF は飛ばす
        return c;
    }
    int n = 1;
    for (;;) {
        c = rd(z, BYTE_TIMEOUT_MS);
        if ((c < 0))
            return c;
        if ((c == ZDLE)) {
            if (((++n) >= 5))
                return R_ABORT;
            continue;
        } // CAN を続けて 5 つ = やめる
        if ((((c & 0x7F) == 0x11) || ((c & 0x7F) == 0x13)))
            continue;
        break;
    }
    switch (c) {
    case ZCRCE:
    case ZCRCG:
    case ZCRCQ:
    case ZCRCW:
        return ((GOT_END | c));
    case ZRUB0:
        return 0x7F;
    case ZRUB1:
        return 0xFF;
    default:
        if (((c & 0x60) == 0x40))
            return ((c ^ 0x40));
        return R_ERROR;
    }
}

static int hexval(int c) {
    c &= 0x7F;
    if (((c >= '0') && (c <= '9')))
        return ((c - '0'));
    if (((c >= 'a') && (c <= 'f')))
        return (((c - 'a') + 10));
    if (((c >= 'A') && (c <= 'F')))
        return (((c - 'A') + 10));
    return -1;
}

// 見出しを 1 つ受け取る: 種類（0..）か R_*。ms のあいだ ZPAD が来なければ R_TIMEOUT
static int recv_hdr(zm_t *z, unsigned ms) {
    int cans = 0;
    for (;;) {
        int c = rd(z, ms);
        if ((c < 0))
            return c;
        if ((c == ZDLE)) {
            if (((++cans) >= 5))
                return R_ABORT;
            continue;
        } // 見出しの外の CAN
        cans = 0;
        if (((c & 0x7F) != ZPAD))
            continue;
        // ZPAD のあとに ZPAD がいくつか、ZDLE、形
        do {
            c = rd(z, BYTE_TIMEOUT_MS);
        } while (((c >= 0) && ((c & 0x7F) == ZPAD)));
        if ((c < 0))
            return c;
        if ((c != ZDLE))
            continue;
        c = rd(z, BYTE_TIMEOUT_MS);
        if ((c < 0))
            return c;
        uint8_t b[5];
        if ((c == ZHEX)) {
            uint8_t v[7];
            for (int i = 0; (i < 7); (i++)) {
                const int h1 = rd_noxon(z, BYTE_TIMEOUT_MS);
                if ((h1 < 0))
                    return h1;
                const int h2 = rd_noxon(z, BYTE_TIMEOUT_MS);
                if ((h2 < 0))
                    return h2;
                const int a = hexval(h1), bb = hexval(h2);
                if (((a < 0) || (bb < 0)))
                    return R_ERROR;
                v[i] = (uint8_t)((a << 4) | bb);
            }
            uint16_t crc = 0;
            for (int i = 0; (i < 5); (i++))
                crc = crc16_upd(crc, v[i]);
            if ((crc != (uint16_t)((v[5] << 8) | v[6])))
                return R_ERROR;
            // CR LF（と XON）は読み捨てる。来なくても構わない（次の見出しは ZPAD を探す）
            memcpy(b, v, 5);
            z->crc32 = false;
        } else if (((c == ZBIN) || (c == ZBIN32))) {
            const bool c32 = ((c == ZBIN32));
            for (int i = 0; (i < 5); (i++)) {
                const int d = zdl_read(z);
                if (((d < 0) || (d > 0xFF)))
                    return (((d < 0) ? d : R_ERROR));
                b[i] = (uint8_t)d;
            }
            if (c32) {
                uint32_t crc = 0xFFFFFFFFu, got = 0;
                for (int i = 0; (i < 5); (i++))
                    crc = crc32_upd(crc, b[i]);
                for (int i = 0; (i < 4); (i++)) {
                    const int d = zdl_read(z);
                    if (((d < 0) || (d > 0xFF)))
                        return (((d < 0) ? d : R_ERROR));
                    got |= (((uint32_t)d << (8 * i)));
                }
                if (((~crc) != got))
                    return R_ERROR;
            } else {
                uint16_t crc = 0;
                for (int i = 0; (i < 5); (i++))
                    crc = crc16_upd(crc, b[i]);
                const int d1 = zdl_read(z), d2 = zdl_read(z);
                if (((((d1 < 0) || (d1 > 0xFF)) || (d2 < 0)) || (d2 > 0xFF)))
                    return R_ERROR;
                if ((crc != (uint16_t)((d1 << 8) | d2)))
                    return R_ERROR;
            }
            z->crc32 = c32;
        } else
            continue;
        memcpy(z->hdr, (b + 1), 4);
        return b[0];
    }
}

// データのパケットを 1 つ受け取る: 終わりの種類（ZCRCE など）か R_*。*len に中身の長さ
static int recv_data(zm_t *z, uint8_t *buf, unsigned max, unsigned *len) {
    unsigned n = 0;
    uint32_t c32 = 0xFFFFFFFFu;
    uint16_t c16 = 0;
    for (;;) {
        const int c = zdl_read(z);
        if ((c < 0))
            return c;
        if ((c & GOT_END)) {
            const uint8_t end = (uint8_t)c;
            if (z->crc32) {
                c32 = crc32_upd(c32, end);
                uint32_t got = 0;
                for (int i = 0; (i < 4); (i++)) {
                    const int d = zdl_read(z);
                    if (((d < 0) || (d > 0xFF)))
                        return (((d < 0) ? d : R_ERROR));
                    got |= (((uint32_t)d << (8 * i)));
                }
                if (((~c32) != got))
                    return R_ERROR;
            } else {
                c16 = crc16_upd(c16, end);
                const int d1 = zdl_read(z), d2 = zdl_read(z);
                if (((((d1 < 0) || (d1 > 0xFF)) || (d2 < 0)) || (d2 > 0xFF)))
                    return R_ERROR;
                if ((c16 != (uint16_t)((d1 << 8) | d2)))
                    return R_ERROR;
            }
            *len = n;
            return end;
        }
        if ((n >= max))
            return R_ERROR;
        buf[(n++)] = (uint8_t)c;
        if (z->crc32)
            c32 = crc32_upd(c32, (uint8_t)c);
        else
            c16 = crc16_upd(c16, (uint8_t)c);
    }
}

static void send_pos(zm_t *z, int type, uint32_t pos) {
    uint8_t h[4];
    pos_hdr(h, pos);
    send_hex_hdr(z, type, h);
    z->io->flush(z->io->u);
}

static void send_rinit(zm_t *z) {
    uint8_t h[4] = {(uint8_t)z->io->rx_buf, (uint8_t)(z->io->rx_buf >> 8), 0,
                    (((CANFDX | CANOVIO) | CANFC32))};
    send_hex_hdr(z, ZRINIT, h);
    z->io->flush(z->io->u);
}

static unsigned long parse_ul(const char **s, int base) {
    unsigned long v = 0;
    while (((*(*s)) == ' '))
        (*s)++;
    for (;;) {
        const char c = (*(*s));
        const int d = ((((c >= '0') && (c <= '9')) ? (c - '0') : -1));
        if (((d < 0) || (d >= base)))
            break;
        v = (((v * (unsigned long)base) + (unsigned long)d));
        (*s)++;
    }
    return v;
}

unsigned zm_work_size(void) {
    return (unsigned)sizeof(zm_t);
}

// ---- 受け取る（2026-10-17 に見出しの種類ごとの関数に分けた）----
// 各関数は RX_GO（続ける）か、終わりの値（受け取ったファイルの数、失敗は -1）を返す
#define RX_GO INT32_MIN
typedef struct {
    zm_t *z;
    int files;
    bool open; // ファイルを受け取っている
    uint32_t rxpos, size;
    char name[256];
    char *msg;
    unsigned msgn;
} rx_t;

static int rx_end(rx_t *r) {
    return ((r->files ? r->files : -1));
} // 途中で終わる: 受け取り終えた分があればその数
static int rx_fail(rx_t *r, bool cancel, const char *text) {
    if (cancel)
        send_cancel(r->z);
    snprintf(r->msg, r->msgn, "%s", text);
    return rx_end(r);
}
static void send_nak(zm_t *z) {
    send_hex_hdr(z, ZNAK, (const uint8_t[4]){0});
    z->io->flush(z->io->u);
}

static int rx_zfile(rx_t *r) {
    zm_t *z = r->z;
    unsigned len;
    const int e = recv_data(z, z->buf, (sizeof z->buf - 1u), (&len));
    if ((e < 0)) {
        send_nak(z);
        return RX_GO;
    }
    z->buf[len] = 0;
    snprintf(r->name, sizeof r->name, "%.255s", (const char *)z->buf);
    const char *s =
        ((((const char *)z->buf + strlen((const char *)z->buf)) + 1));
    r->size = 0;
    uint32_t mtime = 0;
    if (((unsigned)(s - (const char *)z->buf) <
         len)) { // "大きさ 日時(8 進) モード ..."
        r->size = (uint32_t)parse_ul((&s), 10);
        mtime = (uint32_t)parse_ul((&s), 8);
    }
    const char *why = NULL;
    const int k = z->io->rx_open(z->io->u, r->name, r->size, mtime, (&why));
    if ((k < 0)) {
        char m[300];
        snprintf(m, sizeof m, "%s: %s", r->name, (why ? why : "refused"));
        return rx_fail(r, true, m);
    }
    if ((k > 0)) {
        send_pos(z, ZSKIP, 0);
        return RX_GO;
    }
    r->open = true;
    r->rxpos = 0;
    send_pos(z, ZRPOS, 0);
    return RX_GO;
}

static int rx_zdata(rx_t *r) {
    zm_t *z = r->z;
    if ((!r->open)) {
        send_rinit(z);
        return RX_GO;
    }
    if ((hdr_pos(z->hdr) != r->rxpos)) {
        send_pos(z, ZRPOS, r->rxpos);
        return RX_GO;
    } // 位置がずれた: こちらの位置から
    for (;;) {
        unsigned len;
        const int e = recv_data(z, z->buf, sizeof z->buf, (&len));
        if ((e == R_CANCEL))
            return rx_fail(r, true, "stopped");
        if ((e == R_ABORT))
            return rx_fail(r, false, "the sender cancelled");
        if ((e < 0)) {
            send_pos(z, ZRPOS, r->rxpos);
            return RX_GO;
        } // 崩れた: ここから送り直してもらう（次の見出しまで読み捨てる）
        if (len) {
            char m[300];
            if ((r->size && ((r->rxpos + len) > r->size))) {
                snprintf(m, sizeof m, "%s: more data than its size", r->name);
                return rx_fail(r, true, m);
            }
            if ((!z->io->rx_data(z->io->u, r->rxpos, z->buf, len))) {
                snprintf(m, sizeof m, "%s: could not keep the data", r->name);
                return rx_fail(r, true, m);
            }
            r->rxpos += len;
            if (z->io->progress)
                z->io->progress(z->io->u, r->rxpos, r->size);
        }
        if ((e == ZCRCW)) {
            send_pos(z, ZACK, r->rxpos);
            return RX_GO;
        }
        if ((e == ZCRCQ)) {
            send_pos(z, ZACK, r->rxpos);
            continue;
        }
        if ((e == ZCRCE))
            return RX_GO;
        // ZCRCG: 続く
    }
}

static int rx_zeof(rx_t *r) {
    zm_t *z = r->z;
    if ((!r->open)) {
        send_rinit(z);
        return RX_GO;
    }
    if ((hdr_pos(z->hdr) != r->rxpos))
        return RX_GO; // まだ届いていない分がある（相手が ZRPOS に応じて送り直す）
    const char *why = NULL;
    if ((!z->io->rx_close(z->io->u, r->rxpos, (&why)))) {
        char m[300];
        snprintf(m, sizeof m, "%s: %s", r->name,
                 (why ? why : "could not write"));
        return rx_fail(r, true, m);
    }
    r->open = false;
    r->files++;
    send_rinit(z);
    return RX_GO;
}

static int rx_zfin(rx_t *r) {
    send_pos(r->z, ZFIN, 0);
    for (int i = 0; (i < 2); (i++))
        if ((rd(r->z, 500) < 0))
            break; // 相手は "OO" を送って終わる。来なくてもよい
    if ((r->files == 1))
        snprintf(r->msg, r->msgn, "received %s (%lu bytes)", r->name,
                 (unsigned long)r->rxpos);
    else
        snprintf(r->msg, r->msgn, "received %d files", r->files);
    return r->files;
}

static int rx_header(rx_t *r, int t) {
    zm_t *z = r->z;
    switch (t) {
    case ZRQINIT:
        send_rinit(z);
        return RX_GO;
    case ZSINIT: { // 相手の「止める合図」の文字列: 受け取って捨てる
        unsigned len;
        if ((recv_data(z, z->buf, sizeof z->buf, (&len)) < 0))
            send_nak(z);
        else
            send_pos(z, ZACK, 1);
        return RX_GO;
    }
    case ZFILE:
        return rx_zfile(r);
    case ZDATA:
        return rx_zdata(r);
    case ZEOF:
        return rx_zeof(r);
    case ZFIN:
        return rx_zfin(r);
    case ZCAN:
    case ZABORT:
        send_pos(z, ZFIN, 0);
        return rx_fail(r, false, "the sender aborted");
    case ZFREECNT:
        send_pos(z, ZACK, 0x7FFFFFFFu);
        return RX_GO;
    case ZCOMMAND:
        send_pos(z, ZCOMPL, 0);
        return RX_GO; // 相手の命令は走らせない
    default:
        return RX_GO;
    }
}

int zm_receive(const zm_io_t *io, void *work, char *msg, unsigned msgn) {
    zm_t *z = work;
    memset(z, 0, (sizeof *z - sizeof z->buf));
    z->io = io;
    rx_t r = {.z = z, .msg = msg, .msgn = msgn};
    int tries = 0;
    send_rinit(z);
    for (;;) {
        const int t = recv_hdr(z, (r.open ? HDR_TIMEOUT_MS : 3000u));
        if ((t == R_CANCEL))
            return rx_fail((&r), true, "stopped");
        if ((t == R_ABORT))
            return rx_fail((&r), false, "the sender cancelled");
        if (((t == R_TIMEOUT) || (t == R_ERROR))) {
            // 送り手を待っている（初めの ZRINIT）・途中で崩れた: もう一度知らせる
            if (((++tries) > (r.open ? 10 : 40))) {
                char m[300];
                if (r.open)
                    snprintf(m, sizeof m, "timed out while receiving %s",
                             r.name);
                else
                    snprintf(m, sizeof m, "no sender (run sz on the PC)");
                return rx_fail((&r), true, m);
            }
            if (r.open)
                send_pos(z, ZRPOS, r.rxpos);
            else
                send_rinit(z);
            continue;
        }
        tries = 0;
        const int k = rx_header((&r), t);
        if ((k != RX_GO))
            return k;
    }
}

// ---- 送る（2026-10-17 に段ごとの関数に分けた）----
// 送っている途中に相手から知らせが来たか（ZRPOS で送り直し、それ以外は無視）。送り直す位置を返す（無ければ -1、止められたら -2）
static int64_t check_back(zm_t *z) {
    int64_t back = -1;
    while (z->io->rx_ready(z->io->u)) {
        // 返事の後ろには改行と XON が付く。見出しの始まりと取り違えて待つと、
        // 返事のたびに 100ms 止まった（2026-12-20）。見出しは "**" で始まるので
        // 1 字目は捨ててよい
        const int c = rd(z, 0);
        if ((c == R_CANCEL))
            return -2;
        if (((c != ZPAD) && (c != ZDLE)))
            continue;
        const int t = recv_hdr(z, 100);
        if ((t == ZRPOS))
            back = hdr_pos(z->hdr);
        else if (((((t == R_ABORT) || (t == R_CANCEL)) || (t == ZCAN)) ||
                  (t == ZABORT)))
            return -2;
        else if ((t < 0))
            break;
    }
    return back;
}

typedef struct {
    zm_t *z;
    const char *name;
    uint32_t size, mtime, pos;
    unsigned
        rbuf; // 相手の受け場（この数ごとに ZCRCW で止まって ZACK を待つ。0 = 待たない）
    // 誤りの数（tries）は、前の誤りより先へ進めたら数え直す。送り直し始めた位置への ZRPOS がすぐにまた来たら（受け手が
    // 送り直しを待つ間に出した分）、送り直しの最初の 4KB のうちは無視する
    int tries;
    uint32_t last_rpos, restart_at,
        acked; // acked: 相手の ZACK で確かめた最後の位置
    char *msg;
    unsigned msgn;
} tx_t;
enum { TX_OK, TX_RESTART, TX_FAIL, TX_SKIP };

// 相手が止めた・こちらが止めた: 文を書いて TX_FAIL。そうでなければ TX_OK
static int tx_stopped(tx_t *x, int t) {
    if ((t == R_CANCEL)) {
        send_cancel(x->z);
        snprintf(x->msg, x->msgn, "stopped");
        return TX_FAIL;
    }
    if ((((t == R_ABORT) || (t == ZCAN)) || (t == ZABORT))) {
        snprintf(x->msg, x->msgn, "the receiver cancelled");
        return TX_FAIL;
    }
    return TX_OK;
}
static int tx_errors(tx_t *x) {
    send_cancel(x->z);
    snprintf(x->msg, x->msgn, "too many errors while sending %s", x->name);
    return TX_FAIL;
}
// ZRPOS(p) を受けた: p から送り直す。先へ進めたなら誤りを数え直す。多すぎれば TX_FAIL
static int tx_rewind(tx_t *x, uint32_t p) {
    if (((x->last_rpos == UINT32_MAX) || (p > x->last_rpos)))
        x->tries = 0;
    x->last_rpos = ((x->restart_at = p));
    x->acked = p; // 相手はここまで受け取れている
    x->pos = p;
    return ((((++x->tries) > 20) ? tx_errors(x) : TX_RESTART));
}

// 相手（rz）を起こす: "rz\r" と ZRQINIT。ZRINIT が来るまで繰り返す
static int tx_wake(tx_t *x) {
    zm_t *z = x->z;
    static const uint8_t zero[4] = {0};
    int t = R_TIMEOUT;
    for (int i = 0; (i < 20); (i++)) {
        if ((i == 0)) {
            const uint8_t s[3] = {'r', 'z', '\r'};
            out(z, s, 3);
        }
        send_hex_hdr(z, ZRQINIT, zero);
        z->io->flush(z->io->u);
        t = recv_hdr(z, 3000);
        if (((t == R_CANCEL) || (t == R_ABORT)))
            break;
        if ((t == ZCHALLENGE)) {
            send_hex_hdr(z, ZACK, z->hdr);
            z->io->flush(z->io->u);
            i--;
            continue;
        }
        if ((t == ZRINIT))
            break;
    }
    if ((t == R_CANCEL))
        return tx_stopped(x, t);
    if ((t != ZRINIT)) {
        send_cancel(z);
        snprintf(x->msg, x->msgn,
                 ((t == R_ABORT) ? "the receiver cancelled"
                                 : "no receiver (run rz on the PC)"));
        return TX_FAIL;
    }
    x->rbuf = (((unsigned)z->hdr[0] | ((unsigned)z->hdr[1] << 8)));
    if (((x->rbuf < 32u) || (x->rbuf > 8192u)))
        x->rbuf =
            8192u; // 0（長さを知らせない）や範囲外は lrzsz の sz と同じく 8KB で区切る
    z->tx32 = (((z->hdr[3] & CANFC32) != 0));
    x->acked = x->pos;
    return TX_OK;
}

// ZFILE: 名前と "大きさ 日時(8 進) モード 通し番号 残りの数 残りのバイト"。ZRPOS で始める位置が決まる
static int tx_zfile(tx_t *x) {
    zm_t *z = x->z;
    for (int tries = 0;; (tries++)) {
        if ((tries > 10)) {
            send_cancel(z);
            snprintf(x->msg, x->msgn, "the receiver did not take %s", x->name);
            return TX_FAIL;
        }
        const uint8_t h[4] = {0, 0, 0, ZCBIN}; // ZF0 = ZCBIN（そのまま写す）
        send_bin_hdr(z, ZFILE, h);
        char info[300];
        const int nl = snprintf(info, sizeof info, "%s", x->name);
        const int il =
            snprintf(((info + nl) + 1), ((sizeof info - (unsigned)nl) - 1u),
                     "%lu %lo 100644 0 1 %lu", (unsigned long)x->size,
                     (unsigned long)x->mtime, (unsigned long)x->size);
        send_data(z, (const uint8_t *)info, (unsigned)(((nl + 1) + il) + 1),
                  ZCRCW);
        z->io->flush(z->io->u);
        const int t = recv_hdr(z, HDR_TIMEOUT_MS);
        if ((tx_stopped(x, t) == TX_FAIL))
            return TX_FAIL;
        if ((t == ZSKIP)) {
            snprintf(x->msg, x->msgn, "the receiver skipped %s", x->name);
            return TX_SKIP;
        }
        if ((t == ZRPOS)) {
            x->pos = ((x->acked = hdr_pos(z->hdr)));
            return TX_OK;
        }
    }
}

// データ: ZDATA(pos) のあとに 1KB ずつ。相手の受け場（rbuf）ごとに ZCRCW で止まって ZACK を待つ。終わりまで送れたら TX_OK
static int tx_stream(tx_t *x) {
    zm_t *z = x->z;
    if ((x->pos > x->size))
        x->pos = x->size;
    uint8_t h[4];
    pos_hdr(h, x->pos);
    send_bin_hdr(z, ZDATA, h);
    if ((x->pos >= x->size))
        send_data(
            z, z->buf, 0,
            ZCRCE); // 送る中身が無い（空のファイル・終わりからの送り直し）: 空のパケットで見出しを閉じる
    uint32_t since_ack = 0;
    while ((x->pos < x->size)) {
        unsigned n =
            ((((x->size - x->pos) < SUB_MAX) ? (x->size - x->pos) : SUB_MAX));
        if ((x->rbuf && (n > x->rbuf)))
            n = x->rbuf;
        const int got = z->io->tx_read(z->io->u, x->pos, z->buf, n);
        if ((got != (int)n)) {
            send_cancel(z);
            snprintf(x->msg, x->msgn, "could not read %s", x->name);
            return TX_FAIL;
        }
        x->pos += n;
        since_ack += n;
        uint8_t end = ZCRCG;
        if ((x->pos >= x->size))
            end = ZCRCE;
        else if ((x->rbuf && ((since_ack + SUB_MAX) > x->rbuf)))
            end = ZCRCW;
        send_data(z, z->buf, n, end);
        if (z->io->progress)
            z->io->progress(z->io->u, x->pos, x->size);
        if ((end == ZCRCW)) { // ZACK を待つ
            z->io->flush(z->io->u);
            since_ack = 0;
            // 線で字が落ちると、相手は続きを、こちらは返事を待ち合う
            const int t = recv_hdr(z, ACK_TIMEOUT_MS);
            if ((tx_stopped(x, t) == TX_FAIL))
                return TX_FAIL;
            if ((t == ZRPOS))
                return tx_rewind(x, hdr_pos(z->hdr));
            if ((t == ZACK))
                x->acked = hdr_pos(z->hdr);
            if ((t != ZACK))
                return ((
                    ((++x->tries) > 10)
                        ? tx_errors(x)
                        : tx_rewind(
                              x,
                              x->acked))); // 返事が無い: 最後に確かめた位置から送り直す
            pos_hdr(h, x->pos);
            send_bin_hdr(z, ZDATA, h); // 受け手は ZCRCW のあと次の見出しを待つ
            continue;
        }
        const int64_t back = check_back(z);
        if ((back == -2)) {
            snprintf(x->msg, x->msgn, "the receiver cancelled");
            return TX_FAIL;
        }
        if ((back >= 0)) {
            // 送り直しの直後に届く同じ位置の ZRPOS は、受け手が待っている間に出した古い知らせのことがある。
            // ただし 1 小包より後に来た同じ位置の ZRPOS は、送り直した先頭がまた壊れた本物の知らせなので従う
            // （2026-10-28: 4KB まで無視していたため、先頭 2KB の誤りで ZACK 待ちのまま止まることがあった）
            if ((((uint32_t)back == x->last_rpos) &&
                 ((x->pos - x->restart_at) <= SUB_MAX)))
                continue;
            return tx_rewind(x, (uint32_t)back);
        }
    }
    return TX_OK;
}

// 終わり: ZEOF(size)。ZRINIT が来れば受け取り終わり（TX_OK）、ZRPOS なら送り直し（TX_RESTART）
static int tx_zeof(tx_t *x) {
    zm_t *z = x->z;
    uint8_t h[4];
    pos_hdr(h, x->size);
    send_bin_hdr(z, ZEOF, h);
    z->io->flush(z->io->u);
    const int t = recv_hdr(z, HDR_TIMEOUT_MS);
    if ((t == ZRINIT))
        return TX_OK;
    if ((t == ZRPOS))
        return tx_rewind(x, hdr_pos(z->hdr));
    if ((tx_stopped(x, t) == TX_FAIL))
        return TX_FAIL;
    if (((++x->tries) > 10))
        return tx_errors(x);
    // 返事が無い: 最後に ZACK で確かめた位置まで戻って送り直す。そこが終わりなら ZEOF をもう一度。
    // 終わりまで送ったつもりでも、最後の小包が届いていないことがある（2026-10-28。ZEOF だけ送り続けて止まった）
    x->pos = (((x->acked < x->size) ? x->acked : x->size));
    return TX_RESTART;
}

// ZFIN を送り、相手の ZFIN を待って "OO"
static void tx_zfin(zm_t *z) {
    static const uint8_t zero[4] = {0};
    for (int i = 0; (i < 5); (i++)) {
        send_hex_hdr(z, ZFIN, zero);
        z->io->flush(z->io->u);
        const int t = recv_hdr(z, 3000);
        if (((t == ZFIN) || (t < 0)))
            break;
    }
    const uint8_t oo[2] = {'O', 'O'};
    out(z, oo, 2);
    z->io->flush(z->io->u);
}

int zm_send(const zm_io_t *io, void *work, const char *name, uint32_t size,
            uint32_t mtime, char *msg, unsigned msgn) {
    zm_t *z = work;
    memset(z, 0, (sizeof *z - sizeof z->buf));
    z->io = io;
    tx_t x = {.z = z,
              .name = name,
              .size = size,
              .mtime = mtime,
              .last_rpos = UINT32_MAX,
              .msg = msg,
              .msgn = msgn};
    if ((tx_wake((&x)) != TX_OK))
        return -1;
    const int f = tx_zfile((&x));
    if ((f == TX_FAIL))
        return -1;
    if ((f == TX_OK)) {
        for (;;) {
            int k = tx_stream((&x));
            if ((k == TX_OK))
                k = tx_zeof((&x));
            if ((k == TX_OK))
                break;
            if ((k == TX_FAIL))
                return -1;
            // TX_RESTART: x.pos から送り直す
        }
        snprintf(msg, msgn, "sent %s (%lu bytes)", name, (unsigned long)size);
    }
    tx_zfin(z); // 受け取り終えたか、相手が飛ばした（ZSKIP）
    return 0;
}
