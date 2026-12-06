// USB メモリの PNG を表示する。説明は pngview.h。
//
// 縮め方: 倍率は「縦横比を保って 640x480 に収まる最大」（小さい画像は広げる）。中央に置き、余白は黒。
// 横は、縮めるときは元の画素の範囲を平均し（面積平均）、広げるときは最も近い画素を使う。縦も同じで、縮めるときは
// 同じ出力行に入る元の行を足し合わせ、広げるときは同じ行を何度も書く。PNG は1行ずつ届くので、画像全体は持たない。
// 【2026-10-05】出力の各画素が元のどの範囲（先頭と数）から来るかを最初に表（xs / xn）にし、縮めるときは元の行ごとに
// 割らずに和を溜め、出力の行で「横の数 x 縦の行数」でまとめて割る（以前は元の行ごとに出力の画素ごとに3回割っていた）
#include "image/pngview.h"
#include "image/png.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "video/screen.h"
#include "video/lowres.h"
#include "video/vga.h"
#include "app/app.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"

#define OUT_W VGA_H_ACTIVE
#define OUT_H VGA_V_ACTIVE
#define FILE_MAX                                                               \
    (6u * 1024u * 1024u) // PSRAM 8MB のうち、FB（600KB）などを除いて

static unsigned next_index;
volatile bool
    pngview_loaded; // USB の処理の中で立つ（読み込みが終わった）。main.c が毎フレーム見る
#define loaded pngview_loaded
static uint8_t *file;
static uint32_t file_size;
static char
    file_name[64]; // 長い名前（UTF-8）が入る（usbfat の一覧と同じ 64 バイト）

static uint8_t *alloc_file(uint32_t size) {
    if ((size > FILE_MAX))
        return NULL;
    return app_alloc_psram(size, 32, "png file");
}

static void load_done(bool ok, uint8_t *data, uint32_t size, const char *name) {
    if ((!ok)) { // 失敗: 置き場所を返して終わり
        if (data)
            app_free_psram(data);
        printf("[png] could not load the file\n");
        return;
    }
    file = data;
    file_size = size;
    snprintf(file_name, sizeof file_name, "%s", name);
    loaded = true; // 解読はアプリ時間に（pngview_poll）
}

bool pngview_next(bool blank) {
#if !SGNANO_PSRAM_FB
    printf("[png] this build has no framebuffer (SGNANO_PSRAM_FB=OFF)\n");
    return false;
#endif
    if ((!app_fb)) {
        printf("[png] no framebuffer (PSRAM failed?)\n");
        return false;
    }
    if ((usbfat_busy() || loaded)) {
        printf("[png] busy\n");
        return false;
    }
    bool rebuilt = false;
    // モード1（blank ならモード0 = 表示なし）にしてローレゾ面を閉じる: FB を表示していないので PSRAM へ自由に
    // 書け、フラッシュのコードを走らせても取り合わず、SRAM も空く
    const screen_mode_t m = ((blank ? SCREEN_OFF : SCREEN_TEXT));
    if ((screen_get_mode() != m)) {
        const char *e = screen_set_mode(m);
        if (e) {
            printf("[png] could not switch to mode %u: %s\n", (unsigned)m, e);
            return false;
        }
        rebuilt = true;
    }
    if (lr_is_open())
        lr_close();
    if (blank) { // FB を黒で消してから読み込む（表示していないので、いつ書いてもよい）
        uint16_t *fb = (uint16_t *)app_fb;
        for (uint32_t y = 0; (y < OUT_H); (y++)) {
            memset((fb + (y * OUT_W)), 0, (OUT_W * 2u));
            if ((!(y & 63u)))
                watchdog_update();
        }
        printf(
            "[png] the framebuffer was cleared to black; loading the next PNG\n");
    }
    if ((!usbfat_load_nth("PNG", (next_index++), alloc_file, load_done)))
        next_index--;
    return rebuilt;
}

