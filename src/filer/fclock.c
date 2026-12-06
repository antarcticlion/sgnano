// ファイラー: 時計（2026-10-10、F11）。NTP（lwIP の SNTP）で合わせた時刻（app/rtc.c、日本時間）を見せる。
//   FB の最後のページ … アナログ時計（文字盤・目盛り・時針・分針・秒針）
//   テキスト面     … 倍角の時刻、日付と曜日、NTP の状態（最後に合わせた時刻・ずれ・サーバー）、アドレス
// 画面とキーはフラッシュ・アプリ時間だけ。FB（PSRAM）へ書くのもアプリ時間だけで、1 フレームに書く量に上限を設ける:
//   開いたとき … ページを背景色で消す（数十ラインずつ） -> 文字盤を描く
//   毎秒      … 秒針を消し、3 本の針を描き直す（消すフレームと描くフレームに分ける）
// 針は目盛りより内側で止まるので、文字盤は描き直さなくてよい
#include "filer/fview.h"
#include "filer/filer_int.h"
#include "app/app.h"
#include "app/rtc.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "net/netif.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define C_TIME                                                                 \
    (TATTR(15, 0) | TATTR_BG_TRANS | TATTR_DH | TATTR_DW | TATTR_BOLD)
#define C_DATE (TATTR(14, 0) | TATTR_BG_TRANS | TATTR_DW)
#define C_KEY (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_VAL (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_NOTE (TATTR(7, 0) | TATTR_BG_TRANS)
#define C_GUIDE TATTR(0, 7)

// 文字盤（FB の座標）
#define CX 184
#define CY 240
#define R_FACE 170   // 外周
#define R_TICK_H 146 // 時の目盛りの内側
#define R_TICK_M 158 // 分の目盛りの内側
#define R_SEC 138    // 秒針
#define R_MIN 126    // 分針
#define R_HOUR 84    // 時針
#define CLEAR_LINES                                                            \
    24u // 開いたときに 1 フレームで消すライン数（24 x 1280 B = 30KB）
#define DRAW_US_MIN 400u // FB へ書くのに要るアプリ時間の残り
#define NTP_WAIT_MS                                                            \
    180000u // s（NTP をすぐ合わせる）の間隔は 3 分（2026-11-19）

enum { S_CLEAR, S_FACE, S_RUN };

static struct {
    bool open;
    uint8_t state;
    unsigned clear_y;
    unsigned saved_disp, saved_write, page;
    bool saved_fb_visible;
    uint16_t *fb;
    int shown_sec;   // 描いた秒（-1 = まだ）
    int hand_sec;    // FB に描いてある秒針の秒（-1 = 無い）
    bool erase_done; // 秒針を消した（次のフレームで描く）
    int want_sec, want_min,
        want_hour; // 描きたい針の位置（秒・分（0..59）・時（0..59 の 12 時間分の位置））
    bool text_dirty;
} C;

static void *compose;
static bool compose_psram;
static uint32_t
    ntp_last_ms; // 最後に NTP の同期を受け付けた時刻（s の連打を 3 分あける。2026-11-19）

// ---- FB への描画（PSRAM。アプリ時間だけ）----
static const uint16_t *bg_color(void) {
    static uint16_t c;
    c = RGB(1, 2, 6);
    return (&c);
}
static inline void px(int x, int y, uint16_t c) {
    if ((((unsigned)x < VGA_H_ACTIVE) && ((unsigned)y < VGA_V_ACTIVE)))
        C.fb[((y * VGA_H_ACTIVE) + x)] = c;
}

// 0..59 の位置の向き（12 時が 0、時計回り）。sin / cos を 0.01 刻みの表で（15 度ごと 16 点 + 線形補間はせず 60 点を直接）
static const int16_t SIN60[60] = {
    // sin(i * 6 度) x 1000
    0,    105,  208,  309,  407,  500,  588,  669,  743,  809,   866,  914,
    951,  978,  995,  1000, 995,  978,  951,  914,  866,  809,   743,  669,
    588,  500,  407,  309,  208,  105,  0,    -105, -208, -309,  -407, -500,
    -588, -669, -743, -809, -866, -914, -951, -978, -995, -1000, -995, -978,
    -951, -914, -866, -809, -743, -669, -588, -500, -407, -309,  -208, -105};
static int dx_of(int pos, int r) {
    return (((SIN60[(pos % 60)] * r) / 1000));
}
static int dy_of(int pos, int r) {
    return ((((-SIN60[((pos + 15) % 60)]) * r) / 1000));
} // cos = sin(+90 度)

