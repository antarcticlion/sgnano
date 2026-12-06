// 画面モード 9（ローレゾ M7 + BG4、15kHz 320x240 ネイティブ）のデモ（2026-12-03、SGX ABI 5.31/5.32）。
//
//   BG3（奥）: 星の帯
//   BG2      : 山並み（横に流れる）
//   BG1      : 雲（横に流れる）＋ 状態の文字（8x8 フォント）
//   BG0（手前）: M7 のアフィン面。下半分が市松の床で、上半分は透過（奥の BG が見える）
//   オブジェクト: 12 個の光る玉。それぞれ中央を軸に回転・拡大しながら、画面を回る
//
// キー:
//   b     : M7 のアフィン面を BG0 -> BG1 -> BG2 -> BG3 -> BG0 と切り替える
//   d     : 動きを止める / 動かす
//   o     : M7 の範囲外を wrap <-> transparent
//   q/ESC : 終わり
// 2 秒ごとに UART へ「XFDEMO plane=.. obj=12 pair_max=... underrun=+...」を出す。
#include "sgx_api.h"
#include "tdata.h"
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

enum {
    T_FLOOR = 0,
    T_EMPTY = 1,
    T_EDGE = 2,
    T_STAR = 3,
    T_CLOUD = 4,
    T_MTN = 5,
    T_MTN_TOP = 6,
    T_SKY = 7,
    T_ORB = 16, // 16..19（16x16）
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
    // 床: 市松（色 1・2）、縁: 色 3
    for (unsigned i = 0; (i < 64u); (i++)) {
        const unsigned x = (i & 7u), y = (i >> 3);
        pat[((T_FLOOR * 64u) + i)] =
            (uint8_t)((((x >> 1) + (y >> 1)) & 1u) ? 2u : 1u);
        pat[((T_EDGE * 64u) + i)] = 3u;
    }
    set_tile(pat, T_EMPTY, SGX_LR_TRANSPARENT);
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
    // 16x16 の玉（タイル 16..19）。背景は透過、中心ほど明るい
    uint8_t *orb = (pat + (T_ORB * 64u));
    for (int y = 0; (y < 16); (y++)) {
        for (int x = 0; (x < 16); (x++)) {
            const int dx = (x - 8), dy = (y - 8);
            const int d = ((dx * dx) + (dy * dy));
            if (d >= 56) {
                orb[((y * 16) + x)] = SGX_LR_TRANSPARENT;
            } else {
                int c = (15 - (d / 4));
                if (c < 3)
                    c = 3;
                if ((dx < 0) && (dy < 0) && (d < 18))
                    c = 15; // ハイライト
                orb[((y * 16) + x)] = (uint8_t)c;
            }
        }
    }
    // パレット 0..3（BG 用）と 4..7（玉用）
    static const uint8_t bgp[4][9] = {
        {16, 72, 120, 64, 220, 255, 8, 24, 48}, // 床
        {8, 12, 36, 255, 255, 255, 96, 160, 255}, // 星
        {48, 24, 96, 96, 72, 160, 160, 140, 220}, // 山
        {24, 56, 80, 120, 232, 255, 64, 120, 160}, // 雲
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
    static const uint8_t orb_rgb[4][3] = {
        {255, 220, 48}, {80, 240, 255}, {255, 112, 220}, {120, 255, 120}};
    for (unsigned p = 0; (p < 4u); p++) {
        uint16_t *pal = sgx->lr_palette((int)(4u + p));
        if (!pal)
            continue;
        for (unsigned c = 0; (c < 16u); c++) {
            const unsigned k = (16u + (c * 14u));
            pal[c] = sgx->rgb(
                (unsigned)((orb_rgb[p][0] * k) / 255u),
                (unsigned)((orb_rgb[p][1] * k) / 255u),
                (unsigned)((orb_rgb[p][2] * k) / 255u));
        }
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
    // BG0: 上半分は透過、下半分は市松の床。所々に穴を開けて奥を見せる
    uint16_t *m0 = sgx->lr_map(0);
    if (m0) {
        for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++))
            for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++)) {
                uint16_t t = T_EMPTY;
                if (ty >= 30u) {
                    t = T_FLOOR;
                    if (((ty % 8u) == 3u) && ((tx % 8u) == 3u))
                        t = T_EMPTY; // 床の穴
                    if (ty == 30u)
                        t = T_EDGE;
                }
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
        o->pattern = T_ORB;
        o->attr = (uint16_t)(((15u) | (1u << 8)) |
                             (SGX_LR_OBJ_PRI_EXT | (1u << 10)) |
                             SGX_LR_OBJ_SHOW); // 16x16、優先度 4
        o->attr2 = (uint32_t)(4u + (i & 3u));
        o->x = 0;
        o->y = 0;
        sgx->lr_obj_set_transform((int)i, 0, 0);
    }
}