// ---- 縮めて FB へ ----
typedef struct {
    uint32_t w, h, ow, oh, ox, oy; // 元の大きさ、出力の大きさ、出力の左上
    uint32_t *acc;                 // 出力1行ぶんの和（r, g, b）
    uint32_t acc_rows, acc_y;      // acc に足した元の行の数、acc の出力行
    bool acc_on;
    uint16_t *line;    // FB へ書く1行
    uint8_t *hrow;     // 横を合わせた1行（RGB888。縦を広げるとき）
    uint16_t *xs, *xn; // 出力の x が使う元の画素の先頭と数（最低 1）
} scale_t;

static void write_line(scale_t *s, uint32_t y, const uint8_t *rgb) {
    for (uint32_t x = 0; (x < s->ow); (x++))
        s->line[x] = RGB((rgb[(x * 3)] >> 3), (rgb[((x * 3) + 1)] >> 3),
                         (rgb[((x * 3) + 2)] >> 3));
    uint16_t *fb = (uint16_t *)app_fb;
    memcpy(((fb + ((s->oy + y) * OUT_W)) + s->ox), s->line, (s->ow * 2u));
}

static void make_xmap(scale_t *s) {
    for (uint32_t x = 0; (x < s->ow); (x++)) {
        const uint32_t x0 = (((x * s->w) / s->ow));
        uint32_t x1 = ((((x + 1u) * s->w) / s->ow));
        if ((x1 <= x0))
            x1 = ((x0 + 1u));
        s->xs[x] = (uint16_t)x0;
        s->xn[x] = (uint16_t)(x1 - x0);
    }
}

// 横を出力の幅に合わせる（縦を広げるとき。縮めるときは範囲の平均、広げるときは最も近い画素）
static void hscale(const scale_t *s, const uint8_t *src, uint8_t *dst) {
    for (uint32_t x = 0; (x < s->ow); (x++)) {
        const uint8_t *p = ((src + (s->xs[x] * 3u)));
        const uint32_t n = s->xn[x];
        if ((n == 1u)) {
            dst[(x * 3)] = p[0];
            dst[((x * 3) + 1)] = p[1];
            dst[((x * 3) + 2)] = p[2];
            continue;
        }
        uint32_t r = 0, g = 0, b = 0;
        for (uint32_t i = 0; (i < n); (i++), (p += 3)) {
            r += p[0];
            g += p[1];
            b += p[2];
        }
        dst[(x * 3)] = (uint8_t)(r / n);
        dst[((x * 3) + 1)] = (uint8_t)(g / n);
        dst[((x * 3) + 2)] = (uint8_t)(b / n);
    }
}

static void acc_flush(scale_t *s) {
    if ((!s->acc_on))
        return;
    for (uint32_t x = 0; (x < s->ow); (x++)) {
        const uint32_t n = ((s->xn[x] * s->acc_rows));
        for (unsigned c = 0; (c < 3); (c++))
            s->hrow[((x * 3) + c)] = (uint8_t)(s->acc[((x * 3) + c)] / n);
    }
    write_line(s, s->acc_y, s->hrow);
    s->acc_on = false;
}

static void on_row(uint32_t y, const uint8_t *rgb, void *user) {
    scale_t *s = user;
    if ((s->oh <= s->h)) { // 縦を縮める: 同じ出力行に入る元の行の和を溜める
        const uint32_t oy = (((y * s->oh) / s->h));
        if ((s->acc_on && (oy != s->acc_y)))
            acc_flush(s);
        if ((!s->acc_on)) {
            memset(s->acc, 0, ((s->ow * 3u) * sizeof s->acc[0]));
            s->acc_rows = 0;
            s->acc_y = oy;
            s->acc_on = true;
        }
        uint32_t *a = s->acc;
        for (uint32_t x = 0; (x < s->ow); (x++), (a += 3)) {
            const uint8_t *p = ((rgb + (s->xs[x] * 3u)));
            uint32_t r = 0, g = 0, b = 0;
            for (uint32_t i = s->xn[x]; i; (i--), (p += 3)) {
                r += p[0];
                g += p[1];
                b += p[2];
            }
            a[0] += r;
            a[1] += g;
            a[2] += b;
        }
        s->acc_rows++;
    } else { // 縦を広げる: 同じ行を何度も書く
        hscale(s, rgb, s->hrow);
        const uint32_t y0 = (((y * s->oh) / s->h)),
                       y1 = ((((y + 1u) * s->oh) / s->h));
        for (uint32_t oy = y0; ((oy < y1) && (oy < s->oh)); (oy++))
            write_line(s, oy, s->hrow);
    }
}

