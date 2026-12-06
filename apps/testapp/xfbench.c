// オブジェクトの回転・拡大縮小のベンチマーク（2026-12-03、SGX ABI 5.32）。
//
// 画面モード 5（テキスト + ローレゾ 4 面）で、つぎの場面を順に 2.2 秒ずつ動かし、
// 1 秒ごとの core_stat / video_info から pair_max・min_ready・underrun・fifo_stall を取る。
//   - BG 1 面だけ / BG 4 面だけ（オブジェクトなし）
//   - オブジェクト 1・4・16・64・128 個（等倍 / 拡大 / 回転 / 両方）＋ BG 1 面
//   - オブジェクト 16・64 個（両方）＋ BG 4 面
//   - 64x64 のオブジェクト 4・16 個（両方）＋ BG 4 面
//   - 中央に重ねる 16・64 個（両方）＋ BG 4 面
//
// キー: q / ESC = 終わり、n = 次の場面、p = 動きを止める / 動かす。
// UART には 1 場面ごとに
//   XFBM id=.. name=.. n=.. tr=.. bg=.. pair=../.. min_ready=.. ur=+.. fifo=+.. late=+.. idle=..%
// を出す。画面の 0 行目にも同じ場面の値を出す。
#include "sgx_api.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

enum {
    TR_NONE = 0,
    TR_SCALE4,
    TR_ROT,
    TR_BOTH4,
    TR_SCALE12,
    TR_BOTH12
};
static const char *const tr_name[] = {"none", "scale4k", "rot", "both4k",
                                      "scale12k", "both12k"};

static int tr_scale_max(unsigned tr) {
    if ((tr == TR_SCALE4) || (tr == TR_BOTH4))
        return 4096;
    if ((tr == TR_SCALE12) || (tr == TR_BOTH12))
        return 12000;
    return 0;
}

#define MAX_SCENES 40
#define SETTLE_MS 2000u
#define SETTLE_POLL_MS 200u
#define SETTLE_READY 8u
#define MEASURE_MS 1500u
#define SAMPLE_MS 500u

typedef struct {
    const char *name;
    unsigned n;
    unsigned tr;
    unsigned bg;
    unsigned size; // オブジェクトの幅・高さ（32 か 64）
    bool overlap;
} scene_t;

