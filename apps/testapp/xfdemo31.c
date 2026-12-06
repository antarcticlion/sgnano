// 画面モード 8（テキスト + ローレゾ M7 + BG4、31kHz）のデモ（2026-12-03、SGX ABI 5.31/5.32）。
//
//   BG3（奥）: 星の帯
//   BG2      : 山並み（横に流れる）
//   BG1      : 雲（横に流れる）＋ 状態の文字（8x8 フォント）
//   BG0（手前）: M7 のアフィン面。mode9.sgx 風の 3D 遠近法の太いグリッド（升の内側は透過）
//   オブジェクト: バナーの星（32x32）。それぞれ中央を軸に回転・拡大しながら、画面を回る。
//   +/- で 0〜16 個に増減できる
//
// キー:
//   b     : M7 のアフィン面を BG0 -> BG1 -> BG2 -> BG3 -> BG0 と切り替える
//   d     : 動きを止める / 動かす
//   o     : M7 の範囲外を wrap <-> transparent
//   +/-   : オブジェクトの数を増やす / 減らす（0〜16）
//   q/ESC : 終わり
// 2 秒ごとに UART へ「XFDEMO31 plane=.. obj=4 pair_max=... underrun=+...」を出す。
#include "sgx_api.h"
#include "tdata.h"
#ifndef __in_flash
#define __in_flash(x)
#endif
#include "../../src/app/banner_objs.inc"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MAX_OBJ 16u // オブジェクトの数の上限（+/- で 0〜16）

extern const sgx_api_t *sgx;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

enum {
    T_FLOOR = 0,
    T_EMPTY = 512, // 512 = パターン数の上限（32KB/64B）。範囲外なので全画素透過（描画の速い道を通る）
    T_EDGE = 2,
    T_STAR = 3,
    T_CLOUD = 4,
    T_MTN = 5,
    T_MTN_TOP = 6,
    T_SKY = 7,
    T_STAR32 = 128, // 128..143（バナーの星 32x32）
    T_FONT = 32 // 32..126（8x8 フォント ' '..'~'）
};

static void set_tile(uint8_t *pat, unsigned t, uint8_t v) {
    memset((pat + (t * 64u)), v, 64u);
}

static void make_patterns(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if ((!pat) || (pbytes < (32u * 64u)))
        return;
    // 床: グリッドの線（色 1）、地平線の縁: 色 3
    set_tile(pat, T_FLOOR, 1u);
    set_tile(pat, T_EDGE, 3u);
    // 星: 暗い空（色 1）に白（色 2）を少し
    set_tile(pat, T_STAR, 1u);
    for (unsigned i = 0; (i < 7u); (i++)) {
        const unsigned p = (((i * 37u) + 11u) % 64u);
        pat[((T_STAR * 64u) + p)] = 2u;
    }
    // 雲: 透過の上に 6・7
    for (unsigned i = 0; (i < 64u); (i++)) {
        const unsigned x = (i & 7u), y = (i >> 3);
        uint8_t c = SGX_LR_TRANSPARENT;
        if (((y >= 2u) && (y <= 4u)) &&
            ((x + ((y == 2u) ? 2u : 0u)) < 7u))
            c = (uint8_t)(((x + y) & 1u) ? 1u : 2u);
        pat[((T_CLOUD * 64u) + i)] = c;
    }
    // 山: 1（本体）と 2（稜線）
    set_tile(pat, T_MTN, 1u);
    for (unsigned i = 0; (i < 64u); (i++)) {
        const unsigned x = (i & 7u), y = (i >> 3);
        pat[((T_MTN_TOP * 64u) + i)] =
            (uint8_t)((((x + y) & 3u) == 0u) ? 2u : 1u);
    }
    set_tile(pat, T_SKY, 1u);
    // BG0〜3 のパレット（カラフルに）
    static const uint8_t bgp[4][9] = {
        {0, 200, 220, 30, 90, 220, 255, 210, 80},   // 床（シアン/青/温かい縁）
        {40, 60, 200, 255, 255, 255, 160, 210, 255}, // 空（藍/白い星/薄い青）
        {110, 50, 200, 200, 150, 255, 80, 40, 160},  // 山（紫）
        {245, 250, 255, 200, 230, 255, 150, 190, 230} // 雲（白）
    };
    for (unsigned p = 0; (p < 4u); p++) {
        uint16_t *pal = sgx->lr_palette((int)p);
        if (!pal)
            continue;
        pal[0] = sgx->rgb(0, 0, 0);
        pal[1] = sgx->rgb(bgp[p][0], bgp[p][1], bgp[p][2]);
        pal[2] = sgx->rgb(bgp[p][3], bgp[p][4], bgp[p][5]);
        pal[3] = sgx->rgb(bgp[p][6], bgp[p][7], bgp[p][8]);
    }
    // 起動バナーの星（32x32 の 0 番）をタイル 128 に写す
    memcpy((pat + (T_STAR32 * 64u)),
           (&banner_obj_pattern[BANNER_OBJ_UNIT_32 * 64u]), 1024u);
    // パレット 4: バナーの星の色（127 色）
    uint16_t *sp = sgx->lr_palette(4);
    if (sp) {
        for (unsigned c = 0; (c < BANNER_OBJ_COLORS); c++) {
            const unsigned r =
                ((((unsigned)banner_obj_pal[c][0] * 255u) + 15u) / 31u);
            const unsigned g =
                ((((unsigned)banner_obj_pal[c][1] * 255u) + 15u) / 31u);
            const unsigned b =
                ((((unsigned)banner_obj_pal[c][2] * 255u) + 15u) / 31u);
            sp[c] = sgx->rgb(r, g, b);
        }
        sp[127] = sgx->rgb(255, 255, 255);
    }
    uint16_t *pt = sgx->lr_palette(8);
    if (pt) {
        pt[0] = sgx->rgb(0, 0, 0);
        pt[127] = sgx->rgb(255, 255, 255);
    }
}