bool pngview_poll(void) {
    if ((!loaded))
        return false; // （main.c が先に見ているので、ふつうはここへ来ない）
    loaded = false;
    const uint32_t t0 = time_us_32();
    png_info_t info;
    const char *e = png_info(file, file_size, (&info));
    uint8_t *work = NULL;
    scale_t s;
    memset((&s), 0, sizeof s);
    if ((!e)) {
        // 縦横比を保って 640x480 に収まる最大の大きさ。幅で決まるか高さで決まるかを整数で比べ、決まる側はちょうど
        // 640 / 480 にする（倍率を Q16 で掛けると切り捨てで 639 になった）。もう一方は四捨五入
        s.w = info.width;
        s.h = info.height;
        if ((((uint64_t)info.width * OUT_H) >=
             ((uint64_t)info.height * OUT_W))) {
            s.ow = OUT_W;
            s.oh = (uint32_t)((((uint64_t)info.height * OUT_W) +
                               (info.width / 2u)) /
                              info.width);
        } else {
            s.oh = OUT_H;
            s.ow = (uint32_t)((((uint64_t)info.width * OUT_H) +
                               (info.height / 2u)) /
                              info.height);
        }
        if ((s.ow < 1))
            s.ow = 1;
        if ((s.oh < 1))
            s.oh = 1;
        if ((s.ow > OUT_W))
            s.ow = OUT_W;
        if ((s.oh > OUT_H))
            s.oh = OUT_H;
        s.ox = (((OUT_W - s.ow) / 2u));
        s.oy = (((OUT_H - s.oh) / 2u));
        const uint32_t pw = png_work_bytes((&info));
        const uint32_t extra = ((
            (((((s.ow * 3u) * sizeof(uint32_t)) + (s.ow * 2u)) + (s.ow * 3u)) +
             (s.ow * 4u)) +
            64u));
        work = app_alloc((pw + extra), 32, "png work");
        if ((!work))
            e = "no room for the work memory (close the lowres plane?)";
        else {
            s.acc = (uint32_t *)(void *)(work + ((pw + 3u) & (~3u)));
            s.line = (uint16_t *)(void *)(s.acc + (s.ow * 3u));
            s.xs = ((s.line + s.ow));
            s.xn = ((s.xs + s.ow));
            s.hrow = (uint8_t *)(s.xn + s.ow);
            make_xmap((&s));
            printf("[png] %s: %lux%lu, color type %u, depth %u -> %lux%lu\n",
                   file_name, (unsigned long)info.width,
                   (unsigned long)info.height, info.color, info.depth,
                   (unsigned long)s.ow, (unsigned long)s.oh);
            // FB を黒で埋める（モード1 なので FB は表示していない）
            uint16_t *fb = (uint16_t *)app_fb;
            for (uint32_t y = 0; (y < OUT_H); (y++)) {
                memset((fb + (y * OUT_W)), 0, (OUT_W * 2u));
                if ((!(y & 63u)))
                    watchdog_update();
            }
            e = png_decode(file, file_size, work, pw, on_row, (&s));
            if ((!e))
                acc_flush((&s));
        }
    }
    if (work)
        app_free(work);
    app_free_psram(file);
    file = NULL;
    if (e) {
        printf("[png] %s: %s\n", file_name, e);
        return false;
    }
    printf(
        "[png] decoded in %lu ms -- showing it in mode 2 (t hides the text, v changes the mode)\n",
        (unsigned long)((time_us_32() - t0) / 1000u));
    return true; // モード2 への切り替えは呼び出し側（RAM のコード）で
}
