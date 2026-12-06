// VGMPLAY.SGX: VGM / VGZ のプレイヤー（2026-11-07、ユーザー指示）。
//   vgmplay.sgx [-loop] <ファイル.vgm|.vgz>   （ファイラーは拡張子の対応表 S:/SystemSettings/FileTypes.cfg から %f で渡す）
//   vgmplay.sgx -local <ファイル>   この SGX の中のエンジンで鳴らす（前の形）   vgmplay.sgx -bench <ファイル>   全力で 20 秒ぶん作って測る
// 【2026-11-08】既定はファームの音楽の口（play_fw）。下の -local の説明は前の形のもの
// 中身は VGM の再生エンジン（src/audio/music/vgm_engine.c、ファームの音楽の口と同じもの）。ここはファイルを丸ごと読み、
// エンジンが 44.1kHz で作った音を ABI 4.2 のストリームへ流し、画面を出すだけ。チップごとに PT8211 のポートを分ける
// （2026-11-07、ユーザー指示: 2 チップなら 2 ボイス。ポート 0 から順に、最大 4）。Space 一時停止、L ループ（いつまでも / 2 回）、ESC で終わる
#include "sgx_api.h"
#include "sgx_spectrum.h"
#include "vgm_engine.h"
#include "vgm_chips.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

#define CHUNK 512u

