// オブジェクトの回転・拡大縮小の試験（2026-12-03、SGX ABI 5.32）。
//
// 画面モード 5（テキスト + ローレゾ 1 面）に 64x64 の非対称な絵を 1 個置き、
// 中央を軸に回転・拡大する。キー:
//   r / R : 回転を -/+ 15 段（1 段 1.5 度）
//   s / S : 拡大率を次の値へ（0, 8192, 16384, -8192, -16384, 32767, -32768）
//   a     : 回転の自動を止める / 動かす
//   A     : 拡大率の自動（ダイナミックに ±12000 の範囲を行き来）を止める / 動かす
//   0     : 回転 0・拡大率 0（等倍）に戻す
//   q/ESC : 終わり
// 2 秒ごとに UART へ「OBJXFORM rot=... scale=... pair_max=... underrun=+...」を出す。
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
    if ((!pat) || (pbytes < (66u * 64u)))
        return;
    // タイル 0..63: 64x64 の絵。背景 1、上向きの矢印 2、左上の目印 3、右上の目印 4
    for (unsigned y = 0; (y < 64u); (y++))
        for (unsigned x = 0; (x < 64u); (x++)) {
            uint8_t c = 1;
            if ((x >= 30u) && (x < 34u) && (y >= 8u) && (y < 44u))
                c = 2;
            if ((y >= 8u) && (y < 14u) &&
                (((x + y) >= 34u) && ((x + y) < 42u)))
                c = 2;
            if ((x >= 4u) && (x < 10u) && (y >= 4u) && (y < 10u))
                c = 3;
            if ((x >= 54u) && (x < 60u) && (y >= 4u) && (y < 10u))
                c = 4;
            pat[((y * 64u) + x)] = c;
        }
    // タイル 1 は透過（BG0 の背景）
    memset((pat + 64u), SGX_LR_TRANSPARENT, 64u);
    // BG0 は全部透過
    uint16_t *m = sgx->lr_map(0);
    if (m)
        for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); (i++))
            m[i] = 1u;
    uint16_t *pal = sgx->lr_palette(0);
    if (pal) {
        pal[0] = sgx->rgb(0, 0, 0);
        pal[1] = sgx->rgb(24, 32, 64);    // 濃紺
        pal[2] = sgx->rgb(255, 220, 48);  // 黄（矢印）
        pal[3] = sgx->rgb(64, 232, 255);  // シアン（左上）
        pal[4] = sgx->rgb(255, 96, 224);  // マゼンタ（右上）
    }
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = true;
    c->bg[1] = false;
    c->obj = true;
    sgx->lr_commit();

    sgx_lr_obj_t *o = sgx->lr_oam();
    if (o) {
        for (int i = 0; (i < SGX_LR_OBJS); (i++))
            o[i].attr = 0;
        o[0].x = 128;
        o[0].y = 88;
        o[0].pattern = 0;
        o[0].attr = (uint16_t)(((63u) | (3u << 8)) | SGX_LR_OBJ_SHOW);
        o[0].attr2 = 0;
        sgx->lr_obj_set_transform(0, 0, 0);
    }
}

static void show_state(unsigned rot, int scale, bool auto_rot,
                       bool auto_scale) {
    char b[128];
    snprintf(b, sizeof b,
             "OBJXFORM 64x64 rot=%u scale=%d  rot:%s scale:%s  r/R s/S a A 0 q   ",
             rot, scale, (auto_rot ? "auto" : "stop"),
             (auto_scale ? "auto" : "stop"));
    sgx->text_puts(1, 0, b, (SGX_T_BG_TRANS | SGX_T_FG(15)));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    const char *why =
        sgx->set_mode(SGX_MODE_TEXT_LR | SGX_MODE_LR_ONE_BG);
    if (why) {
        say("objxform: ");
        say(why);
        say("\n");
        return 1;
    }
    setup();

    sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));
    unsigned rot = 0;
    int scale = 0;
    bool auto_rot = true;
    bool auto_scale = false;
    float scale_phase = 0.0f;
    static const int scales[] = {0, 8192, 16384, -8192, -16384, 32767, -32768};
    unsigned si = 0;
    sgx->lr_obj_set_transform(0, rot, scale);
    sgx->lr_commit();
    show_state(rot, scale, auto_rot, auto_scale);

    sgx_video_info_t v0;
    sgx->video_info((&v0));
    uint32_t last_log = sgx->ms();

    for (;;) {
        if (sgx->stop_requested())
            break;
        const int k = (sgx->key(false) & 0x7FFF);
        if (((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC))
            break;
        if ((k == 'r')) {
            rot = ((rot + 225u) % 240u); // -15
            auto_rot = false;
        } else if ((k == 'R')) {
            rot = ((rot + 15u) % 240u);
            auto_rot = false;
        } else if ((k == 's')) {
            si = ((si + 1u) % 7u);
            scale = scales[si];
            auto_scale = false;
        } else if ((k == 'S')) {
            si = ((si + 6u) % 7u);
            scale = scales[si];
            auto_scale = false;
        } else if ((k == 'a')) {
            auto_rot = (!auto_rot);
        } else if ((k == 'A')) {
            auto_scale = (!auto_scale);
            if (auto_scale)
                scale_phase = 0.0f;
        } else if ((k == '0')) {
            rot = 0;
            scale = 0;
            si = 0;
            auto_rot = false;
            auto_scale = false;
            scale_phase = 0.0f;
        }
        if (auto_rot)
            rot = ((rot + 1u) % 240u);
        if (auto_scale) {
            scale_phase += 0.025f;
            if (scale_phase >= 6.2831853f)
                scale_phase -= 6.2831853f;
            scale = (int)(sinf(scale_phase) * 12000.0f);
        }
        sgx->lr_obj_set_transform(0, rot, scale);
        sgx->lr_commit();
        show_state(rot, scale, auto_rot, auto_scale);

        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            char b[192];
            snprintf(b, sizeof b,
                     "OBJXFORM rot=%u scale=%d rot_auto=%u scale_auto=%u pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu min_ready=%lu\n",
                     rot, scale, auto_rot ? 1u : 0u, auto_scale ? 1u : 0u,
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
