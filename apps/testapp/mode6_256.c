// モード 6 の 31kHz 256x224 表示テスト（SGX ABI 5.22、2026-11-29、α3。SGX_MODE_LR_256）。
//
// 31kHz の 640x480 タイミングのまま（HSYNC を止めずに）、ローレゾ面を 256x224（中央 512x448、
// 上下 16 ライン・左右 64 画素の黒枠）で表示する。
//   - BG0: 32x28 の市松模様 + 四辺 1 タイル幅の赤枠（四隅が黄）
//   - キー: t = 256x224 <-> 320x240 の切替、q / ESC = 終了
//   - 2 秒ごとに UART ログへ「MODE6_256 lr=256x224 ...」を出力
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

enum { T_EMPTY = 0, T_CHK0 = 1, T_CHK1 = 2, T_BORDER = 3, T_CORNER = 4 };

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

static void fill_tile(unsigned t, uint8_t v) {
    uint32_t n = 0;
    uint8_t *p = sgx->lr_pattern((&n));
    if ((p && (((t + 1u) * 64u) <= n)))
        memset((p + (t * 64u)), v, 64);
}

static void setup_scene(void) {
    fill_tile(T_EMPTY, SGX_LR_TRANSPARENT);
    fill_tile(T_CHK0, 40);
    fill_tile(T_CHK1, 96);
    fill_tile(T_BORDER, 112);
    fill_tile(T_CORNER, 127);

    uint16_t *p0 = sgx->lr_palette(0);
    if (p0) {
        for (int c = 0; (c < SGX_LR_COLORS); (c++))
            p0[c] = sgx->rgb((unsigned)(c * 2), (unsigned)(c * 2),
                             (unsigned)(c * 2));
        p0[40] = sgx->rgb(48, 72, 128);
        p0[96] = sgx->rgb(96, 144, 216);
        p0[112] = sgx->rgb(240, 48, 48);
        p0[127] = sgx->rgb(255, 240, 48);
    }

    uint16_t *m0 = sgx->lr_map(0);
    uint16_t *m1 = sgx->lr_map(1);
    if (m1)
        memset(m1, 0, ((sizeof(uint16_t) * SGX_LR_MAP_W) * SGX_LR_MAP_H));
    if (m0) {
        memset(m0, 0, ((sizeof(uint16_t) * SGX_LR_MAP_W) * SGX_LR_MAP_H));
        for (unsigned ty = 0; (ty < 28u); (ty++)) {
            for (unsigned tx = 0; (tx < 32u); (tx++)) {
                uint16_t t;
                const bool edge_x = (((tx == 0u) || (tx == 31u)));
                const bool edge_y = (((ty == 0u) || (ty == 27u)));
                if ((edge_x && edge_y))
                    t = T_CORNER;
                else if ((edge_x || edge_y))
                    t = T_BORDER;
                else
                    t = ((((tx ^ ty) & 1u) ? T_CHK1 : T_CHK0));
                m0[((ty * SGX_LR_MAP_W) + tx)] = t;
            }
        }
    }
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = true;
    c->bg[1] = false;
    c->obj = false;
    c->sx[0] = ((c->sy[0] = 0));
    sgx->lr_commit();
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    bool use_256 = true;
    const char *why = sgx->set_mode((SGX_MODE_LR | SGX_MODE_LR_256));
    if (why) {
        say("mode6_256: ");
        say(why);
        say("\n");
        return 1;
    }
    setup_scene();

    sgx_video_info_t v0;
    sgx->video_info((&v0));
    char msg[180];
    snprintf(msg, sizeof msg, "MODE6_256 init timing=%s lr=%ux%u\n",
             (v0.timing ? v0.timing : "?"), (unsigned)v0.lr_w,
             (unsigned)v0.lr_h);
    log_line(msg);

    uint32_t last_log = sgx->ms();
    for (;;) {
        if (sgx->stop_requested())
            break;
        const int k = sgx->key(false);
        if ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)))
            break;
        if (((k == 't') || (k == 'T'))) {
            use_256 = (!use_256);
            why =
                sgx->set_mode((SGX_MODE_LR | (use_256 ? SGX_MODE_LR_256 : 0u)));
            if (why) {
                snprintf(msg, sizeof msg, "MODE6_256 switch err: %s\n", why);
                log_line(msg);
            } else {
                sgx_video_info_t vi;
                sgx->video_info((&vi));
                snprintf(msg, sizeof msg,
                         "MODE6_256 switched lr=%ux%u timing=%s\n",
                         (unsigned)vi.lr_w, (unsigned)vi.lr_h,
                         (vi.timing ? vi.timing : "?"));
                log_line(msg);
            }
        }
        if (((sgx->ms() - last_log) >= 2000u)) {
            last_log = sgx->ms();
            sgx_video_info_t v;
            sgx->video_info((&v));
            sgx_core_stat_t cs;
            memset((&cs), 0, sizeof cs);
            sgx->core_stat((&cs));
            snprintf(
                msg, sizeof msg,
                "MODE6_256 lr=%ux%u pair_max=%lu/%lu underrun=+%lu fifo_stall=+%lu recover=+%lu min_ready=%lu\n",
                (unsigned)v.lr_w, (unsigned)v.lr_h,
                (unsigned long)cs.pair_max_us[0],
                (unsigned long)cs.pair_max_us[1],
                (unsigned long)(v.underrun - v0.underrun),
                (unsigned long)(v.fifo_stall - v0.fifo_stall),
                (unsigned long)(v.recover - v0.recover),
                (unsigned long)cs.min_ready);
            log_line(msg);
        }
        sgx->wait_frames(1);
    }
    return 0;
}
