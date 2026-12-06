// ローレゾ面の BG 4 面・オブジェクトの優先度 5 段階のデモ（SGX ABI 5.21、2026-11-29、α3。SPEC_lowres_bg4.md 段 3 の実機の確かめ用）。
//
//   lr4demo.sgx [5|6] [-vgm パス]
//
// 画面モード 5（テキスト + ローレゾ、既定）か 6（ローレゾだけ）で、BG を 4 面開く（SGX_MODE_LR_BG4）。
//   BG3（いちばん奥）: 空の帯。10 列ごとにすき間があり、その奥の優先度 0 のオブジェクトが見える
//   BG2: 山（ラスタの波を r で切り替える。BG2・BG3 のラスタの別の表を通る）
//   BG1: 丘
//   BG0（いちばん手前）: 柵
// 4 面を違う速さで横に流す（パララックス）。優先度 0〜4 の玉を 1 つずつ左右に動かし、どの面の前後に出るかを見せる
// （手前から: 優先度 4 > BG0 > 優先度 3 > BG1 > 優先度 2 > BG2 > 優先度 1 > BG3 > 優先度 0）。
// キー: 1〜4 = BG0〜BG3 の表示の切り替え、r = BG2 のラスタの波、m = VGM（-vgm のパス、無ければ S:/testapp/WTF4CH.vgz）、
//       p = 止める・動かす、q / ESC = 終わり。
// 2 秒ごとに UART のログへ「LR4DEMO pair_max=…」の行（描画の負荷・underrun・fifo_stall の増え）を出す（実機の試し用）
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define PI 3.14159265358979

enum {
    T_EMPTY = 0,
    T_MTN = 2,
    T_MTN_L = 3,
    T_MTN_R = 4,
    T_HILL = 5,
    T_HILL_TOP = 6,
    T_POST = 7,
    T_RAIL = 8,
    T_SKY0 = 10, // 10〜17: 空の帯（8 段）
    T_BALL = 32
}; // 32〜47: 32x32 の玉（16 タイル）

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

static uint8_t *tile(unsigned t) {
    uint32_t n = 0;
    uint8_t *p = sgx->lr_pattern((&n));
    return (((p && (((t + 1u) * 64u) <= n)) ? (p + (t * 64u)) : NULL));
}
static void fill_tile(unsigned t, uint8_t v) {
    uint8_t *d = tile(t);
    if (d)
        memset(d, v, 64);
}

static void ramp(int pal, int r, int g, int b) {
    uint16_t *p = sgx->lr_palette(pal);
    if ((!p))
        return;
    for (int c = 0; (c < SGX_LR_COLORS); (c++))
        p[c] = sgx->rgb((unsigned)((((r * 255) / 31) * c) / 127),
                        (unsigned)((((g * 255) / 31) * c) / 127),
                        (unsigned)((((b * 255) / 31) * c) / 127));
}

static void make_patterns(void) {
    fill_tile(T_EMPTY, SGX_LR_TRANSPARENT);
    fill_tile(T_MTN, 70);
    uint8_t *l = tile(T_MTN_L),
            *r = tile(T_MTN_R); // 山の斜面（左上がり・右上がり）
    if ((l && r))
        for (unsigned y = 0; (y < 8u); (y++))
            for (unsigned x = 0; (x < 8u); (x++)) {
                l[((y * 8u) + x)] =
                    (uint8_t)((x >= (7u - y)) ? 90 : SGX_LR_TRANSPARENT);
                r[((y * 8u) + x)] =
                    (uint8_t)((x <= y) ? 90 : SGX_LR_TRANSPARENT);
            }
    fill_tile(T_HILL, 60);
    uint8_t *h = tile(T_HILL_TOP);
    if (h)
        for (unsigned i = 0; (i < 64u); (i++))
            h[i] = (uint8_t)(((i / 8u) < 3u)
                                 ? (((i * 7u) % 5u) ? SGX_LR_TRANSPARENT : 110)
                                 : (110 - ((i / 8u) * 4u)));
    uint8_t *p = tile(T_POST), *q = tile(T_RAIL);
    if ((p && q))
        for (unsigned i = 0; (i < 64u); (i++)) {
            const unsigned x = ((i % 8u)), y = ((i / 8u));
            p[i] = (uint8_t)(((x == 3u) || (x == 4u)) ? (100 - (x * 6u))
                                                      : SGX_LR_TRANSPARENT);
            q[i] =
                (uint8_t)(((y == 2u) || (y == 3u)) ? 90 : SGX_LR_TRANSPARENT);
        }
    for (unsigned k = 0; (k < 8u); (k++))
        fill_tile((T_SKY0 + k), (uint8_t)(30 + (k * 12u)));
    uint8_t *b =
        tile(T_BALL); // 32x32 の玉（オブジェクトは行の順に w x h バイト）
    if (b)
        for (int i = 0; (i < (32 * 32)); (i++)) {
            const int x = (((i % 32) - 16)), y = (((i / 32) - 16)),
                      d = (((x * x) + (y * y)));
            b[i] = (uint8_t)((d >= 256) ? SGX_LR_TRANSPARENT
                                        : (127 - ((d * 100) / 256)));
        }
    // パレット（マップから指せるのは 0〜15）
    ramp(0, 31, 31, 31);
    ramp(1, 12, 20, 31); // 空
    ramp(2, 22, 18, 28); // 山
    ramp(3, 10, 28, 12); // 丘
    ramp(4, 28, 18, 8);  // 柵
    ramp(5, 31, 31, 31);
    ramp(6, 31, 10, 10);
    ramp(7, 31, 24, 4);
    ramp(8, 8, 31, 12);
    ramp(9, 10, 16, 31); // 玉: 優先度 0〜4
}

