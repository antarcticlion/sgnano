// VGA の DDC（2026-10-09、2026-11-02 に新基板の配線に合わせてハード I2C1 へ）。
// ddc.h を参照。新基板は GP30 = SDA、GP31 = SCL（RP2350 の I2C1 と同じ）。
#include "video/ddc.h"
#include "board/board.h"

#include <stdio.h>
#include <string.h>
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"

#define DDC_I2C i2c1
#define DDC_SDA 30u
#define DDC_SCL 31u
#define DDC_5V_EN 32u
#define DDC_HZ 20000u // 内部の引き上げ（約 50kΩ）だけでも立ち上がるよう遅くする
#define EDID_ADDR 0x50u // EDID の EEPROM
#define SEG_ADDR 0x30u  // E-DDC のセグメントの指定（ブロック 2 以降）
#define WAIT_US 200000u // 1 ブロック 128 バイト（20kHz で約 60ms）の上限

static bool ok;

// ---- 配線の診断（2026-11-02）----
// ハード I2C1 は GP30 = SDA / GP31 = SCL で固定なので、逆配線（GP30 = SCL / GP31 = SDA）は
// ピンを GPIO で操作する素朴な I2C で試す。20kHz・オープンドレイン（High は入力＋引き上げ）。
typedef struct {
    unsigned sda, scl;
} bb_t;

static void bb_delay(void) {
    sleep_us(20);
}
static void bb_low(const bb_t *b, unsigned pin) {
    (void)b;
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
}
static void bb_release(unsigned pin) {
    gpio_set_dir(pin, GPIO_IN);
}
static bool bb_get(unsigned pin) {
    return gpio_get(pin);
}

static void bb_start(const bb_t *b) {
    bb_release(b->sda);
    bb_release(b->scl);
    bb_delay();
    bb_low(b, b->sda);
    bb_delay();
    bb_low(b, b->scl);
    bb_delay();
}
static void bb_stop(const bb_t *b) {
    bb_low(b, b->sda);
    bb_delay();
    bb_release(b->scl);
    bb_delay();
    bb_release(b->sda);
    bb_delay();
}
static void bb_restart(const bb_t *b) {
    bb_release(b->sda);
    bb_release(b->scl);
    bb_delay();
    bb_low(b, b->sda);
    bb_delay();
    bb_low(b, b->scl);
    bb_delay();
}
static bool bb_write(const bb_t *b, uint8_t v) { // true = ACK
    for (unsigned i = 0; (i < 8); (i++)) {
        if ((v & 0x80u))
            bb_release(b->sda);
        else
            bb_low(b, b->sda);
        bb_delay();
        bb_release(b->scl);
        bb_delay();
        bb_low(b, b->scl);
        bb_delay();
        v = (uint8_t)(v << 1);
    }
    bb_release(b->sda);
    bb_delay();
    bb_release(b->scl);
    bb_delay();
    const bool ack = (!bb_get(b->sda));
    bb_low(b, b->scl);
    bb_delay();
    return ack;
}
static uint8_t bb_read(const bb_t *b, bool ack) {
    uint8_t v = 0;
    bb_release(b->sda);
    for (unsigned i = 0; (i < 8); (i++)) {
        bb_delay();
        bb_release(b->scl);
        bb_delay();
        v = (uint8_t)((v << 1) | (bb_get(b->sda) ? 1u : 0u));
        bb_low(b, b->scl);
        bb_delay();
    }
    if (ack)
        bb_low(b, b->sda);
    else
        bb_release(b->sda);
    bb_delay();
    bb_release(b->scl);
    bb_delay();
    bb_low(b, b->scl);
    bb_delay();
    bb_release(b->sda);
    return v;
}

// 0x50 の EDID を 128 バイト読む。読めたら true（buf は 128 バイト）
static bool bb_read_edid(const bb_t *b, uint8_t *buf) {
    bb_start(b);
    if ((!bb_write(b, (uint8_t)(EDID_ADDR << 1)))) {
        bb_stop(b);
        return false;
    }
    if ((!bb_write(b, 0x00))) {
        bb_stop(b);
        return false;
    }
    bb_restart(b);
    if ((!bb_write(b, (uint8_t)((EDID_ADDR << 1) | 1u)))) {
        bb_stop(b);
        return false;
    }
    for (unsigned i = 0; (i < 128); (i++))
        buf[i] = bb_read(b, (i != 127u));
    bb_stop(b);
    return true;
}