static void update_scene(uint32_t frame, unsigned affine_plane, unsigned n,
                         bool pause) {
    // BG のスクロール（BG0 は M7 のときは表が正）
    for (unsigned p = 1; (p < 4u); p++)
        (void)sgx->lr_bg_set((int)p, true,
                             (uint16_t)(((pause ? 0u : frame) * (1u + p)) & 511u),
                             (uint16_t)(((pause ? 0u : frame) / 2u + p * 17u) & 511u));
    // M7: 床をゆっくり回転・拡大。中心は画面中央
    const float ang = ((pause ? 0.0f : (float)frame) * 0.006f);
    const float sc = (0.85f + (0.15f * sinf(((float)frame) * 0.011f)));
    const int32_t ca = (int32_t)((cosf(ang) * 256.0f) / sc);
    const int32_t sa = (int32_t)((sinf(ang) * 256.0f) / sc);
    sgx->lr_m7_set_matrix(ca, (-sa), sa, ca, 160, 120,
                          (int32_t)((pause ? 0u : frame) * 2u),
                          (int32_t)((pause ? 0u : frame) / 2u));
    sgx->lr_m7_set_plane((int)affine_plane);
    sgx->lr_m7_commit();
    // 玉: 中央の周りを回りながら、自分も回転・拡大する
    for (unsigned i = 0; (i < n); (i++)) {
        sgx_lr_obj_t *o = (&sgx->lr_oam()[i]);
        const float ph = (((float)i * 0.5235988f) +
                          ((pause ? 0.0f : (float)frame) * 0.018f));
        o->x = (int16_t)(160 + (int)(105.0f * cosf(ph)) - 8);
        o->y = (int16_t)(120 + (int)(60.0f * sinf((ph * 1.3f))) - 8);
        const unsigned rot =
            (pause ? (i * 17u) : (((frame * 2u) + (i * 19u)) % 240u));
        const int scale =
            (pause ? 4096 : (int)(4500.0f * sinf((((float)frame) * 0.02f) +
                                                 ((float)i * 0.7f))));
        sgx->lr_obj_set_transform((int)i, rot, scale);
    }
    sgx->lr_commit();
}

static void show_state(unsigned plane, unsigned n, bool pause, bool over) {
    char b[64];
    snprintf(b, sizeof b, "XFDEMO BG%u OBJ=%u %s %s", plane, n,
             (pause ? "STOP" : "RUN "), (over ? "trans" : "wrap"));
    bg1_puts(0, 0, b, 8);
    bg1_puts(0, 1, "b:plane d:pause o:over q:quit", 8);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    // 4 面 + M7 で開くため、いったんローレゾ面を閉じる
    const char *why = sgx->set_mode(SGX_MODE_OFF | SGX_MODE_CLOSE_PLANES);
    if (!why)
        why = sgx->set_mode(SGX_MODE_LR_M7 | SGX_MODE_LR_BG4 | SGX_MODE_FREQ_15K);
    if (why) {
        say("xfdemo: ");
        say(why);
        say("\n");
        return 1;
    }
    if (sgx->lr_planes() < 4) {
        say("xfdemo: the lowres plane did not open with 4 BG planes\n");
        return 1;
    }
    make_patterns();
    make_maps();
    bg1_load_font();
    const unsigned n = 12;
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
                     "XFDEMO plane=%u obj=%u pause=%u over=%u pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu min_ready=%lu\n",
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