// 8x8 フォントを BG1 用のタイル 32..126 に置く（' '..'~'）。
// 背景は透過（0x80）、字は色 127。パレット 8 の 127 を白にする。
static void bg1_load_font(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if ((!pat) || (pbytes < ((T_FONT + 95u) * 64u)))
        return;
    for (unsigned ch = 0; (ch < 95u); (ch++)) {
        uint8_t *dst = (pat + ((T_FONT + ch) * 64u));
        for (unsigned y = 0; (y < 8u); (y++)) {
            const uint8_t r = FONT8[((ch * 8u) + y)];
            for (unsigned x = 0; (x < 8u); (x++))
                dst[((y * 8u) + x)] =
                    (uint8_t)((r & (0x80u >> x)) ? 127u
                                                 : SGX_LR_TRANSPARENT);
        }
    }
}

// BG1 の (tx, ty) へ 40 桁ぶん書く（足りない所は空白で消す）。
static void bg1_puts(unsigned tx, unsigned ty, const char *s, unsigned pal) {
    uint16_t *m = sgx->lr_map(1);
    if ((!m) || (ty >= SGX_LR_MAP_H))
        return;
    for (unsigned i = 0; (((tx + i) < 40u) && ((tx + i) < SGX_LR_MAP_W));
         i++) {
        unsigned ch = (unsigned char)s[i];
        if ((ch < 0x20u) || (ch > 0x7Eu))
            ch = 0x20u;
        const uint16_t tile = (uint16_t)(T_FONT + (ch - 0x20u));
        m[((ty * SGX_LR_MAP_W) + tx + i)] =
            (uint16_t)(tile | ((uint16_t)pal << SGX_LR_ME_PAL_SHIFT));
    }
}