static const scene_t scenes[] = {
    {"bg1 only", 0, TR_NONE, 1, 32, false},
    {"bg4 only", 0, TR_NONE, 4, 32, false},

    {"n8   none bg1", 8, TR_NONE, 1, 32, false},
    {"n16  none bg1", 16, TR_NONE, 1, 32, false},
    {"n32  none bg1", 32, TR_NONE, 1, 32, false},
    {"n64  none bg1", 64, TR_NONE, 1, 32, false},
    {"n128 none bg1", 128, TR_NONE, 1, 32, false},

    {"n8   rot bg1", 8, TR_ROT, 1, 32, false},
    {"n16  rot bg1", 16, TR_ROT, 1, 32, false},
    {"n32  rot bg1", 32, TR_ROT, 1, 32, false},
    {"n64  rot bg1", 64, TR_ROT, 1, 32, false},
    {"n128 rot bg1", 128, TR_ROT, 1, 32, false},

    {"n8   scale4k bg1", 8, TR_SCALE4, 1, 32, false},
    {"n16  scale4k bg1", 16, TR_SCALE4, 1, 32, false},
    {"n32  scale4k bg1", 32, TR_SCALE4, 1, 32, false},
    {"n64  scale4k bg1", 64, TR_SCALE4, 1, 32, false},
    {"n128 scale4k bg1", 128, TR_SCALE4, 1, 32, false},

    {"n4   both4k bg1", 4, TR_BOTH4, 1, 32, false},
    {"n8   both4k bg1", 8, TR_BOTH4, 1, 32, false},
    {"n16  both4k bg1", 16, TR_BOTH4, 1, 32, false},
    {"n32  both4k bg1", 32, TR_BOTH4, 1, 32, false},
    {"n64  both4k bg1", 64, TR_BOTH4, 1, 32, false},

    {"n4   scale12k bg1", 4, TR_SCALE12, 1, 32, false},
    {"n8   scale12k bg1", 8, TR_SCALE12, 1, 32, false},
    {"n16  scale12k bg1", 16, TR_SCALE12, 1, 32, false},
    {"n32  scale12k bg1", 32, TR_SCALE12, 1, 32, false},

    {"n4   both12k bg1", 4, TR_BOTH12, 1, 32, false},
    {"n8   both12k bg1", 8, TR_BOTH12, 1, 32, false},
    {"n16  both12k bg1", 16, TR_BOTH12, 1, 32, false},

    {"n8   both4k bg4", 8, TR_BOTH4, 4, 32, false},
    {"n16  both4k bg4", 16, TR_BOTH4, 4, 32, false},
    {"n32  both4k bg4", 32, TR_BOTH4, 4, 32, false},
    {"n64  both4k bg4", 64, TR_BOTH4, 4, 32, false},

    {"n4   both12k bg4", 4, TR_BOTH12, 4, 32, false},
    {"n8   both12k bg4", 8, TR_BOTH12, 4, 32, false},
    {"n16  both12k bg4", 16, TR_BOTH12, 4, 32, false},

    {"n8   both4k bg4 overlap", 8, TR_BOTH4, 4, 32, true},
    {"n16  both4k bg4 overlap", 16, TR_BOTH4, 4, 32, true},
    {"n32  both4k bg4 overlap", 32, TR_BOTH4, 4, 32, true},

    {"n4   64px both4k bg4", 4, TR_BOTH4, 4, 64, false},
    {"n8   64px both4k bg4", 8, TR_BOTH4, 4, 64, false},
    {"n16  64px both4k bg4", 16, TR_BOTH4, 4, 64, false},

    {"n2   64px both12k bg4", 2, TR_BOTH12, 4, 64, false},
    {"n4   64px both12k bg4", 4, TR_BOTH12, 4, 64, false},
    {"n8   64px both12k bg4", 8, TR_BOTH12, 4, 64, false},
};
#define SCENE_N ((unsigned)(sizeof scenes / sizeof scenes[0]))

static volatile unsigned g_scene;
static volatile bool g_skip;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void log_line(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
}

static uint16_t obj_attr(unsigned h, unsigned w, unsigned pri) {
    const unsigned wc = ((w == 8) ? 0u : ((w == 16) ? 1u : ((w == 32) ? 2u : 3u)));
    const unsigned pe =
        ((pri < 3u) ? (pri << 10)
                    : (SGX_LR_OBJ_PRI_EXT | ((pri - 3u) << 10)));
    return (uint16_t)((((h - 1u) & 0xFFu) | (wc << 8)) | pe |
                      SGX_LR_OBJ_SHOW);
}