// セグメント seg（0 なら指定しない）・オフセット o から len バイトを読む
static bool read_at(uint8_t seg, uint8_t o, uint8_t *buf, unsigned len,
                    const char **why) {
    if (seg) {
        const uint8_t s = seg;
        if ((i2c_write_timeout_us(DDC_I2C, SEG_ADDR, (&s), 1, false, 20000) !=
             1)) {
            *why = "no answer from the monitor (the segment)";
            return false;
        }
    }
    if ((i2c_write_timeout_us(DDC_I2C, EDID_ADDR, (&o), 1, true, 20000) != 1)) {
        *why = "no answer from the monitor (NAK: no monitor, or no DDC)";
        return false;
    }
    const int r = i2c_read_timeout_us(DDC_I2C, (EDID_ADDR + 1u), buf, len,
                                      false, WAIT_US);
    if ((r != (int)len)) {
        *why = (((r < 0)
                     ? "no answer from the monitor (NAK: no monitor, or no DDC)"
                     : "short read"));
        return false;
    }
    return true;
}

bool ddc_available(void) {
    return ok;
}

// DDC を使わないときのピンの状態（2026-11-07）: VGA の 5V 給電（GP32）は High、SDA / SCL（GP30 / 31）は入力でプルアップ。
// ddc_init が作っていた状態と同じにして、I2C は動かさない。11-02 に DDC をオフにしてから 3 本とも浮いたまま（パッドが切り離し）で、
// ロードスイッチのゲートが浮き、すぐ隣の PT8211 #3（GP27〜29）の左にプチプチが乗っていた
void ddc_park_pins(void) {
    if ((!board_has_ddc()))
        return; // F / C ボードに DDC は無い。GP30/31/32 を触らない
    gpio_init(DDC_5V_EN);
    gpio_put(DDC_5V_EN, 1);
    gpio_set_dir(DDC_5V_EN, GPIO_OUT);
    gpio_init(DDC_SDA);
    gpio_set_dir(DDC_SDA, GPIO_IN);
    gpio_pull_up(DDC_SDA);
    gpio_init(DDC_SCL);
    gpio_set_dir(DDC_SCL, GPIO_IN);
    gpio_pull_up(DDC_SCL);
}

bool ddc_init(void) {
    if ((!board_has_ddc()))
        return false; // F / C ボードに DDC は無い
    if (ok)
        return true;
    // VGA の 5V 給電（モニタ側の EDID の EEPROM に電源を渡す。モニタの電源が切れていても読めるように）
    gpio_init(DDC_5V_EN);
    gpio_set_dir(DDC_5V_EN, GPIO_OUT);
    gpio_put(DDC_5V_EN, 1);
    i2c_init(DDC_I2C, DDC_HZ);
    gpio_set_function(DDC_SDA, GPIO_FUNC_I2C);
    gpio_set_function(DDC_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(DDC_SDA);
    gpio_pull_up(DDC_SCL);
    ok = true;
    sleep_ms(2); // 引き上げが効くのを待つ
    printf(
        "[ddc] I2C1: SDA=GP%u SCL=GP%u at %u Hz, VGA 5V on (GP%u); bus idle levels SCL=%u SDA=%u\n",
        DDC_SDA, DDC_SCL, DDC_HZ, DDC_5V_EN, gpio_get(DDC_SCL),
        gpio_get(DDC_SDA));
    return true;
}

bool ddc_read_edid(uint8_t *buf, unsigned *blocks, const char **why) {
    *blocks = 0;
    if ((!ok)) {
        *why = "DDC is not available";
        return false;
    }
    if (((!gpio_get(DDC_SCL)) || (!gpio_get(DDC_SDA)))) {
        *why = "the bus is held low";
        return false;
    }
    if ((!read_at(0, 0, buf, 128, why)))
        return false;
    static const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0xFF, 0x00};
    if (memcmp(buf, hdr, 8)) {
        *why = "the data is not EDID (bad header)";
        return false;
    }
    *blocks = 1;
    unsigned ext = buf[126];
    if ((ext > (EDID_MAX_BLOCKS - 1u)))
        ext = ((EDID_MAX_BLOCKS - 1u));
    for (unsigned b = 1; (b <= ext); (b++)) {
        const char *w;
        if ((!read_at((uint8_t)(b / 2u), (uint8_t)((b % 2u) * 128u),
                      (buf + (b * 128u)), 128, (&w))))
            break; // 拡張は読めた所まで
        *blocks = ((b + 1u));
    }
    return true;
}

