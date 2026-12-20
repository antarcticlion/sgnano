// 画面モード 8・9（ローレゾ BG0 の SNES Mode 7 風アフィン面）のテスト用アプリ（SGX ABI 5.23、2026-11-29、α3）。
//
//   TESTAPP_MODE=8 -> mode8.sgx（テキスト + ローレゾ + M7）
//   TESTAPP_MODE=9 -> mode9.sgx（ローレゾのみ + M7。引数 "15k" で 15kHz ネイティブも指定可）
//
// キー:
//   d = 2D 回転・拡大縮小 <-> 3D 遠近法フロア（走査線ごとの lr_m7_set_line）切替
//   o = 範囲外の扱い（WRAP <-> TRANSPARENT）切替
//   p = 一時停止 / 再開
//   q / ESC = 終了
// 2 秒ごとに UART ログへ「MODE8/9 ... pair_max=... underrun=+... fifo_stall=+...」を出力する。
#ifndef TESTAPP_MODE
#define TESTAPP_MODE 8
#endif
#ifndef TESTAPP_MUSIC
#define TESTAPP_MUSIC 0
#endif
#include "sgx_api.h"
#include "tdata.h"
#if TESTAPP_MUSIC
#include "tmusic.h"
#endif
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

#if !TESTAPP_MUSIC
static void smf_start(void) {
    static const char *const names[] = {"WTF4CH.mid", "WTF4CH.MID",
                                        "S:/testapp/WTF4CH.mid",
                                        "A:/testapp/WTF4CH.mid"};
    for (unsigned i = 0; (i < (sizeof names / sizeof names[0])); (i++)) {
        sgx_stat_t st;
        if ((((sgx->stat(names[i], (&st)) != SGX_OK) || st.is_dir) ||
             (st.size == 0u)))
            continue;
        void *buf = sgx->psram_alloc(st.size, 4);
        uint32_t got = 0;
        if ((!buf))
            return;
        if (((sgx->read_file(names[i], buf, st.size, (&got)) == SGX_OK) &&
             (got > 0u))) {
            const char *why = NULL;
            sgx->snd_open();
            (void)sgx->seq_play(buf, got, true, (&why));
        }
        sgx->psram_free(buf);
        return;
    }
}
static void smf_key(int c) {
    if ((((c != 'm') && (c != 'M')) || (!sgx->seq_playing())))
        return;
    sgx->seq_pause((!sgx->seq_paused()));
}
#endif

#if TESTAPP_MODE == 9
static void bg1_load_font(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if (((!pat) || (pbytes < (128u * 64u))))
        return;
    for (unsigned code = 0x20u; (code <= 0x7Eu); (code++)) {
        uint8_t *dst = ((pat + (code * 64u)));
        for (unsigned y = 0; (y < 8u); (y++)) {
            const uint8_t r = FONT8[(((code - 0x20u) * 8u) + y)];
            for (unsigned x = 0; (x < 8u); (x++))
                dst[((y * 8u) + x)] = (uint8_t)((r & (0x80u >> x)) ? 127u : 0u);
        }
    }
    uint16_t *p1 = sgx->lr_palette(1), *p2 = sgx->lr_palette(2),
             *p3 = sgx->lr_palette(3);
    const uint16_t bgc = sgx->rgb(12, 18, 44);
    if (p1) {
        p1[0] = bgc;
        p1[127] = sgx->rgb(255, 255, 255);
    } // 白
    if (p2) {
        p2[0] = bgc;
        p2[127] = sgx->rgb(96, 232, 255);
    } // シアン
    if (p3) {
        p3[0] = bgc;
        p3[127] = sgx->rgb(255, 232, 64);
    } // 黄
}

static void bg1_puts(unsigned tx, unsigned ty, const char *s, unsigned pal) {
    uint16_t *m1 = sgx->lr_map(1);
    if (((!m1) || (ty >= 30u)))
        return;
    const uint16_t pa = (uint16_t)((pal & 15u) << SGX_LR_ME_PAL_SHIFT);
    for (unsigned i = 0; (s[i] && ((tx + i) < 40u)); (i++)) {
        const unsigned ch = (unsigned char)s[i];
        const uint16_t tile =
            ((((ch >= 0x20u) && (ch <= 0x7Eu)) ? (uint16_t)ch : 0x20u));
        m1[(((ty * SGX_LR_MAP_W) + tx) + i)] = (uint16_t)(tile | pa);
    }
}
#endif