static void make_maps(void) {
    // BG0: 上半分は透過、下半分は太いグリッド（升の内側は透過で BG1〜3 が見える）
    const unsigned cell = 8u, line = 2u;
    uint16_t *m0 = sgx->lr_map(0);
    if (m0) {
        for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++))
            for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
                uint16_t t = T_EMPTY;
                if (ty == 30u)
                    t = T_EDGE; // 地平線
                else if ((ty > 30u) &&
                         (((tx % cell) < line) || ((ty % cell) < line)))
                    t = T_FLOOR; // グリッドの線
                m0[((ty * SGX_LR_MAP_W) + tx)] =
                    (uint16_t)(t | (0u << SGX_LR_ME_PAL_SHIFT));
            }
    }
    // BG1: 雲（ところどころ）
    uint16_t *m1 = sgx->lr_map(1);
    if (m1) {
        for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++))
            for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
                const bool cloud =
                    (((ty >= 3u) && (ty <= 6u)) &&
                     ((((tx + (ty * 3u)) % 11u) < 4u)));
                m1[((ty * SGX_LR_MAP_W) + tx)] =
                    (uint16_t)((cloud ? T_CLOUD : T_EMPTY) |
                               (3u << SGX_LR_ME_PAL_SHIFT));
            }
    }
    // BG2: 山並み（上は透過）
    uint16_t *m2 = sgx->lr_map(2);
    if (m2) {
        for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
            const unsigned top = (28u + ((tx * 7u) % 5u));
            for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++)) {
                uint16_t t = T_EMPTY;
                if (ty > top)
                    t = T_MTN;
                else if (ty == top)
                    t = T_MTN_TOP;
                m2[((ty * SGX_LR_MAP_W) + tx)] =
                    (uint16_t)(t | (2u << SGX_LR_ME_PAL_SHIFT));
            }
        }
    }
    // BG3: 星（全面）
    uint16_t *m3 = sgx->lr_map(3);
    if (m3) {
        for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); i++)
            m3[i] = (uint16_t)(T_STAR | (1u << SGX_LR_ME_PAL_SHIFT));
    }
}

static void setup_objects(unsigned n) {
    for (unsigned i = 0; (i < SGX_LR_OBJS); i++) {
        sgx_lr_obj_t *o = (&sgx->lr_oam()[i]);
        if (i >= n) {
            o->attr = 0;
            continue;
        }
        o->pattern = T_STAR32;
        o->attr = (uint16_t)(((31u) | (2u << 8)) |
                             (SGX_LR_OBJ_PRI_EXT | (1u << 10)) |
                             SGX_LR_OBJ_SHOW); // 32x32、優先度 4
        o->attr2 = 4; // バナーの星のパレット
        o->x = 0;
        o->y = 0;
        sgx->lr_obj_set_transform((int)i, 0, 0);
    }
}

// mode9.sgx と同じ 3D 遠近法フロア。水平線 (L < 64) は透過、下を遠近投影する。
static void update_m7(uint32_t frame, bool pause) {
    static double pos_x = 256.0, pos_y = 260.0;
    const double ang = ((double)frame * 0.002);
    const double ca = cos(ang), sa = sin(ang);
    if (!pause) {
        pos_x += (-sa * 1.2);
        pos_y += (ca * 1.2);
    }
    const double cam_h = 48.0, focal = 140.0;
    for (int L = 0; (L < 240); L++) {
        if (L < 64) {
            sgx->lr_m7_set_line(L, 0, 0, 0, 0);
            continue;
        }
        const double z = ((cam_h * focal) / (double)(L - 56));
        const double step = (z / focal);
        const double du = (ca * step), dv = (sa * step);
        const double cx = (pos_x + (-sa * z));
        const double cy = (pos_y + (ca * z));
        const double u0 = (cx - (du * 160.0));
        const double v0 = (cy - (dv * 160.0));
        sgx->lr_m7_set_line(L, (int32_t)(u0 * 256.0),
                            (int32_t)(v0 * 256.0),
                            (int32_t)(du * 256.0),
                            (int32_t)(dv * 256.0));
    }
}

static void update_scene(uint32_t frame, unsigned affine_plane, unsigned n,
                         bool pause) {
    // BG のスクロール（BG0 は M7 のときは表が正）
    for (unsigned p = 1; (p < 4u); p++)
        (void)sgx->lr_bg_set((int)p, true,
                             (uint16_t)(((pause ? 0u : frame) * (1u + p)) & 511u),
                             (uint16_t)(((pause ? 0u : frame) / 2u + p * 17u) & 511u));
    // M7: mode9.sgx と同じ 3D 遠近法フロア（走査線ごとの lr_m7_set_line）
    update_m7(frame, pause);
    sgx->lr_m7_set_plane((int)affine_plane);
    sgx->lr_m7_commit();
    // 玉: 中央の周りを回りながら、自分も回転・拡大する
    for (unsigned i = 0; (i < n); (i++)) {
        sgx_lr_obj_t *o = (&sgx->lr_oam()[i]);
        const float ph = ((((float)i * 6.2831853f) / (float)n) +
                          ((pause ? 0.0f : (float)frame) * 0.018f));
        o->x = (int16_t)(160 + (int)(105.0f * cosf(ph)) - 16);
        o->y = (int16_t)(120 + (int)(60.0f * sinf((ph * 1.3f))) - 16);
        const unsigned rot =
            (pause ? (i * 17u) : (((frame * 2u) + (i * 19u)) % 240u));
        const int scale =
            (pause ? 3641 : (int)(3641.0f * sinf((((float)frame) * 0.02f) +
                                                 ((float)i * 0.7f))));
        sgx->lr_obj_set_transform((int)i, rot, scale);
    }
    sgx->lr_commit();
}