// ---- 読み解き ----
static bool sum_ok(const uint8_t *b) {
    uint8_t s = 0;
    for (unsigned i = 0; (i < 128); (i++))
        s = (uint8_t)(s + b[i]);
    return ((s == 0));
}

static void
desc_text(const uint8_t *d,
          char *out) { // 表示用の記述子の文字列（13 バイト、改行まで）
    unsigned k = 0;
    for (unsigned i = 5; ((i < 18) && (d[i] != 0x0A)); (i++))
        out[(k++)] = ((((d[i] >= 0x20) && (d[i] < 0x7F)) ? (char)d[i] : '?'));
    while ((k && (out[(k - 1)] == ' ')))
        k--;
    out[k] = 0;
}

// 読み解いた行を 1 行ずつ emit へ（先頭に "[edid] " は付けない。ログとファイラーの画面で共用、2026-10-10）
void edid_lines(const uint8_t *e, unsigned blocks,
                void (*emit)(const char *line, void *user), void *user) {
    char line[200];
    const uint16_t mfg = (uint16_t)((e[8] << 8) | e[9]);
    const char id[4] = {(char)('@' + ((mfg >> 10) & 31)),
                        (char)('@' + ((mfg >> 5) & 31)),
                        (char)('@' + (mfg & 31)), 0};
    snprintf(
        line, sizeof line,
        "%u block(s), version %u.%u, checksum %s; maker %s, product %04X, serial %lu, made in week %u of %u",
        blocks, e[18], e[19], (sum_ok(e) ? "OK" : "BAD"), id,
        (unsigned)(e[10] | (e[11] << 8)),
        (unsigned long)(((e[12] | (e[13] << 8)) | ((uint32_t)e[14] << 16)) |
                        ((uint32_t)e[15] << 24)),
        e[16], (1990u + e[17]));
    emit(line, user);
    snprintf(line, sizeof line, "input %s, screen %u x %u cm, gamma %u.%02u",
             ((e[20] & 0x80) ? "digital" : "analog"), e[21], e[22],
             ((100u + e[23]) / 100u), ((100u + e[23]) % 100u));
    emit(line, user);
    // 決まったタイミング（バイト 35〜37 のビット）
    static const char *const est[17] = {
        "800x600@60",   "800x600@56",  "640x480@75",  "640x480@72",
        "640x480@67",   "640x480@60",  "720x400@88",  "720x400@70",
        "1280x1024@75", "1024x768@75", "1024x768@70", "1024x768@60",
        "1024x768@87i", "832x624@75",  "800x600@75",  "800x600@72",
        "1152x870@75"};
    int n = snprintf(line, sizeof line, "established:");
    for (unsigned i = 0; (i < 17); (i++)) {
        // e[35] の bit0..7 = 800x600@60..720x400@70（下位から）、e[36] の bit0..7、e[37] の bit7
        const unsigned byte = (((i < 8) ? 35u : ((i < 16) ? 36u : 37u))),
                       bit = (((i < 16) ? (i % 8u) : 7u));
        if ((((e[byte] >> bit) & 1u) && (n < ((int)sizeof line - 16))))
            n += snprintf((line + n), (sizeof line - (unsigned)n), " %s",
                          est[i]);
    }
    emit(line, user);
    // 標準のタイミング（バイト 38〜53、2 バイトずつ）
    n = snprintf(line, sizeof line, "standard:");
    for (unsigned i = 0; (i < 8); (i++)) {
        const uint8_t a = e[(38 + (i * 2))], b = e[(39 + (i * 2))];
        if (((a == 0x01) && (b == 0x01)))
            continue;
        const unsigned h = (((a + 31u) * 8u)), ar = ((b >> 6));
        const unsigned v =
            (((ar == 0)
                  ? (((e[18] == 1) && (e[19] < 3)) ? h : ((h * 10u) / 16u))
                  : ((ar == 1)
                         ? ((h * 3u) / 4u)
                         : ((ar == 2) ? ((h * 4u) / 5u) : ((h * 9u) / 16u)))));
        n += snprintf((line + n), (sizeof line - (unsigned)n), " %ux%u@%u", h,
                      v, ((b & 63u) + 60u));
    }
    emit(line, user);
    // 4 つの記述子（バイト 54〜125）
    for (unsigned i = 0; (i < 4); (i++)) {
        const uint8_t *d = (((e + 54) + (i * 18)));
        const unsigned clk = ((d[0] | (d[1] << 8)));
        if (clk) { // 詳細なタイミング
            const unsigned ha = ((d[2] | ((d[4] & 0xF0u) << 4))),
                           hb = ((d[3] | ((d[4] & 0x0Fu) << 8)));
            const unsigned va = ((d[5] | ((d[7] & 0xF0u) << 4))),
                           vb = ((d[6] | ((d[7] & 0x0Fu) << 8)));
            const uint32_t pix = ((clk * 10000u)), ht = ((ha + hb)),
                           vt = ((va + vb));
            snprintf(
                line, sizeof line,
                "detailed: %ux%u%s, %lu.%02lu MHz, H %lu.%01lu kHz, V %lu.%01lu Hz%s",
                ha, va, ((d[17] & 0x80) ? "i" : ""),
                (unsigned long)(pix / 1000000u),
                (unsigned long)((pix / 10000u) % 100u),
                (unsigned long)(ht ? ((pix / ht) / 1000u) : 0u),
                (unsigned long)(ht ? (((pix / ht) / 100u) % 10u) : 0u),
                (unsigned long)((ht && vt) ? ((pix / ht) / vt) : 0u),
                (unsigned long)((ht && vt) ? ((((pix * 10u) / ht) / vt) % 10u)
                                           : 0u),
                ((i == 0) ? " (preferred)" : ""));
            emit(line, user);
            continue;
        }
        char s[16];
        switch (d[3]) {
        case 0xFC:
            desc_text(d, s);
            snprintf(line, sizeof line, "name: %s", s);
            emit(line, user);
            break;
        case 0xFF:
            desc_text(d, s);
            snprintf(line, sizeof line, "serial: %s", s);
            emit(line, user);
            break;
        case 0xFE:
            desc_text(d, s);
            if (s[0]) {
                snprintf(line, sizeof line, "text: %s", s);
                emit(line, user);
            }
            break; // 空のことが多い
        case 0xFD: // 範囲（15kHz・24kHz が映るかの目安）
            snprintf(line, sizeof line,
                     "range: V %u-%u Hz, H %u-%u kHz, pixel clock up to %u MHz",
                     (d[5] + ((d[4] & 1u) ? 255u : 0u)),
                     (d[6] + ((d[4] & 2u) ? 255u : 0u)),
                     (d[7] + ((d[4] & 4u) ? 255u : 0u)),
                     (d[8] + ((d[4] & 8u) ? 255u : 0u)), (d[9] * 10u));
            emit(line, user);
            break;
        default:
            break;
        }
    }
    for (unsigned b = 1; (b < blocks); (b++)) {
        snprintf(line, sizeof line, "extension %u: tag %02X%s, checksum %s", b,
                 e[(b * 128u)], ((e[(b * 128u)] == 0x02) ? " (CTA-861)" : ""),
                 (sum_ok((e + (b * 128u))) ? "OK" : "BAD"));
        emit(line, user);
    }
}