static void *m_alloc(uint32_t n) {
    return sgx->psram_alloc(n, 8);
}
static void m_free(void *p) {
    sgx->psram_free(p);
}
static void *m_alloc_fast(uint32_t n) {
    return sgx->sram_alloc(n, 8);
} // YM2203・YM2151 の状態は SRAM（取れなければ PSRAM）
static void m_free_fast(void *p) {
    sgx->sram_free(p);
}

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sayf(const char *fmt, ...) {
    char b[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    say(b);
}
static void mmss(char *o, unsigned n, uint64_t samples) {
    const unsigned s = (unsigned)(samples / VGM_OUT_RATE);
    snprintf(o, n, "%u:%02u", (s / 60u), (s % 60u));
}
static void chip_names(uint32_t c, bool voice) {
    if ((c & SGX_VGM_YM2203x2))
        say((voice ? " YM2203 #2" : " YM2203 x2"));
    else if ((c & SGX_VGM_YM2203))
        say(" YM2203");
    if ((c & SGX_VGM_YM2151))
        say(" YM2151");
    if ((c & SGX_VGM_YM2149x2))
        say(" YM2149 x2");
    else if ((c & SGX_VGM_YM2149))
        say(" YM2149");
    if ((c & SGX_VGM_AY8910x2))
        say(" AY-3-8910 x2");
    else if ((c & SGX_VGM_AY8910))
        say(" AY-3-8910");
    if ((c & SGX_VGM_YM2612x2))
        say((voice ? " YM2612 #2" : " YM2612 x2"));
    else if ((c & SGX_VGM_YM2612))
        say(" YM2612");
    if ((c & SGX_VGM_YM2610))
        say(" YM2610");
    if ((c & SGX_VGM_YM2610B))
        say(" YM2610B");
    if ((c & SGX_VGM_YM2608))
        say(" YM2608");
    if ((c & SGX_VGM_YM3526))
        say(" YM3526");
    if ((c & SGX_VGM_YM3812))
        say(" YM3812");
    if ((c & SGX_VGM_YMF262))
        say(" YMF262");
    if ((c & SGX_VGM_C140))
        say(" C140");
    if ((c & SGX_VGM_C352))
        say(" C352");
    if ((c & SGX_VGM_RF5C68))
        say(" RF5C68");
    if ((c & SGX_VGM_RF5C164))
        say(" RF5C164");
    if ((c & SGX_VGM_FDS))
        say(" FDS");
    if ((c & SGX_VGM_HUC6280))
        say(" HuC6280");
    if ((c & SGX_VGM_K051649))
        say(" K051649");
    if ((c & SGX_VGM_K054539))
        say(" K054539");
    if ((c & SGX_VGM_OKIM6295))
        say(" OKIM6295");
    if ((c & SGX_VGM_SN76489x2))
        say(" SN76489 x2");
    else if ((c & SGX_VGM_SN76489))
        say(" SN76489");
    if ((c & SGX_VGM_NES_APU))
        say(" NES APU");
    if ((c & SGX_VGM_MSM5205))
        say(" MSM5205");
    if ((c & SGX_VGM_OKIM6258))
        say(" OKIM6258");
    if ((c & SGX_VGM_SEGAPCM))
        say(" SegaPCM");
}
static void chips_say(uint32_t c) {
    say("  chips:");
    chip_names(c, false);
    say("\n");
}
// ボイス（出力ポート）ごとのチップ: 「voices: 0= YM2612 1= SN76489」
static void voices_say(const uint32_t *v, unsigned n) {
    say("  voices:");
    for (unsigned k = 0; ((k < n) && (k < VGM_MAX_OUT)); (k++)) {
        sayf(" %u=", k);
        if (v[k])
            chip_names(v[k], true);
        else
            say("?");
    }
    say("\n");
}

static int16_t outb[VGM_MAX_OUT][CHUNK * 2];

// ---- Mode 7 スペクトログラム（mplay.c / fcdviz.c と同じ配置、44.1kHz 256 点 FFT）----
#define C_TITLE (SGX_T_FG(15) | SGX_T_BG_TRANS | SGX_T_BOLD)
#define C_ACC (SGX_T_FG(10) | SGX_T_BG_TRANS)
#define C_DIM (SGX_T_FG(7) | SGX_T_BG_TRANS)

#define SP_W 128u
#define SP_H 128u
#define SP_LX 16u
#define SP_RX 176u
#define SP_Y 48u
#define FFT_N 256u
#define TAP_MAX 4096u // 256 x 16 = 4096 で 1/16 まで実解像度

#define UI_BG 64u
#define UI_FG 65u
#define UI_DIM 66u
#define UI_ACC 67u

static float fft_in_bss[FFT_N];
static float fft_mag_bss[FFT_N / 2u + 1u];
static float win_bss[FFT_N];
static int16_t pcm_bss[TAP_MAX * 2u];
static float
    dec_a[TAP_MAX / 2u]; // 多段ハーフバンド FIR デシメーション作業場（PSRAM）
static float dec_b[TAP_MAX / 4u];
static float *fft_in = fft_in_bss, *fft_mag = fft_mag_bss, *win = win_bss;
static int16_t *pcm = pcm_bss;
static void *viz_sram;
static uint8_t col_buf[2][SP_H];
static unsigned freq_div = 1u;
static unsigned off_l, off_r;
static bool have_bm, have_viz, help_on;
static uint8_t *draw_bm;

static int db10(uint32_t peak) {
    if ((!peak))
        return -600;
    if ((peak > 65535u))
        peak = 65535u;
    const unsigned msb = ((31u - (unsigned)__builtin_clz(peak)));
    const int log2_q8 =
        (((int)(msb << 8) + (int)(((peak - (1u << msb)) << 8) >> msb)));
    const int d = ((((log2_q8 - (15 * 256)) * 602) / 2560));
    return (((d < -600) ? -600 : ((d > 0) ? 0 : d)));
}

static void win_make(void) {
    for (unsigned i = 0; (i < FFT_N); (i++))
        win[i] = ((0.5f - (0.5f * cosf(((6.28318530718f * (float)i) /
                                        (float)(FFT_N - 1u))))));
}

static void decimate2_i16(const int16_t *p, unsigned in_n, unsigned ch,
                          float *dst) {
    const unsigned out_n = ((in_n >> 1));
    const int lim = (int)in_n;
    const float sc = ((1.0f / 32768.0f));
    for (unsigned i = 0; (i < out_n); (i++)) {
        const int c = (int)(i << 1);
        if (((c >= 5) && ((c + 5) < lim))) {
            const float x0 = (float)p[(((unsigned)c * 2u) + ch)];
            const float x1 = (((float)p[(((unsigned)(c - 1) * 2u) + ch)] +
                               (float)p[(((unsigned)(c + 1) * 2u) + ch)]));
            const float x3 = (((float)p[(((unsigned)(c - 3) * 2u) + ch)] +
                               (float)p[(((unsigned)(c + 3) * 2u) + ch)]));
            const float x5 = (((float)p[(((unsigned)(c - 5) * 2u) + ch)] +
                               (float)p[(((unsigned)(c + 5) * 2u) + ch)]));
            dst[i] = ((((((0.5f * x0) + (0.3125f * x1)) - (0.078125f * x3)) +
                        (0.015625f * x5)) *
                       sc));
        } else {
            const int m1 = (((c > 0) ? (c - 1) : 0)),
                      p1 = ((((c + 1) < lim) ? (c + 1) : (lim - 1)));
            const int m3 = (((c >= 3) ? (c - 3) : 0)),
                      p3 = ((((c + 3) < lim) ? (c + 3) : (lim - 1)));
            const int m5 = (((c >= 5) ? (c - 5) : 0)),
                      p5 = ((((c + 5) < lim) ? (c + 5) : (lim - 1)));
            const float x0 = (float)p[(((unsigned)c * 2u) + ch)];
            const float x1 = (((float)p[(((unsigned)m1 * 2u) + ch)] +
                               (float)p[(((unsigned)p1 * 2u) + ch)]));
            const float x3 = (((float)p[(((unsigned)m3 * 2u) + ch)] +
                               (float)p[(((unsigned)p3 * 2u) + ch)]));
            const float x5 = (((float)p[(((unsigned)m5 * 2u) + ch)] +
                               (float)p[(((unsigned)p5 * 2u) + ch)]));
            dst[i] = ((((((0.5f * x0) + (0.3125f * x1)) - (0.078125f * x3)) +
                        (0.015625f * x5)) *
                       sc));
        }
    }
}

static void decimate2_f32(const float *src, unsigned in_n, float *dst) {
    const unsigned out_n = ((in_n >> 1));
    const int lim = (int)in_n;
    for (unsigned i = 0; (i < out_n); (i++)) {
        const int c = (int)(i << 1);
        if (((c >= 5) && ((c + 5) < lim))) {
            dst[i] = ((
                (((0.5f * src[c]) + (0.3125f * (src[(c - 1)] + src[(c + 1)]))) -
                 (0.078125f * (src[(c - 3)] + src[(c + 3)]))) +
                (0.015625f * (src[(c - 5)] + src[(c + 5)]))));
        } else {
            const int m1 = (((c > 0) ? (c - 1) : 0)),
                      p1 = ((((c + 1) < lim) ? (c + 1) : (lim - 1)));
            const int m3 = (((c >= 3) ? (c - 3) : 0)),
                      p3 = ((((c + 3) < lim) ? (c + 3) : (lim - 1)));
            const int m5 = (((c >= 5) ? (c - 5) : 0)),
                      p5 = ((((c + 5) < lim) ? (c + 5) : (lim - 1)));
            dst[i] = (((((0.5f * src[c]) + (0.3125f * (src[m1] + src[p1]))) -
                        (0.078125f * (src[m3] + src[p3]))) +
                       (0.015625f * (src[m5] + src[p5]))));
        }
    }
}

static void spectrum(const int16_t *p, unsigned frames, unsigned ch,
                     uint8_t *out) {
    unsigned dec_div = 1u;
    while ((((dec_div < freq_div) && ((FFT_N * (dec_div << 1)) <= frames)) &&
            ((FFT_N * (dec_div << 1)) <= TAP_MAX)))
        dec_div <<= 1;
    const unsigned need = ((FFT_N * dec_div));
    const int16_t *src_p = ((p + ((frames - need) * 2u)));
    if ((dec_div == 1u)) {
        for (unsigned i = 0; (i < FFT_N); (i++))
            fft_in[i] = ((((float)src_p[((i * 2u) + ch)] * (1.0f / 32768.0f)) *
                          win[i]));
    } else {
        unsigned cur_n = need;
        decimate2_i16(src_p, cur_n, ch, dec_a);
        cur_n >>= 1;
        const float *cur = dec_a;
        float *alt = dec_b;
        while ((cur_n > FFT_N)) {
            decimate2_f32(cur, cur_n, alt);
            cur_n >>= 1;
            const float *tmp = cur;
            cur = alt;
            alt = (float *)tmp;
        }
        for (unsigned i = 0; (i < FFT_N); (i++))
            fft_in[i] = ((cur[i] * win[i]));
    }
    if ((sgx->fft_real(fft_in, fft_mag, FFT_N) != 0)) {
        memset(out, 0, SP_H);
        return;
    }
    const float span = ((((float)SP_H * (float)dec_div) / (float)freq_div));
    const unsigned max_bin = ((FFT_N / 2u));
    for (unsigned y = 0; (y < SP_H); (y++)) {
        const float fbin = ((((float)y * span) / (float)SP_H));
        const unsigned b0 = (unsigned)fbin;
        const unsigned b1 = ((((b0 + 1u) <= max_bin) ? (b0 + 1u) : max_bin));
        const float frac = ((fbin - (float)b0));
        const float mval = ((
            (((b0 <= max_bin) ? fft_mag[b0] : 0.0f) * (1.0f - frac))
            // cppcheck-suppress knownConditionTrueFalse ; cppcheck の読み違い・表の大きさを変えたときの守り（2026-11-28）
            + (((b1 <= max_bin) ? fft_mag[b1] : 0.0f) * frac)));
        float mag = (((mval / (float)(FFT_N / 2u)) * 2.0f));
        if ((mag > 1.0f))
            mag = 1.0f;
        const int d = db10((uint32_t)(mag * 32767.0f));
        out[((SP_H - 1u) - y)] = (uint8_t)sgx_spectrum_index(d);
    }
}

static void palette_init(void) {
    for (unsigned i = 0; (i < 64u); (i++)) {
        const uint8_t *c = sgx_spectrum_rgb[i];
        sgx->bm_palette((int)i, sgx->rgb(c[0], c[1], c[2]));
    }
    sgx->bm_palette(UI_BG, sgx->rgb(0, 0, 0));
    sgx->bm_palette(UI_FG, sgx->rgb(255, 255, 255));
    sgx->bm_palette(UI_DIM, sgx->rgb(160, 160, 160));
    sgx->bm_palette(UI_ACC, sgx->rgb(0, 255, 0));
}

static void viz_alloc(void) {
    const uint32_t need = (uint32_t)(((FFT_N * sizeof(float)) * 2u) +
                                     (((FFT_N / 2u) + 1u) * sizeof(float)));
    viz_sram =
        (((sgx->sram_largest() >= need) ? sgx->sram_alloc(need, 8) : NULL));
    pcm = pcm_bss; // 最大 4096 フレーム (16KB) の tap 受け場は PSRAM に置く
    if (viz_sram) {
        uintptr_t a = (uintptr_t)viz_sram;
        fft_in = (float *)a;
        a += ((FFT_N * sizeof(float)));
        fft_mag = (float *)a;
        a += ((((FFT_N / 2u) + 1u) * sizeof(float)));
        win = (float *)a;
    } else {
        fft_in = fft_in_bss;
        fft_mag = fft_mag_bss;
        win = win_bss;
    }
}

static void bm_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint8_t c) {
    if ((((!draw_bm) || (x >= SGX_BM_W)) || (y >= SGX_BM_H)))
        return;
    if (((x + w) > SGX_BM_W))
        w = ((SGX_BM_W - x));
    if (((y + h) > SGX_BM_H))
        h = ((SGX_BM_H - y));
    for (unsigned r = 0; (r < h); (r++))
        memset(((draw_bm + ((y + r) * SGX_BM_W)) + x), c, w);
}