static void show_state(unsigned plane, unsigned n, bool pause, bool over) {
    char b[64];
    snprintf(b, sizeof b, "XFDEMO31 BG%u OBJ=%u/%u %s %s", plane, n,
             MAX_OBJ, (pause ? "STOP" : "RUN "), (over ? "trans" : "wrap"));
    bg1_puts(0, 0, b, 8);
    bg1_puts(0, 1, "b:plane d:pause o:over +/-:obj q:quit", 8);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    // 4 面 + M7 で開くため、いったんローレゾ面を閉じる
    const char *why = sgx->set_mode(SGX_MODE_OFF | SGX_MODE_CLOSE_PLANES);
    if (!why)
        why = sgx->set_mode(SGX_MODE_TEXT_LR_M7 | SGX_MODE_LR_BG4);
    if (why) {
        say("xfdemo: ");
        say(why);
        say("\n");
        return 1;
    }
    if (sgx->lr_planes() < 4) {
        say("xfdemo31: the lowres plane did not open with 4 BG planes\n");
        return 1;
    }
    sgx->set_text_visible(false);
    make_patterns();
    make_maps();
    bg1_load_font();
    unsigned n = 4; // オブジェクトの数（+/- で 0〜16）
    setup_objects(n);
    sgx->lr_ctrl()->bg[0] = true;
    sgx->lr_ctrl()->bg[1] = true;
    sgx->lr_ctrl()->obj = true;
    for (unsigned p = 2; (p < 4u); p++)
        (void)sgx->lr_bg_set((int)p, true, 0, 0);
    sgx->lr_commit();


    unsigned plane = 0;
    bool pause = false;
    bool over = false;
    uint32_t frame = 0;
    sgx_video_info_t v0;
    sgx->video_info((&v0));
    uint32_t last_log = sgx->ms();
    show_state(plane, n, pause, over);

    for (;;) {
        if (sgx->stop_requested())
            break;
        const int k = (sgx->key(false) & 0x7FFF);
        if (((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC))
            break;
        if ((k == 'd') || (k == 'D'))
            pause = (!pause);
        if ((k == 'b') || (k == 'B'))
            plane = ((plane + 1u) % 4u);
        if ((k == 'o') || (k == 'O')) {
            over = (!over);
            sgx->lr_m7_set_over(over ? SGX_LR_M7_TRANSPARENT : SGX_LR_M7_WRAP);
        }
        if ((((k == '+') || (k == '=')) || (k == ';')) && (n < MAX_OBJ)) {
            n++;
            setup_objects(n);
        }
        if (((k == '-') || (k == '_')) && (n > 0u)) {
            n--;
            setup_objects(n);
        }
        if (!pause)
            frame++;
        update_scene(frame, plane, n, pause);
        show_state(plane, n, pause, over);
        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            char b[192];
            snprintf(b, sizeof b,
                     "XFDEMO31 plane=%u obj=%u pause=%u over=%u pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu min_ready=%lu\n",
                     plane, n, pause ? 1u : 0u, over ? 1u : 0u,
                     (unsigned long)cs.pair_max_us[0],
                     (unsigned long)cs.pair_max_us[1],
                     (unsigned long)(v.underrun - v0.underrun),
                     (unsigned long)(v.fifo_stall - v0.fifo_stall),
                     (unsigned long)cs.min_ready);
            log_line(b);
        }
        sgx->wait_frames(1);
    }
    return 0;
}