// モニタの名前（記述子 FCh）。無ければ「メーカー 製品番号」。書いたら true
bool edid_name(const uint8_t *e, char *out, unsigned n) {
    for (unsigned i = 0; (i < 4); (i++)) {
        const uint8_t *d = (((e + 54) + (i * 18)));
        if (((!(d[0] | d[1])) && (d[3] == 0xFC))) {
            char s[16];
            desc_text(d, s);
            snprintf(out, n, "%s", s);
            return true;
        }
    }
    const uint16_t mfg = (uint16_t)((e[8] << 8) | e[9]);
    snprintf(out, n, "%c%c%c %04X", ('@' + ((mfg >> 10) & 31)),
             ('@' + ((mfg >> 5) & 31)), ('@' + (mfg & 31)),
             (unsigned)(e[10] | (e[11] << 8)));
    return true;
}

static void print_line(const char *line, void *user) {
    (void)user;
    printf("[edid] %s\n", line);
}
void edid_print(const uint8_t *e, unsigned blocks) {
    edid_lines(e, blocks, print_line, NULL);
}

// 配線の診断（2026-11-02、新基板）: ハード I2C1 の並び（A）と逆（B）を、GPIO の素朴な I2C で
// 0x50 の EDID を読んで比べる。起動時に 1 回だけ呼ぶ（ddc_init の前）。
void ddc_wiring_test(void) {
    if ((!board_has_ddc()))
        return; // F / C ボードに DDC は無い
    static const struct {
        const char *name;
        unsigned sda, scl;
    } t[2] = {
        {"A (SDA=GP30 SCL=GP31)", 30, 31},
        {"B (SDA=GP31 SCL=GP30)", 31, 30},
    };
    static const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0xFF, 0x00};
    gpio_init(DDC_5V_EN);
    gpio_set_dir(DDC_5V_EN, GPIO_OUT);
    for (unsigned lv = 0; (lv < 2); (lv++)) {
        const unsigned level = ((
            (lv == 0)
                ? 1u
                : 0u)); // 先に今までの High、次に Low（ロードスイッチの向きを確かめる）
        gpio_put(DDC_5V_EN, level);
        sleep_ms(10);
        for (unsigned k = 0; (k < 2); (k++)) {
            const bb_t b = {t[k].sda, t[k].scl};
            gpio_init(b.sda);
            gpio_init(b.scl);
            gpio_set_dir(b.sda, GPIO_IN);
            gpio_set_dir(b.scl, GPIO_IN);
            gpio_pull_up(b.sda);
            gpio_pull_up(b.scl);
            sleep_ms(2);
            if (((!bb_get(b.sda)) || (!bb_get(b.scl)))) {
                printf(
                    "[ddc] wiring %s, GP32=%u: bus held low (SDA=%u SCL=%u)\n",
                    t[k].name, level, bb_get(b.sda), bb_get(b.scl));
                continue;
            }
            uint8_t buf[128];
            if ((!bb_read_edid((&b), buf))) {
                printf("[ddc] wiring %s, GP32=%u: no ACK at 0x50\n", t[k].name,
                       level);
                continue;
            }
            const bool good = (!memcmp(buf, hdr, 8));
            printf("[ddc] wiring %s, GP32=%u: ACK at 0x50, EDID header %s\n",
                   t[k].name, level, (good ? "OK" : "BAD"));
            if (good) {
                char name[24];
                edid_name(buf, name, sizeof name);
                printf("[edid] wiring %s, GP32=%u: %s\n", t[k].name, level,
                       name);
                edid_print(buf, 1);
            }
        }
    }
    gpio_put(DDC_5V_EN, 1); // ddc_init の既定（High）に戻す
    gpio_set_dir(30, GPIO_IN);
    gpio_set_dir(31, GPIO_IN); // 次の ddc_init に任せる
}