static void bm_put(unsigned x, unsigned y, uint8_t c) {
    if (((draw_bm && (x < SGX_BM_W)) && (y < SGX_BM_H)))
        draw_bm[((y * SGX_BM_W) + x)] = c;
}

static const uint8_t *mini_glyph3x7(char ch) {
    static const uint8_t g_0[7] = {7, 5, 5, 5, 5, 5, 7};
    static const uint8_t g_1[7] = {2, 6, 2, 2, 2, 2, 7};
    static const uint8_t g_2[7] = {7, 1, 1, 7, 4, 4, 7};
    static const uint8_t g_3[7] = {7, 1, 1, 7, 1, 1, 7};
    static const uint8_t g_4[7] = {5, 5, 5, 7, 1, 1, 1};
    static const uint8_t g_5[7] = {7, 4, 4, 7, 1, 1, 7};
    static const uint8_t g_6[7] = {7, 4, 4, 7, 5, 5, 7};
    static const uint8_t g_7[7] = {7, 1, 1, 1, 2, 2, 2};
    static const uint8_t g_8[7] = {7, 5, 5, 7, 5, 5, 7};
    static const uint8_t g_9[7] = {7, 5, 5, 7, 1, 1, 7};
    static const uint8_t g_dot[7] = {0, 0, 0, 0, 0, 0, 2};
    static const uint8_t g_K[7] = {5, 5, 5, 6, 5, 5, 5};
    static const uint8_t g_H[7] = {5, 5, 5, 7, 5, 5, 5};
    static const uint8_t g_z[7] = {0, 0, 7, 1, 2, 4, 7};
    switch (ch) {
    case '0':
        return g_0;
    case '1':
        return g_1;
    case '2':
        return g_2;
    case '3':
        return g_3;
    case '4':
        return g_4;
    case '5':
        return g_5;
    case '6':
        return g_6;
    case '7':
        return g_7;
    case '8':
        return g_8;
    case '9':
        return g_9;
    case '.':
        return g_dot;
    case 'K':
    case 'k':
        return g_K;
    case 'H':
    case 'h':
        return g_H;
    case 'z':
    case 'Z':
        return g_z;
    default:
        return NULL;
    }
}

static unsigned bm_mini_width(const char *s) {
    unsigned w = 0;
    for (; (*s); (s++))
        w += ((((*s) == '.') ? 2u : 4u));
    return ((w ? (w - 1u) : 0u));
}

static void bm_mini_text(unsigned x, unsigned y, const char *s, uint8_t c) {
    for (; (*s); (s++)) {
        const uint8_t *g = mini_glyph3x7((*s));
        const unsigned adv = ((((*s) == '.') ? 2u : 4u));
        if (g) {
            if (((*s) == '.'))
                bm_put(x, (y + 6u), c);
            else {
                for (unsigned r = 0; (r < 7u); (r++))
                    for (unsigned b = 0; (b < 3u); (b++))
                        if ((g[r] & (4u >> b)))
                            bm_put((x + b), (y + r), c);
            }
        }
        x += adv;
    }
}

// モード 7 面の左端 (x=0..15) と右端 (x=304..319) の上下に横 3x縦 7 ドットで **KHz を表示
static void draw_freq_labels(void) {
    if (((!have_bm) || (!draw_bm)))
        return;
    const unsigned top10 =
        (unsigned)(((uint64_t)VGM_OUT_RATE / (2u * freq_div)) / 100u);
    char top_s[12];
    if ((top10 >= 100u))
        snprintf(top_s, sizeof top_s, "%u", (top10 / 10u));
    else
        snprintf(top_s, sizeof top_s, "%u.%u", (top10 / 10u), (top10 % 10u));

    bm_fill(0, SP_Y, SP_LX, SP_H, UI_BG);
    bm_fill((SP_RX + SP_W), SP_Y, (SGX_BM_W - (SP_RX + SP_W)), SP_H, UI_BG);

    const unsigned y_top = SP_Y;
    const unsigned y_bot = (((SP_Y + SP_H) - 16u));
    const unsigned w_top = bm_mini_width(top_s);
    const unsigned w_khz = bm_mini_width("KHz");
    const unsigned w_zero = bm_mini_width("0");

    const unsigned lx_top =
        (((SP_LX > (w_top + 1u)) ? ((SP_LX - w_top) - 1u) : 0u));
    const unsigned lx_khz =
        (((SP_LX > (w_khz + 1u)) ? ((SP_LX - w_khz) - 1u) : 0u));
    const unsigned lx_zero =
        (((SP_LX > (w_zero + 1u)) ? ((SP_LX - w_zero) - 1u) : 0u));
    bm_mini_text(lx_top, y_top, top_s, UI_FG);
    bm_mini_text(lx_khz, (y_top + 8u), "KHz", UI_DIM);
    bm_mini_text(lx_zero, y_bot, "0", UI_FG);
    bm_mini_text(lx_khz, (y_bot + 8u), "KHz", UI_DIM);

    const unsigned rx = (((SP_RX + SP_W) + 2u));
    bm_mini_text(rx, y_top, top_s, UI_FG);
    bm_mini_text(rx, (y_top + 8u), "KHz", UI_DIM);
    bm_mini_text(rx, y_bot, "0", UI_FG);
    bm_mini_text(rx, (y_bot + 8u), "KHz", UI_DIM);

    if ((sgx->size >=
         (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush)))) {
        sgx->bm_flush(0, SP_Y, SP_LX, SP_H);
        sgx->bm_flush((SP_RX + SP_W), SP_Y, (SGX_BM_W - (SP_RX + SP_W)), SP_H);
    }
}

static bool viz_begin(void) {
    uint8_t *bm = sgx->bm_vram();
    if (((!bm) || (!have_viz)))
        return false;
    draw_bm = bm;
    memset(bm, 0, (SGX_BM_W * SGX_BM_H));
    palette_init();
    if ((sgx->size >= (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush))))
        sgx->bm_flush(0, 0, SGX_BM_W, SGX_BM_H);
    off_l = ((off_r = 0));
    freq_div = 1u;
    sgx->bm_wrap_clear();
    sgx->bm_wrap_set(SP_LX, SP_W, 0);
    sgx->bm_wrap_set(SP_RX, SP_W, 0);
    draw_freq_labels();
    return true;
}

static void viz_end(void) {
    if (have_bm)
        sgx->bm_wrap_clear();
    if (viz_sram) {
        sgx->sram_free(viz_sram);
        viz_sram = NULL;
    }
    fft_in = fft_in_bss;
    fft_mag = fft_mag_bss;
    win = win_bss;
    pcm = pcm_bss;
}