static void setup_m7_scene(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if ((pat && (pbytes >= (132u * 64u)))) {
        // タイル 0: 8x8 の市松（色 1 と 2）
        for (unsigned y = 0; (y < 8u); (y++))
            for (unsigned x = 0; (x < 8u); (x++))
                pat[(((0u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((((x >> 2) + (y >> 2)) & 1u) ? 2u : 1u);
        // タイル 1: 枠付きブロック（色 3・4）
        for (unsigned y = 0; (y < 8u); (y++))
            for (unsigned x = 0; (x < 8u); (x++)) {
                const bool edge =
                    (((((x == 0u) || (y == 0u)) || (x == 7u)) || (y == 7u)));
                pat[(((1u * 64u) + (y * 8u)) + x)] = (uint8_t)(edge ? 4u : 3u);
            }
        // タイル 2: 透過タイル（BG1/BG2 や背景を見せる用）
        memset((pat + (2u * 64u)), SGX_LR_TRANSPARENT, 64u);
        // タイル 3〜11: スクロール遠景（空・星・雲・山 + 床の窓から見える模様）
        memset((pat + (3u * 64u)), 1u, 64u);
        pat[(((3u * 64u) + (1u * 8u)) + 2u)] = 8u;
        pat[(((3u * 64u) + (5u * 8u)) + 6u)] = 8u;
        memset((pat + (4u * 64u)), 2u, 64u);
        for (unsigned y = 4u; (y < 8u); (y++))
            memset(((pat + (4u * 64u)) + (y * 8u)), 3u, 8u);
        memset((pat + (5u * 64u)), 4u, 64u);
        for (unsigned y = 0; (y < 8u); (y++))
            for (unsigned x = 0; (x < 8u); (x++)) {
                const int dx = (((int)x - 4)), dy = (((int)y - 4));
                pat[(((6u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((((dx * dx) + ((dy * dy) * 2)) <= 12) ? 5u : 3u);
                pat[(((7u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((x >= (7u - y)) ? ((x == (7u - y)) ? 6u : 7u)
                                              : 4u);
                pat[(((8u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((x <= y) ? ((x == y) ? 6u : 7u) : 4u);
                pat[(((9u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((((x + y) & 3u) == 0u) ? 6u : 7u);
                // タイル 10・11: 床の透過窓から見える対角ストライプ・ダイヤ模様
                pat[(((10u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)((((x + y) & 7u) < 2u) ? 10u : 9u);
                pat[(((11u * 64u) + (y * 8u)) + x)] =
                    (uint8_t)(((((x + 8u) - y) & 7u) < 2u) ? 12u : 11u);
            }
        // タイル 128〜131: 16x16 オブジェクト（光る玉、行優先 256 バイト）
        uint8_t *sp = ((pat + (128u * 64u)));
        for (int y = 0; (y < 16); (y++)) {
            for (int x = 0; (x < 16); (x++)) {
                const int dx = ((x - 8)), dy = ((y - 8)),
                          d = (((dx * dx) + (dy * dy)));
                if ((d >= 56)) {
                    sp[((y * 16) + x)] = SGX_LR_TRANSPARENT;
                } else {
                    const int hx = ((x - 5)), hy = ((y - 5)),
                              hd = (((hx * hx) + (hy * hy)));
                    int c = ((127 - (hd * 2)));
                    if ((c < 24))
                        c = 24;
                    if ((c > 127))
                        c = 127;
                    sp[((y * 16) + x)] = (uint8_t)c;
                }
            }
        }
    }

    uint16_t *pal0 = sgx->lr_palette(0);
    if (pal0) {
        pal0[0] = sgx->rgb(0, 0, 0);
        pal0[1] = sgx->rgb(255, 220, 48);  // 黄
        pal0[2] = sgx->rgb(28, 92, 224);   // 青
        pal0[3] = sgx->rgb(216, 56, 56);   // 赤
        pal0[4] = sgx->rgb(248, 248, 248); // 白
    }
    uint16_t *pal4 = sgx->lr_palette(4);
    if (pal4) {
        pal4[0] = sgx->rgb(8, 12, 32);
        pal4[1] = sgx->rgb(10, 18, 52);    // 濃紺の空
        pal4[2] = sgx->rgb(24, 56, 136);   // 青い空（上）
        pal4[3] = sgx->rgb(52, 112, 196);  // 青い空（中）
        pal4[4] = sgx->rgb(128, 188, 240); // 明るい空（水平線付近）
        pal4[5] = sgx->rgb(244, 248, 255); // 雲
        pal4[6] = sgx->rgb(72, 108, 160);  // 山の稜線
        pal4[7] = sgx->rgb(40, 64, 116);   // 山の本体
        pal4[8] = sgx->rgb(255, 248, 180); // 星
        pal4[9] = sgx->rgb(16, 72, 92);    // 深エメラルド（床の下の遠景）
        pal4[10] = sgx->rgb(56, 212, 196); // 明るいシアン帯
        pal4[11] = sgx->rgb(76, 36, 128);  // 深紫
        pal4[12] = sgx->rgb(216, 96, 224); // 明るいマゼンタ帯
    }
    // パレット 5〜8: オブジェクト用の 4 色グラデーション
    static const uint8_t obj_rgb[4][3] = {
        {255, 72, 72}, {72, 248, 112}, {72, 224, 255}, {255, 224, 56}};
    for (int k = 0; (k < 4); (k++)) {
        uint16_t *po = sgx->lr_palette((5 + k));
        if ((!po))
            continue;
        for (int c = 0; (c < SGX_LR_COLORS); (c++)) {
            const int hi = (((c > 100) ? ((c - 100) * 6) : 0));
            int r = ((((obj_rgb[k][0] * c) / 127) + hi));
            int g = ((((obj_rgb[k][1] * c) / 127) + hi));
            int b = ((((obj_rgb[k][2] * c) / 127) + hi));
            if ((r > 255))
                r = 255;
            if ((g > 255))
                g = 255;
            if ((b > 255))
                b = 255;
            po[c] = sgx->rgb((unsigned)r, (unsigned)g, (unsigned)b);
        }
    }

    uint16_t *m0 = sgx->lr_map(0);
    uint16_t *m1 = sgx->lr_map(1);
#if TESTAPP_MODE == 9
    uint16_t *ms = sgx->lr_map(2);
#else
    uint16_t *ms = m1;
#endif
    if (m1) {
        for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); (i++))
            m1[i] = 2u;
    }
    if (ms) {
        const uint16_t p4 = (uint16_t)(4u << SGX_LR_ME_PAL_SHIFT);
        for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
            const int hm = ((1 + (((int)((tx * 3u) % 7u) < 4)
                                      ? (int)((tx * 3u) % 4u)
                                      : (int)(6u - ((tx * 3u) % 7u)))));
            const int top = ((8 - hm));
            for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++)) {
                uint16_t t;
                if ((ty <= 2u))
                    t = 3u;
                else if ((ty <= 4u))
                    t = ((((((tx % 9u) == 2u) && (ty == 3u)) ||
                           (((tx % 11u) == 6u) && (ty == 4u)))
                              ? 6u
                              : 4u));
                else if (((int)ty < top))
                    t = 5u;
                else if (((int)ty == top))
                    t = (((tx & 1u) ? 8u : 7u));
                else if ((ty < 8u))
                    t = 9u;
                else
                    t = (((((tx >> 1) + (ty >> 1)) & 1u) ? 10u : 11u));
                ms[((ty * SGX_LR_MAP_W) + tx)] = (uint16_t)(t | p4);
            }
        }
    }
    if (m0) {
        // 64x64 マップ: 8 タイルごとの格子をタイル 1、その内側 1 周を市松タイル 0、
        // 中央 5x5 を透過タイル 2（吹き抜け窓）にして奥のスクロール BG と重なりを見せる
        for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++)) {
            for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
                const unsigned lx = ((tx & 7u)), ly = ((ty & 7u));
                const bool border = (((((tx == 0u) || (ty == 0u)) ||
                                       (tx == (SGX_LR_MAP_W - 1u))) ||
                                      (ty == (SGX_LR_MAP_H - 1u))));
                const bool grid = (((lx == 0u) || (ly == 0u)));
                const bool hole = ((
                    (((lx >= 2u) && (lx <= 6u)) && (ly >= 2u)) && (ly <= 6u)));
                m0[((ty * SGX_LR_MAP_W) + tx)] =
                    (uint16_t)((border || grid) ? 1u : (hole ? 2u : 0u));
            }
        }
        // BG0 (0,0) を透過タイルにして水平線より上や文字帯で奥の BG を見せる
        m0[0] = 2u;
    }

#if TESTAPP_MODE == 9
    bg1_load_font();
    bg1_puts(0, 0, " MODE 9 M7+BG1 TEXT+BG2 SCROLL+OBJ      ", 1);
    bg1_puts(0, 1, " d:2D/3D o:WRAP/TR m:BGM p:PAUSE q:QUIT ", 2);
    bg1_puts(0, 29, " ABCabc0123456789 !@#$%^&*()_+-= []{}   ", 2);
#endif

    sgx_lr_obj_t *o = sgx->lr_oam();
    if (o) {
        for (int i = 0; (i < SGX_LR_OBJS); (i++))
            o[i].attr = 0;
        for (int i = 0; (i < 8); (i++)) {
            const int pri = (((i < 6) ? ((TESTAPP_MODE == 9) ? 3 : 2) : 1));
            const unsigned pe =
                (((pri < 3)
                      ? ((unsigned)pri << 10)
                      : (SGX_LR_OBJ_PRI_EXT | ((unsigned)(pri - 3) << 10))));
            o[i].pattern = 128u;
            o[i].attr =
                (uint16_t)(((15u | (1u << 8)) | pe) | SGX_LR_OBJ_SHOW); // 16x16
            o[i].attr2 = (uint32_t)(5 + (i & 3));
            o[i].x = 160;
            o[i].y = 120;
        }
    }

    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = true;
    c->bg[1] = true;
    c->obj = true;
    c->sx[0] = ((c->sy[0] = 0));
    c->sx[1] = ((c->sy[1] = 0));
#if TESTAPP_MODE == 9
    sgx->lr_bg_set(2, true, 0, 0);
#endif
    sgx->lr_commit();
}

static void update_objs_and_scroll(bool persp, double angle, uint32_t frame) {
    sgx_lr_obj_t *o = sgx->lr_oam();
    if (o) {
        const double t = (((double)frame * 0.04));
        for (int i = 0; (i < 6); (i++)) {
            const double ph = ((t + ((double)i * 1.0472)));
            o[i].x = (int16_t)(152 + (int)(116.0 * cos(ph)));
            o[i].y = (int16_t)(132 + (int)(54.0 * sin((ph * 1.3))));
        }
        for (int i = 6; (i < 8); (i++)) {
            const double ph = (((t * 0.7) + ((double)(i - 6) * 3.1416)));
            o[i].x = (int16_t)(152 + (int)(128.0 * sin(ph)));
            o[i].y = (int16_t)(46 + (int)(26.0 * cos((ph * 1.5))));
        }
    }
    const uint16_t sx = ((
        persp ? (uint16_t)(((int)(angle * 162.9747) + (int)(frame / 2u)) & 511)
              : (uint16_t)(frame & 511u)));
#if TESTAPP_MODE == 9
    sgx->lr_bg_set(2, true, sx, 0);
#else
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->sx[1] = sx;
#endif
    sgx->lr_commit();
}

static void update_m7(bool persp, double angle, double pos_x, double pos_y) {
    if ((!persp)) {
        // 2D 回転・拡大縮小（SNES 式: 画面中央 (160,120) を軸に回転）
        const double scale = ((0.75 + (0.25 * sin((angle * 0.7)))));
        const int32_t ca = (int32_t)((cos(angle) * 256.0) / scale);
        const int32_t sa = (int32_t)((sin(angle) * 256.0) / scale);
        sgx->lr_m7_set_matrix(ca, (-sa), sa, ca, 160, 120, 0, 0);
#if TESTAPP_MODE == 9
        // 上 2 行 (0..15)・下 3 行 (216..239) を BG0(0,0)=透過タイルに向けて BG1 の文字を見せる
        for (int L = 0; (L < 16); (L++))
            sgx->lr_m7_set_line(L, 0, 0, 0, 0);
        for (int L = 216; (L < 240); (L++))
            sgx->lr_m7_set_line(L, 0, 0, 0, 0);
#endif
        sgx->lr_m7_commit();
        return;
    }
    // 3D 遠近法フロア: 水平線より上 (L < 64) は遠くへ飛ばし、L = 64..239 を遠近投影
    const double ca = cos(angle), sa = sin(angle);
    const double cam_h = 48.0;
    const double focal = 140.0;
    for (int L = 0; (L < 240); (L++)) {
#if TESTAPP_MODE == 9
        if (((L < 16) || (L >= 216))) {
            sgx->lr_m7_set_line(L, 0, 0, 0, 0);
            continue;
        }
#endif
        if ((L < 64)) {
            sgx->lr_m7_set_line(L, 0, 0, 0, 0);
            continue;
        }
        const double z = (((cam_h * focal) / (double)(L - 56)));
        const double step = ((z / focal));
        const double du = ((ca * step));
        const double dv = ((sa * step));
        // 画面中央 (x=160) の前方に z 進んだ点から左端 (x=0) へ戻る
        const double cx = ((pos_x + ((-sa) * z)));
        const double cy = ((pos_y + ((ca)*z)));
        const double u0 = ((cx - (du * 160.0)));
        const double v0 = ((cy - (dv * 160.0)));
        sgx->lr_m7_set_line(L, (int32_t)(u0 * 256.0), (int32_t)(v0 * 256.0),
                            (int32_t)(du * 256.0), (int32_t)(dv * 256.0));
    }
    sgx->lr_m7_commit();
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    unsigned mode_arg =
        (((TESTAPP_MODE == 9) ? (SGX_MODE_LR_M7 | SGX_MODE_LR_BG3)
                              : SGX_MODE_TEXT_LR_M7));
#if TESTAPP_MUSIC == 2
    mode_arg |= SGX_MODE_LR_SMALL; // VGM 合成の貸出区画を守ってローレゾ面を開く
#endif
    for (int i = 1; (i < argc); (i++)) {
        if (((!strcmp(argv[i], "15k")) && (TESTAPP_MODE == 9)))
            mode_arg |= SGX_MODE_FREQ_15K;
        else if ((!strcmp(argv[i], "24k")))
            mode_arg |= SGX_MODE_FREQ_24K;
    }
    const char *why = sgx->set_mode((int)mode_arg);
    if (why) {
        say("mode8/9: ");
        say(why);
        say("\n");
        return 1;
    }
    sgx->set_text_visible((TESTAPP_MODE != 9));
    setup_m7_scene();
#if TESTAPP_MUSIC
    tm_start();
#else
    smf_start();
#endif

    bool persp = true; // mode8 / mode9 とも 3D 床から開始
    bool pause = false;
    int over = SGX_LR_M7_WRAP;
    sgx->lr_m7_set_over(over);

    if ((TESTAPP_MODE != 9)) {
        sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));
        sgx->text_puts(
            1, 0,
            "MODE 8  M7+BG1 scroll+OBJ   d:2D/3D  o:wrap/tr  m:BGM  p:pause  q:quit",
            (SGX_T_BG_TRANS | SGX_T_FG(15)));
        sgx->text_puts(
            1, 1,
            "sgnano  ABCabc012  \xef\xbd\xb1\xef\xbd\xb2\xef\xbd\xb3\xef\xbd\xb4\xef\xbd\xb5  \xe3\x81\x82\xe3\x81\x84\xe3\x81\x86\xe6\xbc\xa2\xe5\xad\x97\xef\xbc\xa1\xef\xbc\xa2\xef\xbc\xa3",
            (SGX_T_BG_TRANS | SGX_T_FG(11)));
    }

    sgx_video_info_t v0;
    sgx->video_info((&v0));
    double angle = 0.0, px = 256.0, py = 256.0;
    uint32_t frame = 0;
    uint32_t last_log = sgx->ms();
    bool ui_dirty = true;
    update_objs_and_scroll(persp, angle, frame);

    for (;;) {
        if (sgx->stop_requested())
            break;
        int k = sgx->key(false);
        if ((k >= 0)) // UART からのキーも同じに扱う（遠隔の測定で d・o を送る）
            k &= (~SGX_KEY_UART);
        if ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)))
            break;
        if (((k == 'p') || (k == 'P'))) {
            pause = (!pause);
            ui_dirty = true;
        }
        if (((k == 'd') || (k == 'D'))) {
            persp = (!persp);
            ui_dirty = true;
        }
        if (((k == 'o') || (k == 'O'))) {
            over = (((over == SGX_LR_M7_WRAP) ? SGX_LR_M7_TRANSPARENT
                                              : SGX_LR_M7_WRAP));
            sgx->lr_m7_set_over(over);
            ui_dirty = true;
        }
#if TESTAPP_MUSIC
        tm_key(k);
#else
        smf_key(k);
#endif
        if (((k == 'm') || (k == 'M')))
            ui_dirty = true;
        if ((!pause)) {
            frame++;
            angle += ((persp ? 0.008 : 0.014));
            if (persp) {
                px += (((-sin(angle)) * 1.5));
                py += ((cos(angle) * 1.5));
            }
            update_m7(persp, angle, px, py);
            update_objs_and_scroll(persp, angle, frame);
        }
        if (ui_dirty) {
            ui_dirty = false;
            const char *bgm = (((TESTAPP_MUSIC == 2)
                                    ? "VGM"
                                    : ((TESTAPP_MUSIC == 1) ? "MP3" : "SMF")));
            char st[64];
            snprintf(st, sizeof st, " %s  over=%-5s  BGM=%s  %s         ",
                     (persp ? "3D" : "2D"), (over ? "trans" : "wrap"), bgm,
                     (pause ? "PAUSE" : "RUN  "));
#if TESTAPP_MODE == 9
            bg1_puts(0, 27, st, 3);
#else
            sgx->text_puts(1, 26, st, (SGX_T_BG_TRANS | SGX_T_FG(10)));
#endif
        }
        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            char b[192];
            snprintf(
                b, sizeof b,
                "MODE%d %s over=%s pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu recover=+%lu min_ready=%lu idle=%lu.%lu%%\n",
                TESTAPP_MODE, (persp ? "3D" : "2D"), (over ? "trans" : "wrap"),
                (unsigned long)cs.pair_max_us[0],
                (unsigned long)cs.pair_max_us[1],
                (unsigned long)(v.underrun - v0.underrun),
                (unsigned long)(v.fifo_stall - v0.fifo_stall),
                (unsigned long)(v.recover - v0.recover),
                (unsigned long)cs.min_ready,
                (unsigned long)(cs.idle_pct_x10 / 10u),
                (unsigned long)(cs.idle_pct_x10 % 10u));
            log_line(b);
#if TESTAPP_MODE == 9
            char s2[48];
            snprintf(s2, sizeof s2,
                     " pair=%lu/%luus ur=+%lu st=+%lu rdy=%lu       ",
                     (unsigned long)cs.pair_max_us[0],
                     (unsigned long)cs.pair_max_us[1],
                     (unsigned long)(v.underrun - v0.underrun),
                     (unsigned long)(v.fifo_stall - v0.fifo_stall),
                     (unsigned long)cs.min_ready);
            bg1_puts(0, 28, s2, 1);
#else
            b[78] = 0;
            sgx->text_puts(1, 27, b, (SGX_T_BG_TRANS | SGX_T_FG(14)));
#endif
        }
        sgx->wait_frames(1);
    }
#if TESTAPP_MUSIC
    sgx->music_stop();
#else
    sgx->seq_stop();
#endif
    return 0;
}