static void make_patterns(void) {
    uint32_t pbytes = 0;
    uint8_t *pat = sgx->lr_pattern((&pbytes));
    if ((!pat) || (pbytes < (20u * 64u)))
        return;
    // タイル 0..15: 32x32 の矢印（背景は透過）
    for (unsigned y = 0; (y < 32u); (y++))
        for (unsigned x = 0; (x < 32u); (x++)) {
            uint8_t c = SGX_LR_TRANSPARENT;
            if ((x >= 14u) && (x < 18u) && (y >= 4u) && (y < 24u))
                c = 1;
            if ((y >= 4u) && (y < 9u) &&
                (((x + y) >= 16u) && ((x + y) < 22u)))
                c = 1;
            if ((x >= 2u) && (x < 6u) && (y >= 2u) && (y < 6u))
                c = 2;
            if ((x >= 26u) && (x < 30u) && (y >= 2u) && (y < 6u))
                c = 3;
            pat[((y * 32u) + x)] = c;
        }
    // タイル 16: 透過、17: 市松、18: 斜め、19: 濃い塗り
    memset((pat + (16u * 64u)), SGX_LR_TRANSPARENT, 64u);
    for (unsigned i = 0; (i < 64u); (i++)) {
        const unsigned x = (i & 7u), y = (i >> 3);
        pat[((17u * 64u) + i)] = (uint8_t)((((x >> 1) + (y >> 1)) & 1u) ? 1u : 2u);
        pat[((18u * 64u) + i)] = (uint8_t)((((x + y) & 7u) < 2u) ? 3u : 4u);
        pat[((19u * 64u) + i)] = 5u;
    }
    // 64x64 の矢印（タイル 20..63）。64x64 は 64 タイルぶん
    if (pbytes >= (84u * 64u)) {
        for (unsigned y = 0; (y < 64u); (y++))
            for (unsigned x = 0; (x < 64u); (x++)) {
                uint8_t c = SGX_LR_TRANSPARENT;
                if ((x >= 28u) && (x < 36u) && (y >= 8u) && (y < 48u))
                    c = 1;
                if ((y >= 8u) && (y < 18u) &&
                    (((x + y) >= 32u) && ((x + y) < 44u)))
                    c = 1;
                if ((x >= 4u) && (x < 12u) && (y >= 4u) && (y < 12u))
                    c = 2;
                if ((x >= 52u) && (x < 60u) && (y >= 4u) && (y < 12u))
                    c = 3;
                pat[((20u * 64u) + (y * 64u) + x)] = c;
            }
    }
    // パレット 0..4
    static const uint8_t rgb[5][3] = {
        {0, 0, 0}, {255, 220, 48}, {64, 232, 255},
        {255, 96, 224}, {24, 32, 64}};
    for (unsigned p = 0; (p < 5u); p++) {
        uint16_t *pal = sgx->lr_palette((int)p);
        if (!pal)
            continue;
        for (unsigned c = 0; (c < SGX_LR_COLORS); c++)
            pal[c] = sgx->rgb(rgb[p][0], rgb[p][1], rgb[p][2]);
        pal[1] = sgx->rgb(rgb[p][0], rgb[p][1], rgb[p][2]);
        pal[2] = sgx->rgb((rgb[p][0] + 255) / 2, (rgb[p][1] + 80) / 2,
                          (rgb[p][2] + 160) / 2);
    }
    // BG 4 面: 別々の模様とパレット
    for (unsigned p = 0; (p < 4u); p++) {
        uint16_t *m = sgx->lr_map((int)p);
        if (!m)
            continue;
        const uint16_t tile =
            (uint16_t)((p == 0) ? 17u : ((p == 1) ? 18u : 19u));
        const uint16_t entry =
            (uint16_t)(tile | ((uint16_t)p << SGX_LR_ME_PAL_SHIFT));
        for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); i++)
            m[i] = entry;
    }
}

static void setup_scene(unsigned id) {
    const scene_t *s = (&scenes[id]);
    if (s->n == 0) {
        for (unsigned i = 0; (i < SGX_LR_OBJS); i++)
            sgx->lr_oam()[i].attr = 0;
    } else {
        for (unsigned i = 0; (i < SGX_LR_OBJS); i++) {
            sgx_lr_obj_t *o = (&sgx->lr_oam()[i]);
            if (i >= s->n) {
                o->attr = 0;
                continue;
            }
            const unsigned cols = ((s->n <= 16u) ? s->n : 16u);
            const unsigned rows = ((s->n + 15u) / 16u);
            const unsigned gx = (i % cols), gy = (i / cols);
            const int w = (int)s->size;
            if (s->overlap) {
                o->x = (int16_t)(160 - (w / 2));
                o->y = (int16_t)(120 - (w / 2));
            } else {
                const int step_x =
                    ((s->n <= 4u) ? 80 : (int)((320 - 16) / (int)cols));
                const int step_y =
                    ((rows <= 1u) ? 0 : (int)((224 - 16) / (int)rows));
                o->x = (int16_t)(8 + (int)gx * step_x);
                o->y = (int16_t)(8 + (int)gy * step_y);
            }
            o->pattern = (uint16_t)((s->size == 64) ? 20u : 0u);
            o->attr = obj_attr(s->size, s->size, 4);
            o->attr2 = 0;
            sgx->lr_obj_set_transform((int)i, 0, 0);
        }
    }
    for (unsigned p = 0; (p < 4u); p++)
        (void)sgx->lr_bg_set((int)p, (p < s->bg), 0, 0);
    sgx->lr_ctrl()->obj = true;
    sgx->lr_commit();
}