static void viz_push(const int16_t *p, unsigned n) {
    if ((!draw_bm))
        return;
    spectrum(p, n, 0, col_buf[0]);
    sgx->yield();
    spectrum(p, n, 1, col_buf[1]);
    sgx->yield();
    const unsigned wl = off_l, wr = off_r;
    for (unsigned y = 0; (y < SP_H); (y++)) {
        uint8_t *row = ((draw_bm + ((SP_Y + y) * SGX_BM_W)));
        row[(SP_LX + wl)] = col_buf[0][y];
        row[(SP_RX + wr)] = col_buf[1][y];
    }
    off_l = (((off_l + 1u) & (SP_W - 1u)));
    off_r = (((off_r + 1u) & (SP_W - 1u)));
    sgx->bm_wrap_set(SP_LX, SP_W, off_l);
    sgx->bm_wrap_set(SP_RX, SP_W, off_r);
    if ((sgx->size >=
         (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush)))) {
        sgx->bm_flush((SP_LX + wl), SP_Y, 1, SP_H);
        sgx->bm_flush((SP_RX + wr), SP_Y, 1, SP_H);
    }
    sgx->wait_frames(1);
}

static void row_text(unsigned row, const char *s, uint32_t attr, bool pad) {
    char b[81];
    const unsigned n = (unsigned)strlen(s);
    const unsigned w = ((pad ? 80u : ((n < 80u) ? n : 80u)));
    memset(b, ' ', w);
    if ((n >= w))
        memcpy(b, s, w);
    else
        memcpy(b, s, n);
    b[w] = 0;
    sgx->text_puts(0, row, b, attr);
}

static void chip_names_cat(uint32_t c, char *dst, size_t cap) {
    static const struct {
        uint32_t bit;
        const char *name;
    } tab[] = {
        {SGX_VGM_YM2203x2, " YM2203x2"},   {SGX_VGM_YM2203, " YM2203"},
        {SGX_VGM_YM2151, " YM2151"},       {SGX_VGM_YM2149x2, " YM2149x2"},
        {SGX_VGM_YM2149, " YM2149"},       {SGX_VGM_AY8910x2, " AY8910x2"},
        {SGX_VGM_AY8910, " AY8910"},       {SGX_VGM_YM2612x2, " YM2612x2"},
        {SGX_VGM_YM2612, " YM2612"},       {SGX_VGM_YM2610, " YM2610"},
        {SGX_VGM_YM2610B, " YM2610B"},     {SGX_VGM_YM2608, " YM2608"},
        {SGX_VGM_YM3526, " YM3526"},       {SGX_VGM_YM3812, " YM3812"},
        {SGX_VGM_YMF262, " YMF262"},       {SGX_VGM_C140, " C140"},
        {SGX_VGM_C352, " C352"},           {SGX_VGM_RF5C68, " RF5C68"},
        {SGX_VGM_RF5C164, " RF5C164"},     {SGX_VGM_FDS, " FDS"},
        {SGX_VGM_HUC6280, " HuC6280"},     {SGX_VGM_K051649, " K051649"},
        {SGX_VGM_K054539, " K054539"},     {SGX_VGM_OKIM6295, " OKIM6295"},
        {SGX_VGM_SN76489x2, " SN76489x2"}, {SGX_VGM_SN76489, " SN76489"},
        {SGX_VGM_NES_APU, " NES"},         {SGX_VGM_MSM5205, " MSM5205"},
        {SGX_VGM_OKIM6258, " OKIM6258"},   {SGX_VGM_SEGAPCM, " SegaPCM"},
    };
    size_t len = 0;
    dst[0] = 0;
    for (unsigned i = 0; (i < (sizeof tab / sizeof tab[0])); (i++)) {
        if (((c & tab[i].bit) == 0u))
            continue;
        if (((tab[i].bit == SGX_VGM_YM2203) && (c & SGX_VGM_YM2203x2)))
            continue;
        if (((tab[i].bit == SGX_VGM_YM2149) && (c & SGX_VGM_YM2149x2)))
            continue;
        if (((tab[i].bit == SGX_VGM_AY8910) && (c & SGX_VGM_AY8910x2)))
            continue;
        if (((tab[i].bit == SGX_VGM_YM2612) && (c & SGX_VGM_YM2612x2)))
            continue;
        if (((tab[i].bit == SGX_VGM_SN76489) && (c & SGX_VGM_SN76489x2)))
            continue;
        const size_t n = strlen(tab[i].name);
        if ((((len + n) + 1u) >= cap))
            break;
        memcpy((dst + len), tab[i].name, (n + 1u));
        len += n;
    }
}

static void draw_vgm_static(const char *path, const sgx_music_info_t *mi) {
    sgx->text_clear(SGX_T_BG_TRANS);
    const char *slash = strrchr(path, '/');
    const char *name =
        ((mi->title[0] ? mi->title : (slash ? (slash + 1) : path)));
    char b[160], chips[80];
    snprintf(b, sizeof b, " VGMPLAY SPECTRUM   %.56s", name);
    row_text(0, b, C_TITLE, false);
    sgx->text_puts(2, 1, "L", C_ACC);
    sgx->text_puts(22, 1, "R", C_ACC);
    chip_names_cat(mi->chips, chips, sizeof chips);
    if (chips[0]) {
        snprintf(b, sizeof b, "chips:%s", chips);
        sgx->text_puts(26, 1, b, C_DIM);
    }
    row_text(2,
             " Space:pause  +/-:vol(200%)  r:range  m:mix  F1:legend  ESC:quit",
             C_DIM, false);
}

static void draw_vgm_info(const sgx_music_info_t *mi, unsigned flags,
                          const char *mix_msg) {
    const unsigned top10 =
        (unsigned)(((uint64_t)VGM_OUT_RATE / (2u * freq_div)) / 100u);
    char b[160];
    snprintf(b, sizeof b, "  VGM 44.1 kHz, 0-%u.%u kHz (1/%u)  voices %u%s%s",
             (top10 / 10u), (top10 % 10u), freq_div, mi->voices,
             ((flags & SGX_MUSIC_LOOP) ? "  loop" : ""),
             (mix_msg ? mix_msg : ""));
    row_text(23, b, C_DIM, true);
}

static void draw_vgm_status(const sgx_music_info_t *mi, unsigned flags,
                            unsigned vol_pct, bool paused) {
    char b[160];
    snprintf(
        b, sizeof b,
        "  %lu:%02lu / %s%lu:%02lu  loop %u  vol %u%%  load %u%%  underruns %u  %s",
        (unsigned long)(mi->pos_ms / 60000u),
        (unsigned long)((mi->pos_ms / 1000u) % 60u),
        ((flags & SGX_MUSIC_LOOP) ? "(" : ""),
        (unsigned long)(mi->len_ms / 60000u),
        (unsigned long)((mi->len_ms / 1000u) % 60u), mi->loops, vol_pct,
        mi->load_pct, mi->underruns, (paused ? "PAUSED" : ""));
    row_text(24, b, C_DIM, true);
}