// 線（Bresenham）
static void line(int x0, int y0, int x1, int y1, uint16_t c) {
    const int dx = (((x1 > x0) ? (x1 - x0) : (x0 - x1))),
              dy = (-((y1 > y0) ? (y1 - y0) : (y0 - y1)));
    const int sx = (((x0 < x1) ? 1 : -1)), sy = (((y0 < y1) ? 1 : -1));
    int e = ((dx + dy));
    for (;;) {
        px(x0, y0, c);
        if (((x0 == x1) && (y0 == y1)))
            break;
        const int e2 = ((2 * e));
        if ((e2 >= dy)) {
            e += dy;
            x0 += sx;
        }
        if ((e2 <= dx)) {
            e += dx;
            y0 += sy;
        }
    }
}
// 太い針: 向きに直角な方向へずらした線を w 本
static void hand(int pos, int r, int w, uint16_t c) {
    const int ex = ((CX + dx_of(pos, r))), ey = ((CY + dy_of(pos, r)));
    const int nx = dx_of((pos + 15), 1000),
              ny = dy_of((pos + 15), 1000); // 直角の向き（x 1000）
    for (int k = (-(w / 2)); (k < (w - (w / 2))); (k++)) {
        const int ox = (((nx * k) / 1000)), oy = (((ny * k) / 1000));
        line((CX + ox), (CY + oy), (ex + ox), (ey + oy), c);
    }
}
static void disc(int x, int y, int r, uint16_t c) {
    for (int j = (-r); (j <= r); (j++))
        for (int i = (-r); (i <= r); (i++))
            if ((((i * i) + (j * j)) <= (r * r)))
                px((x + i), (y + j), c);
}

static void draw_face(void) {
    const uint16_t ring = RGB(18, 20, 26), tick = RGB(28, 28, 30),
                   tick_h = RGB(31, 26, 10);
    for (int a = 0; (a < 720); (a++)) { // 外周（0.5 度ごとの点を 2 重に）
        const int p = ((a / 12)), f = ((a % 12)); // 6 度を 12 に分けて線形に
        const int x =
            ((((SIN60[p] * (12 - f)) + (SIN60[((p + 1) % 60)] * f)) / 12));
        const int y = ((((SIN60[((p + 15) % 60)] * (12 - f)) +
                         (SIN60[((p + 16) % 60)] * f)) /
                        12));
        px((CX + ((x * R_FACE) / 1000)), (CY - ((y * R_FACE) / 1000)), ring);
        px((CX + ((x * (R_FACE - 1)) / 1000)),
           (CY - ((y * (R_FACE - 1)) / 1000)), ring);
    }
    for (int i = 0; (i < 60); (i++)) {
        const bool h = (((i % 5) == 0));
        const int r0 = ((h ? R_TICK_H : R_TICK_M)), r1 = ((R_FACE - 6));
        const int w = ((h ? 3 : 1));
        for (int k = (-(w / 2)); (k < (w - (w / 2))); (k++)) {
            const int ox = (((dx_of((i + 15), 1000) * k) / 1000)),
                      oy = (((dy_of((i + 15), 1000) * k) / 1000));
            line(((CX + dx_of(i, r0)) + ox), ((CY + dy_of(i, r0)) + oy),
                 ((CX + dx_of(i, r1)) + ox), ((CY + dy_of(i, r1)) + oy),
                 (h ? tick_h : tick));
        }
    }
}

static void draw_hands(void) {
    hand(C.want_hour, R_HOUR, 7, RGB(24, 26, 30));
    hand(C.want_min, R_MIN, 4, RGB(30, 31, 31));
    hand(C.want_sec, R_SEC, 2, RGB(31, 6, 6));
    disc(CX, CY, 5, RGB(31, 6, 6));
}
static void
erase_hands(void) { // 前に描いた位置の 3 本を消す（重なっているので全部）
    const uint16_t b = (*bg_color());
    hand(C.want_hour, R_HOUR, 7, b);
    hand(C.want_min, R_MIN, 4, b);
    hand(C.hand_sec, R_SEC, 2, b);
}

// ---- テキスト面 ----
static const char *const WDAY[7] = {"Sun", "Mon", "Tue", "Wed",
                                    "Thu", "Fri", "Sat"};