static void make_maps(void) {
    uint16_t *m0 = sgx->lr_map(0), *m1 = sgx->lr_map(1), *m2 = sgx->lr_map(2),
             *m3 = sgx->lr_map(3);
    if (((((!m0) || (!m1)) || (!m2)) || (!m3)))
        return;
    const uint16_t P = SGX_LR_ME_PAL_SHIFT;
    for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++))
        for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
            const unsigned i = (((ty * SGX_LR_MAP_W) + tx)), row = ((ty % 30u));
            // BG3: 空の帯（すき間つき）
            m3[i] =
                ((((tx % 10u) == 9u)
                      ? T_EMPTY
                      : (uint16_t)((T_SKY0 + ((row * 8u) / 30u)) | (1u << P))));
            // BG2: 山（高さ 6〜14 タイル）
            const int hm =
                ((10 + (int)(4.0 * sin((((2.0 * PI) * tx) / 21.0)))));
            const int top = ((30 - hm));
            m2[i] = ((((int)row > top)
                          ? (uint16_t)(T_MTN | (2u << P))
                          : (((int)row == top)
                                 ? (uint16_t)(((tx & 1u) ? T_MTN_R : T_MTN_L) |
                                              (2u << P))
                                 : T_EMPTY)));
            // BG1: 丘（高さ 4〜8 タイル）
            const int hh =
                ((6 + (int)(2.0 * sin(((((2.0 * PI) * tx) / 13.0) + 1.0)))));
            const int ht = ((30 - hh));
            m1[i] =
                ((((int)row > ht)
                      ? (uint16_t)(T_HILL | (3u << P))
                      : (((int)row == ht) ? (uint16_t)(T_HILL_TOP | (3u << P))
                                          : T_EMPTY)));
            // BG0: 柵（6 列ごとの柱と横木）
            // cppcheck-suppress knownConditionTrueFalse ; row は 0..29（ty % 30）
            const bool rail = ((row == 24u) || (row == 27u));
            m0[i] = ((((row >= 23u) && ((tx % 6u) == 0u))
                          ? (uint16_t)(T_POST | (4u << P))
                          : (rail
                                 ? (uint16_t)(T_RAIL | (4u << P))
                                 : T_EMPTY)));
        }
}

static void set_balls(double t) {
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (int i = 0; (i < SGX_LR_OBJS); (i++))
        o[i].attr = 0;
    for (int pri = 0; (pri < 5); (pri++)) {
        sgx_lr_obj_t *b = (&o[pri]);
        b->x = (int16_t)(144 + (int)(140.0 *
                                     sin(((t * (0.6 + (pri * 0.13))) + pri))));
        b->y = (int16_t)(40 + (pri * 36));
        b->pattern = T_BALL;
        const unsigned pe =
            (((pri < 3) ? ((unsigned)pri << 10)
                        : (SGX_LR_OBJ_PRI_EXT | ((unsigned)(pri - 3) << 10))));
        b->attr = (uint16_t)(((31u | (2u << 8)) | pe) |
                             SGX_LR_OBJ_SHOW); // 高さ 32、幅 32
        b->attr2 = (uint32_t)(5 + pri);
    }
}