static void draw_vgm_help(void) {
    sgx->text_clear((SGX_T_FG(15) | SGX_T_BG(0)));
    row_text(0, " VGMPLAY SPECTRUM   COLOUR LEGEND", C_TITLE, true);
    row_text(2, "  1 colour step = 1 dB      0 dBFS = colour 60", C_DIM, true);
    row_text(4, "   +3 dB   red             (63)", C_DIM, true);
    row_text(5, "    0 dB   red-orange      (60)", C_DIM, true);
    row_text(6, "   -3 dB   orange          (57)", C_DIM, true);
    row_text(7, "   -6 dB   amber           (54)", C_DIM, true);
    row_text(8, "  -10 dB   yellow          (50)", C_DIM, true);
    row_text(9, "  -15 dB   yellow-green    (45)", C_DIM, true);
    row_text(10, "  -20 dB   green           (40)", C_DIM, true);
    row_text(11, "  -30 dB   cyan-green      (30)", C_DIM, true);
    row_text(12, "  -40 dB   cyan            (20)", C_DIM, true);
    row_text(13, "  -50 dB   blue            (10)", C_DIM, true);
    row_text(14, "  -59 dB   purple          ( 1)", C_DIM, true);
    row_text(15, "  -60 dB   black (silence) ( 0)", C_DIM, true);
    row_text(18, "  F1 / ESC: close", C_DIM, true);
}

// 既定: ファームの音楽の口（ABI 4.4 の music_*）で鳴らす（2026-11-08）。
// 2026-11-26: Mode 7 スペクトログラム、r キー 1/1..1/16 レンジ切替、3x7 **KHz ラベル、音量 200% に対応。
static int run_play_fw(const char *path, unsigned flags, bool text_only) {
    have_viz =
        (((((((((!text_only) && (sgx->size >= (offsetof(sgx_api_t, music_tap) +
                                               sizeof(sgx->music_tap)))) &&
               (sgx->size >= (offsetof(sgx_api_t, bm_wrap_set) +
                              sizeof(sgx->bm_wrap_set)))) &&
              (sgx->size >=
               (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush)))) &&
             sgx->music_tap) &&
            sgx->bm_wrap_set) &&
           sgx->bm_wrap_clear) &&
          sgx->bm_flush));
    have_bm = false;
    help_on = false;
    if (have_viz) {
        const int mode =
            (((SGX_MODE_TEXT_BM8 | SGX_MODE_BM_CACHED) | SGX_MODE_TEXT_SMALL));
        const char *why = sgx->set_mode(mode);
        if ((!why)) {
            have_bm = true;
            draw_bm = sgx->bm_vram();
            say("\x1b[2J\x1b[1;1H  VGMPLAY  loading...\n");
        }
    }
    if ((!have_bm)) {
        have_viz = false;
        sgx->set_mode(1);
        say("\x1b[2J\x1b[1;1H  VGMPLAY  loading...\n");
    }
    if ((sgx->size >= (offsetof(sgx_api_t, music_ssg_pct) +
                       sizeof(sgx->music_ssg_pct)))) // ABI 4.5
        (void)sgx
            ->music_settings_reload(); // S:/SystemSettings/Music.cfg（YM2203 SSG の大きさ）
    if (sgx->music_play(path, flags)) {
        sgx_music_info_t mi;
        sgx->music_info((&mi));
        if (have_bm)
            sgx->set_mode(SGX_MODE_TEXT);
        sayf("\x1b[2J\x1b[1;1Hvgmplay: %s: %s\n", path, mi.error);
        return 1;
    }
    sgx_music_info_t mi;
    sgx->music_info((&mi));
    if (have_bm) {
        viz_alloc();
        win_make();
        if ((!viz_begin())) {
            have_viz = ((have_bm = false));
            sgx->set_mode(SGX_MODE_TEXT);
        }
    }

    char mix_msg[64] = "";
    bool paused = false;
    unsigned last_und = 0, vol_pct = 100u; // 0..200% (100% = 127, 200% = 254)

    if (have_bm) {
        draw_vgm_static(path, (&mi));
        draw_vgm_info((&mi), flags, mix_msg);
        draw_vgm_status((&mi), flags, vol_pct, paused);
    } else {
        const char *slash = strrchr(path, '/');
        say("\x1b[2J\x1b[1;1H");
        sayf("  VGMPLAY  %s\n\n", (slash ? (slash + 1) : path));
        if (mi.title[0])
            sayf("  %s\n", mi.title);
        if ((mi.game[0] || mi.system[0]))
            sayf("  %s%s%s\n", mi.game, (mi.system[0] ? " / " : ""), mi.system);
        if (mi.author[0])
            sayf("  %s\n", mi.author);
        say("\x1b[8;1H");
        chips_say(mi.chips);
        if ((sgx->size >= (offsetof(sgx_api_t, music_voice_chip) +
                           sizeof(sgx->music_voice_chip)))) { // ABI 4.6
            uint32_t vc[VGM_MAX_OUT] = {0};
            for (unsigned k = 0; ((k < mi.voices) && (k < VGM_MAX_OUT)); (k++))
                vc[k] = sgx->music_voice_chip(k);
            say("\x1b[9;1H");
            voices_say(vc, mi.voices);
        }
        if ((flags & SGX_MUSIC_LOOP))
            say("  (loop forever)\n");
        say("\x1b[12;1H  Space: pause   + / -: volume (200%)   m: reload mix   ESC: quit\n");
    }

    uint32_t next_status = sgx->ms();
    for (;;) {
        sgx->music_info((&mi));
        if (((mi.state == SGX_MUSIC_ENDED) || (mi.state == SGX_MUSIC_IDLE)))
            break;
        if ((mi.state == SGX_MUSIC_ERROR)) {
            if (have_bm) {
                char eb[160];
                snprintf(eb, sizeof eb, "vgmplay: %s", mi.error);
                row_text(24, eb, C_DIM, true);
            } else {
                sayf("\x1b[14;1Hvgmplay: %s\n", mi.error);
            }
            break;
        }
        if (((have_viz && (!paused)) && (mi.state == SGX_MUSIC_PLAYING))) {
            unsigned want = ((FFT_N * freq_div));
            if ((want > TAP_MAX))
                want = TAP_MAX;
            const unsigned n = sgx->music_tap(pcm, want);
            if ((n >= FFT_N))
                viz_push(pcm, n);
            else
                sgx->wait_frames(1);
        }
        const uint32_t now = sgx->ms();
        if (((int32_t)(now - next_status) >= 0)) {
            next_status = ((now + 250u));
            if (have_bm) {
                if ((!help_on))
                    draw_vgm_status((&mi), flags, vol_pct, paused);
            } else {
                sayf(
                    "\x1b[10;1H  %lu:%02lu / %s%lu:%02lu   loop %u   voices %u   vol %u%%   load %u%%   underruns %u   %s\x1b[K",
                    (unsigned long)(mi.pos_ms / 60000u),
                    (unsigned long)((mi.pos_ms / 1000u) % 60u),
                    ((flags & SGX_MUSIC_LOOP) ? "(" : ""),
                    (unsigned long)(mi.len_ms / 60000u),
                    (unsigned long)((mi.len_ms / 1000u) % 60u), mi.loops,
                    mi.voices, vol_pct, mi.load_pct, mi.underruns,
                    (paused ? "PAUSED" : ""));
                if ((mi.underruns > (last_und + 2u)))
                    sayf("\x1b[11;1H  underrun at %lu:%02lu\x1b[K",
                         (unsigned long)(mi.pos_ms / 60000u),
                         (unsigned long)((mi.pos_ms / 1000u) % 60u));
                last_und = mi.underruns;
            }
        }
        for (int k; ((k = sgx->key(false)) >= 0);) {
            k &= 0xFF;
            if ((have_bm && (k == SGX_KEY_F(1)))) {
                help_on = (!help_on);
                if (help_on)
                    draw_vgm_help();
                else {
                    draw_vgm_static(path, (&mi));
                    draw_vgm_info((&mi), flags, mix_msg);
                    draw_freq_labels();
                    draw_vgm_status((&mi), flags, vol_pct, paused);
                }
                continue;
            }
            if ((help_on && (k == 0x1B))) {
                help_on = false;
                draw_vgm_static(path, (&mi));
                draw_vgm_info((&mi), flags, mix_msg);
                draw_freq_labels();
                draw_vgm_status((&mi), flags, vol_pct, paused);
                continue;
            }
            if ((k == 0x1B))
                goto done;
            if ((k == ' ')) {
                paused = (!paused);
                sgx->music_pause(paused);
            }
            if ((((k == '+') || (k == ';')) || (k == '='))) {
                vol_pct = ((((vol_pct + 10u) > 200u) ? 200u : (vol_pct + 10u)));
                sgx->music_volume(((vol_pct * 127u) / 100u));
                if ((have_bm && (!help_on)))
                    draw_vgm_status((&mi), flags, vol_pct, paused);
            }
            if (((k == '-') || (k == '_'))) {
                vol_pct = (((vol_pct > 10u) ? (vol_pct - 10u) : 0u));
                sgx->music_volume(((vol_pct * 127u) / 100u));
                if ((have_bm && (!help_on)))
                    draw_vgm_status((&mi), flags, vol_pct, paused);
            }
            if ((have_bm && ((k == 'r') || (k == 'R')))) {
                freq_div = (((freq_div >= 4u) ? 1u : (freq_div << 1)));
                if ((!help_on)) {
                    draw_vgm_info((&mi), flags, mix_msg);
                    draw_freq_labels();
                }
            }
            if (((k == 'm') &&
                 (sgx->size >= (offsetof(sgx_api_t, music_ssg_pct) +
                                sizeof(sgx->music_ssg_pct))))) {
                const int rc = sgx->music_settings_reload();
                if ((sgx->size >= (offsetof(sgx_api_t, music_sn_pct) +
                                   sizeof(sgx->music_sn_pct))))
                    snprintf(mix_msg, sizeof mix_msg,
                             "  mix SSG %u%% SN %u%%%s", sgx->music_ssg_pct(),
                             sgx->music_sn_pct(), (rc ? "!" : ""));
                else
                    snprintf(mix_msg, sizeof mix_msg, "  mix SSG %u%%%s",
                             sgx->music_ssg_pct(), (rc ? "!" : ""));
                if (have_bm) {
                    if ((!help_on))
                        draw_vgm_info((&mi), flags, mix_msg);
                } else {
                    sayf("\x1b[13;1H %s\x1b[K", mix_msg);
                }
            }
        }
        if (sgx->stop_requested())
            break;
        sgx->sleep_us((have_viz ? 1000u : 25000u));
    }