static void draw_text(void) {
    if ((!compose)) {
        compose = app_alloc_psram(
            TEXT_COMPOSE_BYTES, 4,
            "clock compose"); // 2026-11-03: PSRAM を先に（SRAM を残す）
        compose_psram = ((compose != NULL));
        if ((!compose))
            compose = app_alloc(TEXT_COMPOSE_BYTES, 4, "clock compose");
    }
    if (compose)
        text_compose_begin(compose);
    text_clear(TATTR_CLEAR);
    char s[96];
    rtc_tm_t t;
    const unsigned x = 50; // 文字盤（左、x < 360 = 45 桁）の右
    if (rtc_local((&t), NULL)) {
        snprintf(s, sizeof s, "%02d:%02d:%02d", t.hour, t.min, t.sec);
        text_puts(x, 8, s, C_TIME);
        snprintf(s, sizeof s, "%04d-%02d-%02d", t.year, t.mon, t.day);
        text_puts((x - 2), 12, s, C_DATE);
        snprintf(s, sizeof s, "(%s)", WDAY[t.wday]);
        text_puts((x + 3), 14, s, C_DATE);
        text_puts((x + 1), 17, "JST (UTC+9)", C_NOTE);
    } else {
        text_puts(x, 8, "--:--:--", C_TIME);
        text_puts((x - 4), 12, "waiting for NTP", C_DATE);
    }
    unsigned r = 26; // 文字盤の下（y >= 416）
    if (rtc_valid()) {
        rtc_tm_t l;
        const uint32_t ago =
            (((to_ms_since_boot(get_absolute_time()) - rtc_last_sync_ms()) /
              1000u));
        rtc_split((rtc_utc_us() - ((uint64_t)ago * 1000000u)), (&l));
        snprintf(
            s, sizeof s,
            "synced at %02d:%02d:%02d (%lu s ago), step %+ld ms, %lu time(s)",
            l.hour, l.min, l.sec, (unsigned long)ago, (long)rtc_last_step_ms(),
            (unsigned long)rtc_syncs());
        text_puts_clip(1, (r++), s, (TEXT_COLS - 2u), C_VAL);
    } else
        r++;
    netstack_ntp_describe(s, sizeof s);
    text_puts_clip(1, (r++), s, (TEXT_COLS - 2u), C_VAL);
    netstack_describe(s, sizeof s);
    text_puts(1, r, "LAN", C_KEY);
    text_puts_clip(5, (r++), (link_up() ? s : "no LAN adapter"),
                   (TEXT_COLS - 6u), C_VAL);
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, (TEXT_ROWS - 1u), ' ', C_GUIDE);
    const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
    if ((ntp_last_ms &&
         ((now_ms - ntp_last_ms) <
          NTP_WAIT_MS))) { // 待っている間は残りを出す（2026-11-19）
        snprintf(
            s, sizeof s,
            "s  NTP: wait %lu s     F2 FB  F3 text     F11 q ESC  back to the filer",
            (unsigned long)(((NTP_WAIT_MS - (now_ms - ntp_last_ms)) + 999u) /
                            1000u));
        text_puts(1, (TEXT_ROWS - 1u), s, C_GUIDE);
    } else {
        text_puts(
            1, (TEXT_ROWS - 1u),
            "s  sync NTP (3 min)     F2 FB  F3 text     F11 q ESC  back to the filer",
            C_GUIDE);
    }
    if (compose)
        text_compose_end();
}

// ---- 外向き ----
bool fclock_open(const char **why) {
    if (C.open) {
        *why = "already open";
        return false;
    }
    const unsigned n = app_fb_pages();
    if ((!n)) {
        *why = "no framebuffer";
        return false;
    }
    C.page = ((n - 1u)); // 最後のページに描く（ほかのページの画像は残す）
    C.fb = app_fb_page(C.page);
    if ((!C.fb)) {
        *why = "no framebuffer page";
        return false;
    }
    C.saved_disp = app_fb_disp();
    C.saved_write = app_fb_write();
    C.saved_fb_visible = vga_fb_visible();
    C.state = S_CLEAR;
    C.clear_y = 0;
    C.shown_sec = -1;
    C.hand_sec = -1;
    C.erase_done = false;
    C.open = true;
    C.text_dirty = true;
    text_enable(true);
    fio_log("[clock] open");
    return true;
}

