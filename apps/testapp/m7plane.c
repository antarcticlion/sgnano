// M7 のアフィン面を BG0〜BG3 から選ぶ試験（画面モード 8、4 面。SGX ABI 5.31、2026-12-03）。
//
// 4 面のそれぞれに横帯（56 画素）を持たせ、選んだ面だけを回転・拡大する。ほかの面は
// そのままなので、どの面がアフィン変換されているか目で見て分かる。
//   M7PLANE 0..3 : アフィン変換する面（キー 0〜3 でも切替）
//   a            : 回転・拡大を止める / 動かす
//   q / ESC      : 終わり
// 2 秒ごとに UART へ「M7PLANE plane=... pair_max=... underrun=+... fifo_stall=+...」を出す。
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

static void setup(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if ((!pat) || (pbytes < (2u * 64u)))
        return;
    // タイル 0: 市松（色 1・2）。タイル 1: 透過
    for (unsigned y = 0; (y < 8u); (y++))
        for (unsigned x = 0; (x < 8u); (x++))
            pat[((y * 8u) + x)] = (uint8_t)((((x >> 1) + (y >> 1)) & 1u) ? 2u : 1u);
    memset((pat + 64u), SGX_LR_TRANSPARENT, 64u);

    static const uint8_t rgb[4][6] = {
        {255, 220, 48, 20, 20, 80},   // 黄
        {64, 232, 255, 10, 50, 60},   // シアン
        {255, 96, 224, 70, 10, 60},   // マゼンタ
        {112, 255, 112, 10, 60, 20},  // 緑
    };
    for (unsigned p = 0; (p < 4u); p++) {
        uint16_t *pal = sgx->lr_palette((int)p);
        if (!pal)
            continue;
        pal[0] = sgx->rgb(0, 0, 0);
        pal[1] = sgx->rgb(rgb[p][0], rgb[p][1], rgb[p][2]);
        pal[2] = sgx->rgb(rgb[p][3], rgb[p][4], rgb[p][5]);
    }

    // 面 p はタイル行 7p..7p+6 だけ不透明（画面 y=56p..56p+55）。ほかは透過。
    for (unsigned p = 0; (p < 4u); p++) {
        uint16_t *m = sgx->lr_map((int)p);
        if (!m)
            continue;
        const uint16_t transparent =
            (uint16_t)(1u | ((uint16_t)p << SGX_LR_ME_PAL_SHIFT));
        const uint16_t band =
            (uint16_t)(0u | ((uint16_t)p << SGX_LR_ME_PAL_SHIFT));
        for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty++))
            for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx++))
                m[((ty * SGX_LR_MAP_W) + tx)] =
                    (((ty >= (7u * p)) && (ty < (7u * (p + 1u)))) ? band
                                                                 : transparent);
        (void)sgx->lr_bg_set((int)p, true, 0, 0);
    }
    sgx->lr_commit();
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    const char *why = sgx->set_mode(SGX_MODE_OFF | SGX_MODE_CLOSE_PLANES);
    if (!why)
        why = sgx->set_mode(SGX_MODE_TEXT_LR_M7 | SGX_MODE_LR_BG4);
    if (why) {
        say("m7plane: ");
        say(why);
        say("\n");
        return 1;
    }
    if (sgx->lr_planes() < 4) {
        say("m7plane: the lowres plane did not open with 4 BG planes\n");
        return 1;
    }
    setup();

    unsigned plane = 0;
    bool anim = true;
    double angle = 0.0;
    sgx->lr_m7_set_plane((int)plane);
    sgx->lr_m7_commit();

    sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));
    sgx->text_puts(
        1, 0,
        "M7PLANE  0-3: affine BG   a: animate   q: quit     affine plane = 0",
        (SGX_T_BG_TRANS | SGX_T_FG(15)));

    sgx_video_info_t v0;
    sgx->video_info((&v0));
    uint32_t last_log = sgx->ms();

    for (;;) {
        if (sgx->stop_requested())
            break;
        const int k = (sgx->key(false) & 0x7FFF);
        if (((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC))
            break;
        if (((k >= '0') && (k <= '3'))) {
            plane = (unsigned)(k - '0');
            sgx->lr_m7_set_plane((int)plane);
            sgx->lr_m7_commit();
            char b[96];
            snprintf(b, sizeof b,
                     "M7PLANE  0-3: affine BG   a: animate   q: quit     affine plane = %u          ",
                     plane);
            sgx->text_puts(1, 0, b, (SGX_T_BG_TRANS | SGX_T_FG(15)));
        }
        if (((k == 'a') || (k == 'A')))
            anim = (!anim);

        if (anim)
            angle += 0.012;
        const double scale = (0.8 + (0.2 * sin((angle * 0.7))));
        const int32_t ca = (int32_t)((cos(angle) * 256.0) / scale);
        const int32_t sa = (int32_t)((sin(angle) * 256.0) / scale);
        sgx->lr_m7_set_matrix(ca, (-sa), sa, ca, 160, 120, 0, 0);
        sgx->lr_m7_commit();

        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            char b[192];
            snprintf(b, sizeof b,
                     "M7PLANE plane=%u pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu min_ready=%lu\n",
                     plane, (unsigned long)cs.pair_max_us[0],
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