// 起動時に読んだ EDID を取っておく（PSRAM、2026-10-10。ファイラーの Shift+F4 と起動時のバナーが使う）
static uint8_t *edid_cache;
static unsigned edid_cache_blocks;
static const char *edid_cache_why = "not read yet";
const uint8_t *ddc_edid(unsigned *blocks, const char **why) {
    *blocks = edid_cache_blocks;
    *why = edid_cache_why;
    return ((edid_cache_blocks ? edid_cache : NULL));
}

void ddc_report(void) {
    // 【2026-10-10】読んだものを取っておく（PSRAM に固定で 512 バイト）。読むのは映像を始める前なので PSRAM へ書いてよい
    if ((!edid_cache))
        edid_cache =
            pmem_alloc((EDID_MAX_BLOCKS * 128u), 4, VMEM_HEAP_HIGH, "edid");
    if ((!edid_cache)) {
        edid_cache_why = "no memory";
        printf("[edid] no memory\n");
        return;
    }
    unsigned blocks;
    const char *why = NULL;
    edid_cache_blocks = 0;
    if ((!ddc_read_edid(edid_cache, (&blocks), (&why)))) {
        edid_cache_why = ((why ? why : "could not read"));
        printf("[edid] could not read: %s\n", edid_cache_why);
        return;
    }
    edid_cache_blocks = blocks;
    edid_cache_why = NULL;
    edid_print(edid_cache, blocks);
    for (unsigned b = 0; (b < blocks); (b++)) // ダンプも（読み解きの確かめ用）
        for (unsigned l = 0; (l < 8); (l++)) {
            printf("[edid] %03X:", ((b * 128u) + (l * 16u)));
            for (unsigned i = 0; (i < 16); (i++))
                printf(" %02X", edid_cache[(((b * 128u) + (l * 16u)) + i)]);
            printf("\n");
        }
}