static void animate(unsigned id, uint32_t frame, bool pause) {
    const scene_t *s = (&scenes[id]);
    if (s->n == 0)
        return;
    const int smax = tr_scale_max(s->tr);
    for (unsigned i = 0; (i < s->n); i++) {
        unsigned rot = 0;
        int scale = 0;
        if ((s->tr == TR_ROT) || (s->tr == TR_BOTH4) ||
            (s->tr == TR_BOTH12))
            rot = ((frame * 3u) + (i * 11u)) % 240u;
        if (smax > 0) {
            if (pause)
                scale = smax;
            else {
                const unsigned span = (unsigned)((smax * 2) + 1);
                const int v = (int)((frame * 977u + i * 6007u) % span);
                scale = (v - smax);
            }
        }
        sgx->lr_obj_set_transform((int)i, rot, scale);
    }
    if (!pause)
        for (unsigned p = 0; (p < s->bg); p++)
            (void)sgx->lr_bg_set((int)p, true,
                                 (uint16_t)((frame * (2u + p)) & 511u),
                                 (uint16_t)((frame + p * 31u) & 511u));
    sgx->lr_commit();
}

static void show_status(unsigned id, unsigned pair0, unsigned pair1,
                        unsigned min_ready, unsigned ur, unsigned fifo) {
    const scene_t *s = (&scenes[id]);
    char b[160];
    snprintf(b, sizeof b,
             "XFBM %02u/%02u %-18s n=%-3u tr=%-5s bg=%u %s pair=%u/%u rdy=%u ur=+%u fifo=+%u   ",
             id + 1u, SCENE_N, s->name, s->n, tr_name[s->tr], s->bg,
             (s->overlap ? "overlap" : "spread"), pair0, pair1, min_ready,
             ur, fifo);
    sgx->text_puts(0, 0, b, (SGX_T_BG_TRANS | SGX_T_FG(15)));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    // 4 面で開くために、いったんローレゾ面を閉じる（前のモードが 2 面で開いていると、
    // 面の数を変えられないため）。SGX_MODE_OFF + CLOSE_PLANES でローレゾ面を返す。
    const char *why = sgx->set_mode(SGX_MODE_OFF | SGX_MODE_CLOSE_PLANES);
    if (!why)
        why = sgx->set_mode(SGX_MODE_TEXT_LR | SGX_MODE_LR_BG4);
    if (why) {
        say("xfbench: ");
        say(why);
        say("\n");
        return 1;
    }
    if (sgx->lr_planes() < 4) {
        say("xfbench: the lowres plane did not open with 4 BG planes\n");
        return 1;
    }
    make_patterns();
    sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));

    unsigned id = 0;
    bool pause = false;
    while (id < SCENE_N) {
        if (sgx->stop_requested())
            break;
        g_scene = id;
        setup_scene(id);
        const scene_t *s = (&scenes[id]);
        // 場面の切り替えの途中（前の場面の描き残し）を測らない。0.7 秒動かしてから
        // core_stat を 1 回読んで対照をとり、1.5 秒だけ測る。
        sgx_core_stat_t c0;
        memset((&c0), 0, sizeof c0);
        sgx->core_stat((&c0));
        sgx_video_info_t v0, v1;
        memset((&v0), 0, sizeof v0);
        unsigned pair0 = 0, pair1 = 0, min_ready = 0xFFFFu;
        const uint32_t t0 = sgx->ms();
        uint32_t frame = 0;
        uint32_t t_measure0 = 0, last_sample = 0, last_settle = 0;
        bool measuring = false;
        char b[192];
        snprintf(b, sizeof b, "XFBM START id=%u name=%s n=%u tr=%s bg=%u size=%u\n",
                 id, s->name, s->n, tr_name[s->tr], s->bg, s->size);
        log_line(b);
        for (;;) {
            if (sgx->stop_requested())
                break;
            const int k = (sgx->key(false) & 0x7FFF);
            if (((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)) {
                id = SCENE_N;
                break;
            }
            if ((k == 'n') || (k == 'N')) {
                g_skip = true;
                break;
            }
            if ((k == 'p') || (k == 'P'))
                pause = (!pause);
            animate(id, frame, pause);
            frame++;
            const uint32_t t = (sgx->ms() - t0);
            if (!measuring) {
                // 前の場面の描き残しが減って、先読みの余裕（min_ready）が戻るまで待つ。
                // 戻らなければ 2 秒で測り始める（重い場面はそのまま underrun になる）。
                if (((t >= SETTLE_MS) ||
                     (((t - last_settle) >= SETTLE_POLL_MS) &&
                      (t >= SETTLE_POLL_MS)))) {
                    last_settle = t;
                    sgx_core_stat_t c;
                    memset((&c), 0, sizeof c);
                    sgx->core_stat((&c));
                    if ((c.min_ready >= SETTLE_READY) || (t >= SETTLE_MS)) {
                        sgx->video_info((&v0));
                        memset((&c0), 0, sizeof c0);
                        sgx->core_stat((&c0)); // ここまでの pair_max を捨てる
                        t_measure0 = t;
                        last_sample = t;
                        measuring = true;
                    }
                }
            }
            if (measuring &&
                (((t - last_sample) >= SAMPLE_MS) ||
                 ((t - t_measure0) >= MEASURE_MS))) {
                last_sample = t;
                sgx_video_info_t v;
                sgx->video_info((&v));
                sgx_core_stat_t c;
                memset((&c), 0, sizeof c);
                sgx->core_stat((&c));
                if (c.pair_max_us[0] > pair0)
                    pair0 = c.pair_max_us[0];
                if (c.pair_max_us[1] > pair1)
                    pair1 = c.pair_max_us[1];
                if (c.min_ready < min_ready)
                    min_ready = c.min_ready;
                show_status(id, pair0, pair1, min_ready,
                            (unsigned)(v.underrun - v0.underrun),
                            (unsigned)(v.fifo_stall - v0.fifo_stall));
            }
            if (measuring && ((t - t_measure0) >= MEASURE_MS))
                break;
            sgx->wait_frames(1);
        }
        if (id >= SCENE_N)
            break;
        sgx->video_info((&v1));
        if (!measuring)
            v0 = v1;
        snprintf(b, sizeof b,
                 "XFBM id=%u name=%s n=%u tr=%s bg=%u size=%u overlap=%u "
                 "pair=%u/%u min_ready=%u ur=+%u fifo=+%u recover=+%u late_render=+%u late_start=+%u\n",
                 id, s->name, s->n, tr_name[s->tr], s->bg, s->size,
                 s->overlap ? 1u : 0u, pair0, pair1,
                 (min_ready == 0xFFFFu) ? 0u : min_ready,
                 (unsigned)(v1.underrun - v0.underrun),
                 (unsigned)(v1.fifo_stall - v0.fifo_stall),
                 (unsigned)(v1.recover - v0.recover),
                 (unsigned)(v1.late_render - v0.late_render),
                 (unsigned)(v1.late_start - v0.late_start));
        log_line(b);
        id++;
        g_skip = false;
    }
    sgx->text_puts(0, 0,
                   "XFBM finished.  q / ESC = quit                                  ",
                   (SGX_T_BG_TRANS | SGX_T_FG(15)));
    while (!sgx->stop_requested()) {
        const int k = (sgx->key(false) & 0x7FFF);
        if (((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC))
            break;
        sgx->wait_frames(1);
    }
    return 0;
}