done:
    sgx->music_stop();
    viz_end();
    if ((!have_bm))
        say("\x1b[14;1H");
    return 0;
}

typedef struct {
    const char *path;
    unsigned flags;
    bool text_only;
    int rc;
} fw_arg_t;
static void fw_task(void *arg) {
    fw_arg_t *a = arg;
    a->rc = run_play_fw(a->path, a->flags, a->text_only);
}

static int play_fw(const char *path, unsigned flags, bool text_only) {
    fw_arg_t a = {path, flags, text_only, 0};
    sgx_task_t *t =
        sgx->task_create(fw_task, (&a), 8192u, 1u, false, "vgmplay player");
    if ((!t))
        return run_play_fw(path, flags, text_only);
    (void)sgx->task_join(t, SGX_WAIT_FOREVER);
    return a.rc;
}

// -bench: 鳴らさずに頭から 20 秒ぶんを全力で作り、実時間の何 % かかったかを出す（ymfm の手直しの測り。2026-11-08）
static int bench(const char *path) {
    sgx->set_mode(1);
    int err = 0;
    sgx_file_t *f = sgx->ra_open(path, (&err));
    if ((!f)) {
        sayf("bench: cannot open %s (%d)\n", path, err);
        return 1;
    }
    const uint32_t size = sgx->ra_size(f);
    uint8_t *raw = ((size ? sgx->psram_alloc(size, 8) : NULL));
    if ((!raw)) {
        sgx->ra_close(f);
        return 1;
    }
    for (uint32_t off = 0; (off < size);) {
        const uint32_t n = ((((size - off) < 65536u) ? (size - off) : 65536u));
        if (sgx->ra_read(f, off, (raw + off), n)) {
            sgx->ra_close(f);
            return 1;
        }
        off += n;
    }
    sgx->ra_close(f);
    const vgm_mem_t mem = {m_alloc, m_free, m_alloc_fast, m_free_fast};
    vgm_set_mem((&mem));
    const char *e = vgm_open(raw, size);
    if (e) {
        sayf("bench: %s\n", e);
        return 1;
    }
    int16_t *outs[VGM_MAX_OUT] = {outb[0], outb[1], outb[2], outb[3]};
    const uint32_t want = ((20u * VGM_OUT_RATE));
    uint32_t done = 0;
    const uint64_t t0 = sgx->us();
    while ((done < want)) {
        const unsigned n = vgm_render_multi(outs, CHUNK);
        if ((!n))
            break;
        done += n;
    }
    const uint64_t dt = ((sgx->us() - t0));
    const unsigned pct =
        ((done ? (unsigned)(((dt * VGM_OUT_RATE) / 10000u) / done) : 0u));
    sayf(
        "BENCH %s frames %lu us %lu load %u%%  state opn %p %p opm %p ssg %p\n",
        path, (unsigned long)done, (unsigned long)dt, pct, vgm_ymfm_state(0),
        vgm_ymfm_state(1), vgm_ymfm_state(2), vgm_ymfm_state(3));
    vgm_close();
    return 0;
}

// -test <秒> <フォルダ>: フォルダ（と 1 段下のフォルダ）の .vgm / .vgz を 1 曲ずつ、ファームの音楽の口で <秒> 鳴らし、
// 結果を 1 行ずつ UART のログへ出す（2026-11-13、実機で G:/VGZs の全曲を確かめるため）。ESC で止める。
//   VGMTEST <パス>\t<状態>\tchips <16 進>\tload <%>\tunder <始めの 1 秒より後に増えた数>\tpos <ms>\t<誤り>
#define TEST_MAX 2048u
#define TEST_POOL                                                              \
    (160u * 1024u) // 名前を詰めて置く（曲の展開に PSRAM の大きい塊を残す）