static uint8_t wave[256];

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    int mode = 5;
    const char *vgm = "S:/testapp/WTF4CH.vgz";
    for (int i = 1; (i < argc); (i++)) {
        if ((!strcmp(argv[i], "6")))
            mode = 6;
        else if ((!strcmp(argv[i], "5")))
            mode = 5;
        else if (((!strcmp(argv[i], "-vgm")) && ((i + 1) < argc)))
            vgm = argv[(++i)];
    }
    const char *why = sgx->set_mode(
        (((mode == 6) ? SGX_MODE_LR : SGX_MODE_TEXT_LR) | SGX_MODE_LR_BG4));
    if (why) {
        say("lr4demo: ");
        say(why);
        say("\n");
        return 1;
    }
    if ((sgx->lr_planes() < 4)) {
        say("lr4demo: the lowres plane did not open with 4 BG planes\n");
        return 1;
    }
    sgx->set_text_visible((mode != 6));
    make_patterns();
    make_maps();
    for (int i = 0; (i < 256); (i++))
        wave[i] = (uint8_t)(128 + (int)(10.0 * sin((((2.0 * PI) * i) / 64.0))));
    bool on[4] = {true, true, true, true}, raster = false, music = false,
         pause = false;
    if ((mode != 6)) {
        sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));
        sgx->text_puts(
            1, 0,
            "LR4DEMO  BG 4 planes / priorities 0-4   1-4: BG  r: raster  m: VGM  p: pause  q: quit",
            (SGX_T_BG_TRANS | SGX_T_FG(15)));
    }
    sgx_video_info_t v0;
    sgx->video_info((&v0));
    uint32_t last_log = sgx->ms(), frame = 0, phase = 0;
    double t = 0.0;
    uint16_t sx[4] = {0, 0, 0, 0};
    for (;;) {
        if (sgx->stop_requested())
            break;
        const int k = sgx->key(false);
        if ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)))
            break;
        if (((k >= '1') && (k <= '4')))
            on[(k - '1')] = (!on[(k - '1')]);
        if (((k == 'p') || (k == 'P')))
            pause = (!pause);
        if (((k == 'r') || (k == 'R'))) {
            raster = (!raster);
            if ((!raster))
                sgx->raster_clear();
        }
        if (((k == 'm') || (k == 'M'))) {
            if (music) {
                sgx->music_stop();
                music = false;
            } else
                music = ((sgx->music_play(vgm, SGX_MUSIC_LOOP) == 0));
        }
        if ((!pause)) {
            frame++;
            t += ((1.0 / 60.0));
            sx[0] = (uint16_t)(sx[0] + 2u); // 手前ほど速く
            sx[1] = (uint16_t)(sx[1] + 1u);
            if (((frame % 2u) == 0u))
                sx[2]++;
            if (((frame % 4u) == 0u))
                sx[3]++;
            set_balls(t);
        }
        for (int p = 0; (p < 4); (p++))
            sgx->lr_bg_set(p, on[p], (uint16_t)(sx[p] & 511u), 0);
        sgx->lr_ctrl()->obj = true;
        sgx->lr_commit();
        if (raster)
            sgx->raster_wave(2, wave, 256, (int)((phase++) & 255u));
        if ((mode != 6)) {
            char b[96];
            snprintf(
                b, sizeof b,
                " BG0:%s BG1:%s BG2:%s BG3:%s  raster:%s  VGM:%s  %s      ",
                (on[0] ? "on " : "off"), (on[1] ? "on " : "off"),
                (on[2] ? "on " : "off"), (on[3] ? "on " : "off"),
                (raster ? "on " : "off"), (music ? "on " : "off"),
                (pause ? "pause" : ""));
            sgx->text_puts(0, 28, b, (SGX_T_BG_TRANS | SGX_T_FG(14)));
        }
        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            char b[200];
            snprintf(
                b, sizeof b,
                "LR4DEMO mode=%d bg=%d%d%d%d raster=%d vgm=%d pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu recover=+%lu min_ready=%lu idle=%lu.%lu%%",
                mode, on[0], on[1], on[2], on[3], raster, music,
                (unsigned long)cs.pair_max_us[0],
                (unsigned long)cs.pair_max_us[1],
                (unsigned long)(v.underrun - v0.underrun),
                (unsigned long)(v.fifo_stall - v0.fifo_stall),
                (unsigned long)(v.recover - v0.recover),
                (unsigned long)cs.min_ready,
                (unsigned long)(cs.idle_pct_x10 / 10u),
                (unsigned long)(cs.idle_pct_x10 % 10u));
            log_line(b);
            if ((mode != 6)) {
                b[80] = 0;
                sgx->text_puts(0, 27, (b + 8), (SGX_T_BG_TRANS | SGX_T_FG(11)));
            }
        }
        sgx->wait_frames(1);
    }
    if (music)
        sgx->music_stop();
    sgx->raster_clear();
    return 0;
}