static void close_now(void) {
    app_fb_set_disp(C.saved_disp);
    app_fb_set_write(C.saved_write);
    vga_set_fb_visible(C.saved_fb_visible);
    if (compose) {
        text_compose_drop(compose);
        if (compose_psram)
            app_free_psram(compose);
        else
            app_free(compose);
        compose = NULL;
        compose_psram = false;
    }
    C.open = false;
    fio_log("[clock] closed");
}

bool fclock_active(void) {
    return C.open;
}
void fclock_close(void) {
    if (C.open)
        close_now();
}

bool fclock_key(int key) {
    if ((!C.open))
        return false;
    switch (key) {
    case 'q':
    case 'Q':
    case KEY_ESC:
    case KEY_F(11):
    case ((KEY_MOD_SHIFT | KEY_F(11))):
        close_now();
        return true;
    case 's':
    case 'S': {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((ntp_last_ms && ((now - ntp_last_ms) <
                             NTP_WAIT_MS))) { // 3 分に 1 度だけ（2026-11-19）
            char l[64];
            snprintf(
                l, sizeof l, "[clock] NTP: wait %lu s",
                (unsigned long)(((NTP_WAIT_MS - (now - ntp_last_ms)) + 999u) /
                                1000u));
            fio_log(l);
            C.text_dirty = true;
            return true;
        }
        if (netstack_ntp_sync()) { // 受け付けたときだけ次の 3 分を数える
            ntp_last_ms = now;
            fio_log("[clock] NTP: sync requested");
        } else {
            fio_log("[clock] NTP: not running (no LAN?)");
        }
        C.text_dirty = true;
        return true;
    }
    default:
        // 時計は見るだけの画面。F2/F3（共通）と s 以外のキーでも戻れるようにする
        // （F11 の無いキーボードで詰まった、2026-11-04）。
        close_now();
        return true;
    }
}

bool fclock_app_time(void) {
    if ((!C.open))
        return false;
    switch (C.state) {
    case S_CLEAR: { // ページを背景色で消す（数十ラインずつ）
        if ((video_app_us_left() < DRAW_US_MIN))
            break;
        const uint16_t b = (*bg_color());
        const uint32_t pair = (((uint32_t)b | ((uint32_t)b << 16)));
        for (unsigned k = 0; ((k < CLEAR_LINES) && (C.clear_y < VGA_V_ACTIVE));
             (k++), (C.clear_y++)) {
            volatile uint32_t *d =
                (volatile uint32_t *)(C.fb + (C.clear_y * VGA_H_ACTIVE));
            for (unsigned i = 0; (i < (VGA_H_ACTIVE / 2u)); (i++))
                d[i] = pair;
        }
        if ((C.clear_y >= VGA_V_ACTIVE)) { // 消し終えた: このページを見せる
            app_fb_set_disp(C.page);
            app_fb_set_write(C.page);
            vga_set_fb_visible(true);
            C.state = S_FACE;
        }
        break;
    }
    case S_FACE:
        if ((video_app_us_left() < DRAW_US_MIN))
            break;
        draw_face();
        C.state = S_RUN;
        break;
    case S_RUN: {
        rtc_tm_t t;
        const bool ok = rtc_local((&t), NULL);
        const int sec = ((ok ? t.sec : 0)), min = ((ok ? t.min : 0)),
                  hr = ((ok ? (((t.hour % 12) * 5) + (t.min / 12)) : 0));
        if ((C.hand_sec < 0)) { // まだ針が無い: 描く
            if ((video_app_us_left() < DRAW_US_MIN))
                break;
            C.want_sec = sec;
            C.want_min = min;
            C.want_hour = hr;
            draw_hands();
            C.hand_sec = sec;
        } else if ((((sec != C.hand_sec) || (min != C.want_min)) ||
                    (hr != C.want_hour))) {
            if ((video_app_us_left() < DRAW_US_MIN))
                break;
            if ((!C.erase_done)) {
                erase_hands();
                C.erase_done = true;
                break;
            } // このフレームは消すだけ
            C.want_sec = sec;
            C.want_min = min;
            C.want_hour = hr;
            draw_hands();
            C.hand_sec = sec;
            C.erase_done = false;
        }
        if ((ok ? (t.sec != C.shown_sec) : (C.shown_sec != -2))) {
            C.shown_sec = ((ok ? t.sec : -2));
            C.text_dirty = true;
        }
        break;
    }
    default:
        break;
    }
    if ((C.text_dirty && (video_app_us_left() >= 600u))) {
        C.text_dirty = false;
        draw_text();
    }
    return true;
}