typedef struct {
    char *pool;
    uint32_t used, cap;
    uint32_t *off;
    unsigned n;
    const char *base;
    bool dirs;
} tlist_t;
static void tl_add(const sgx_dirent_t *e, void *user) {
    tlist_t *t = user;
    if (((((t->n >= TEST_MAX) || (e->name_len == 0u)) ||
          (e->name_len > 120u)) ||
         (e->name[0] == '.')))
        return;
    const unsigned need =
        (((((unsigned)strlen(t->base) + 1u) + e->name_len) + 1u));
    if ((((t->used + need) > t->cap) || (t->n >= (t->dirs ? 256u : TEST_MAX))))
        return;
    const bool vgm =
        (((e->name_len > 4u) &&
          ((((!strncmp(((e->name + e->name_len) - 4u), ".vgz", 4)) ||
             (!strncmp(((e->name + e->name_len) - 4u), ".vgm", 4))) ||
            (!strncmp(((e->name + e->name_len) - 4u), ".VGZ", 4))) ||
           (!strncmp(((e->name + e->name_len) - 4u), ".VGM", 4)))));
    if ((t->dirs ? (!e->is_dir) : (e->is_dir || (!vgm))))
        return;
    t->off[(t->n++)] = t->used;
    t->used += (((uint32_t)snprintf((t->pool + t->used), need, "%s/%.*s",
                                    t->base, (int)e->name_len, e->name) +
                 1u));
}
static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    sgx->log(b,
             ((n < 0) ? 0u
                      : (((unsigned)n >= sizeof b) ? ((unsigned)sizeof b - 1u)
                                                   : (unsigned)n)));
}
static int run_test(unsigned secs, const char *dir) {
    sgx->set_mode(1);
    char *fpool = sgx->psram_alloc(TEST_POOL, 8),
         *dpool = sgx->psram_alloc((TEST_POOL / 4u), 8);
    uint32_t *foff = sgx->psram_alloc((TEST_MAX * 4u), 8),
             *doff = sgx->psram_alloc((256u * 4u), 8);
    if (((((!fpool) || (!dpool)) || (!foff)) || (!doff))) {
        say("test: no memory\n");
        return 1;
    }
    tlist_t tf = {fpool, 0, TEST_POOL, foff, 0, dir, false},
            td = {dpool, 0, ((TEST_POOL / 4u)), doff, 0, dir, true};
    (void)sgx->list(dir, tl_add, (&tf));
    (void)sgx->list(dir, tl_add, (&td));
    for (unsigned i = 0; ((i < td.n) && (i < 256u)); (i++)) {
        tf.base = ((dpool + doff[i]));
        (void)sgx->list(tf.base, tl_add, (&tf));
    }
    logf_("VGMTEST BEGIN %s files %u secs %u\n", dir, tf.n, secs);
    unsigned ok = 0, bad = 0;
    for (unsigned i = 0; (i < tf.n); (i++)) {
        sayf("\x1b[2J\x1b[1;1H  VGMTEST %u / %u\n  %s\n", (i + 1u), tf.n,
             (fpool + foff[i]));
        sgx_music_info_t mi;
        const int rc = sgx->music_play((fpool + foff[i]), 0);
        const uint32_t t0 = sgx->ms();
        unsigned und1 = 0, maxload = 0;
        bool und1_set = false, stop = false;
        memset((&mi), 0, sizeof mi);
        while (((!rc) && ((sgx->ms() - t0) < (secs * 1000u)))) {
            sgx->sleep_us(100000);
            sgx->music_info((&mi));
            if ((mi.load_pct > maxload))
                maxload = mi.load_pct;
            if (((!und1_set) && ((sgx->ms() - t0) >= 1000u))) {
                und1 = mi.underruns;
                und1_set = true;
            }
            if ((((mi.state == SGX_MUSIC_ERROR) ||
                  (mi.state == SGX_MUSIC_ENDED)) ||
                 (mi.state == SGX_MUSIC_IDLE)))
                break;
            for (int k; ((k = sgx->key(false)) >= 0);)
                if (((k & 0xFF) == 0x1B))
                    stop = true;
            if (stop)
                break;
        }
        sgx->music_info((&mi));
        const unsigned und = ((
            (und1_set && (mi.underruns >= und1)) ? (mi.underruns - und1) : 0u));
        const bool good =
            ((((!rc) && (mi.state != SGX_MUSIC_ERROR)) && (mi.pos_ms > 0u)));
        if (good)
            ok++;
        else
            bad++;
        logf_("VGMTEST %s\t%s\tchips %lx\tload %u\tunder %u\tpos %lu\t%s\n",
              (fpool + foff[i]), (good ? "OK" : "NG"), (unsigned long)mi.chips,
              maxload, und, (unsigned long)mi.pos_ms,
              (rc ? "play refused"
                  : ((mi.state == SGX_MUSIC_ERROR) ? mi.error : "")));
        sgx->music_stop();
        if (stop)
            break;
    }
    logf_("VGMTEST END ok %u ng %u\n", ok, bad);
    sgx->psram_free(fpool);
    sgx->psram_free(dpool);
    sgx->psram_free(foff);
    sgx->psram_free(doff);
    return ((bad ? 1 : 0));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if (((argc >= 3) &&
         (!strcmp(argv[1],
                  "-wav")))) { // -wav [出力.wav] <入力.vgm|.vgz>（ABI 4.7）
        if ((sgx->size < (offsetof(sgx_api_t, music_render_progress) +
                          sizeof(sgx->music_render_progress)))) {
            say("vgmplay: this firmware does not support -wav (ABI 4.7 is needed)\n");
            return 2;
        }
        const char *in = (((argc >= 4) ? argv[3] : argv[2]));
        char def[256];
        const char *out = argv[2];
        if ((argc < 4)) { // 出力を省いたら、入力と同じ場所の .wav
            snprintf(def, sizeof def, "%s", in);
            char *dot = strrchr(def, '.');
            if ((dot && (!strchr(dot, '/'))))
                snprintf(dot, (size_t)((def + sizeof def) - dot), ".wav");
            else
                snprintf((def + strlen(def)), (sizeof def - strlen(def)),
                         ".wav");
            out = def;
        }
        sgx->set_mode(1);
        say("\x1b[2J\x1b[1;1H  VGMPLAY -wav\n\n");
        sayf(
            "  %s\n  -> %s\n\n  rendering at 96 kHz / 24 bit...\n  (progress is on the console)\n",
            in, out);
        const int rc = sgx->music_render_wav(in, out);
        if (rc) {
            sayf("\n  failed (%d): %s\n", rc, sgx->strerror(rc));
            return 1;
        }
        say("\n  done\n");
        return 0;
    }
    if (((argc >= 3) && (!strcmp(argv[1], "-bench"))))
        return bench(argv[2]);
    if (((argc >= 4) && (!strcmp(argv[1], "-test"))))
        return run_test((unsigned)atoi(argv[2]), argv[3]);
    if (((argc < 2) || ((argc < 3) && (!strcmp(argv[1], "-local"))))) {
        say("usage: vgmplay [-loop] [-text] <file.vgm|.vgz>   (-local: the engine inside this program, -bench: measure,\n"
            "                -wav [out.wav] <file>: render to 96 kHz / 24 bit WAV)\n");
        return 2;
    }
    if (strcmp(argv[1], "-local")) {
        unsigned flags = 0;
        bool text_only = false;
        int ai = 1;
        while ((ai < argc)) {
            if ((!strcmp(argv[ai], "-loop"))) {
                flags |= SGX_MUSIC_LOOP;
                ai++;
            } else if ((!strcmp(argv[ai], "-text"))) {
                text_only = true;
                ai++;
            } else
                break;
        }
        if ((ai >= argc)) {
            say("usage: vgmplay [-loop] [-text] <file.vgm|.vgz>\n");
            return 2;
        }
        return play_fw(argv[ai], flags, text_only);
    }
    const char *path =
        argv[2]; // -local: 前の版（この SGX の中のエンジンで鳴らす）
    sgx_video_info_t vi;
    sgx->video_info((&vi));
    const bool fb_was = sgx->fb_visible();
    // 鳴らす間はテキストだけの画面（モード 1）にする（2026-11-08）: FB を出したままだと、取得の間このタスクが待たされて
    // 作る時間が倍近くかかり、SegaPCM の曲で負荷が 110% に張り付いた。Ruby・MicroPython が走るときと同じ作法
    const char *me = sgx->set_mode(1);
    say("\x1b[2J\x1b[1;1H  VGMPLAY  loading...\n");
    sayf("\x1b[13;1H  screen: %s / %s, FB %s -> mode 1%s\n",
         (vi.mode_name ? vi.mode_name : "?"), (vi.fb_name ? vi.fb_name : "?"),
         (fb_was ? "shown" : "hidden"), (me ? " (refused)" : ""));
    int err = 0;
    sgx_file_t *f = sgx->ra_open(path, (&err));
    if ((!f)) {
        sayf("vgmplay: cannot open %s (%d)\n", path, err);
        return 1;
    }
    const uint32_t size = sgx->ra_size(f);
    uint8_t *raw = ((size ? sgx->psram_alloc(size, 8) : NULL));
    if ((!raw)) {
        sgx->ra_close(f);
        sayf("vgmplay: not enough memory for %s\n", path);
        return 1;
    }
    for (uint32_t off = 0;
         (off < size);) { // ra_read は求めた長さをちょうど読む（成功で 0）
        const uint32_t n = ((((size - off) < 65536u) ? (size - off) : 65536u));
        if (sgx->ra_read(f, off, (raw + off), n)) {
            sgx->ra_close(f);
            sayf("vgmplay: read error\n");
            return 1;
        }
        off += n;
    }
    sgx->ra_close(f);
    const vgm_mem_t mem = {m_alloc, m_free, m_alloc_fast, m_free_fast};
    vgm_set_mem((&mem));
    const char *e = vgm_open(raw, size);
    if (e) {
        sayf("vgmplay: %s: %s\n", path, e);
        return 1;
    }
    const vgm_info_t *in = vgm_info();

    const char *slash = strrchr(path, '/');
    say("\x1b[2J\x1b[1;1H");
    sayf("  VGMPLAY  %s  (VGM %x.%02x)\n\n", (slash ? (slash + 1) : path),
         (unsigned)(in->version >> 8), (unsigned)(in->version & 0xFFu));
    if (in->track[0])
        sayf("  %s\n", in->track);
    if (in->track_jp[0])
        sayf("  %s\n", in->track_jp);
    if ((in->game[0] || in->system[0]))
        sayf("  %s%s%s\n", in->game, (in->system[0] ? " / " : ""), in->system);
    if (in->author[0])
        sayf("  %s\n", in->author);
    uint32_t oc[VGM_MAX_OUT];
    const unsigned nout =
        vgm_outputs(oc); // チップごとの出力 = ポート 0〜nout-1
    say("\x1b[8;1H");
    chips_say(in->chips);
    say("\x1b[9;1H");
    voices_say(oc, nout);
    if (in->unsupported)
        say("  (some chips of this song are not supported)\n");
    say("\x1b[12;1H  Space: pause   L: loop forever on/off   ESC: quit\n");
    for (unsigned k = 0; (k < nout); (k++)) {
        const int so = sgx->stream_open(k, VGM_OUT_RATE);
        if (so) {
            sayf("\x1b[14;1Hvgmplay: stream_open(%u) failed (%d)\n", k, so);
            for (unsigned j = 0; (j < k); (j++))
                sgx->stream_close(j);
            vgm_close();
            return 1;
        }
    }
    int16_t *outs[VGM_MAX_OUT] = {outb[0], outb[1], outb[2], outb[3]};

    bool paused = false, forever = false;
    unsigned have = 0, at = 0;
    uint64_t busy_us = 0, fed = 0;
    uint32_t last_ui = 0;
    uint64_t win_busy = 0,
             win_fed = 0; // 0.25 秒の窓の負荷（山を見る。2026-11-08）
    unsigned peak = 0, last_und = 0;
    const uint64_t total =
        (((uint64_t)in->total_samples +
          (in->loop_samples ? in->loop_samples : 0u))); // 既定の 2 回まわし
    while ((!sgx->stop_requested())) {
        for (int k; ((k = sgx->key(false)) >= 0);) {
            k &= 0xFF;
            if ((k == 0x1B))
                goto done;
            if ((k == ' '))
                paused = (!paused);
            if (((k == 'l') || (k == 'L'))) {
                forever = (!forever);
                vgm_set_loops((forever ? 0u : 2u));
            }
        }
        if ((!paused)) {
            for (;;) {
                unsigned space =
                    CHUNK; // どのポートにも書ける分だけ作る（ポートごとに同じ時間を進める）
                for (unsigned k = 0; (k < nout); (k++)) {
                    const unsigned sp = sgx->stream_space(k);
                    if ((sp < space))
                        space = sp;
                }
                if ((at >= have)) {
                    if ((space < 64u))
                        break;
                    const uint64_t t0 = sgx->us();
                    have = vgm_render_multi(outs, space);
                    at = 0;
                    const uint64_t dt = ((sgx->us() - t0));
                    busy_us += dt;
                    win_busy += dt;
                    if ((!have))
                        break;
                }
                unsigned give = ((have - at));
                for (unsigned k = 0; (k < nout); (k++)) {
                    const unsigned sp = sgx->stream_space(k);
                    if ((sp < give))
                        give = sp;
                }
                if ((!give))
                    break;
                for (unsigned k = 0; (k < nout); (k++))
                    (void)sgx->stream_write(k, (outb[k] + (at * 2u)), give);
                at += give;
                fed += give;
                win_fed += give;
            }
        }
        if (((vgm_ended() && (at >= have)) && (sgx->stream_space(0) >= 1000u)))
            break; // 鳴らし切った
        const uint32_t now = sgx->ms();
        if (((now - last_ui) >= 250u)) {
            last_ui = now;
            char a[16], b[16];
            mmss(a, sizeof a, fed);
            mmss(b, sizeof b, total);
            const unsigned load =
                ((fed ? (unsigned)(((busy_us * VGM_OUT_RATE) / 10000u) / fed)
                      : 0u)); // 作るのにかかった時間 / 曲の時間（%）
            unsigned und = 0;
            for (unsigned k = 0; (k < nout); (k++))
                und += sgx->stream_underruns(k);
            const unsigned wl =
                ((win_fed ? (unsigned)(((win_busy * VGM_OUT_RATE) / 10000u) /
                                       win_fed)
                          : 0u));
            if ((wl > peak))
                peak = wl;
            win_busy = ((win_fed = 0));
            sayf(
                "\x1b[10;1H  %s / %s   loop %u%s   voices %u   load %u%% (peak %u%%)   underruns %u   %s\x1b[K",
                a, (forever ? "--" : b), vgm_loops_done(),
                (forever ? " (forever)" : ""), nout, load, peak, und,
                (paused ? "PAUSED" : ""));
            if ((und > (last_und + 2u)))
                sayf("\x1b[11;1H  underrun at %s (load %u%%)\x1b[K", a,
                     wl); // 始め・終わりの分を除いて、増えた所
            last_und = und;
        }
        sgx->sleep_us(2000);
    }
done:
    for (unsigned k = 0; (k < nout); (k++))
        sgx->stream_close(k);
    vgm_close();
    say("\x1b[14;1H");
    return 0;
}
