// 音楽 CD のスペクトログラム（2026-10-30、画面モード 7）。説明は fcdviz.h。
// FFT は 256 点（44.1kHz で約 5.8ms、128 本の表示 bin は 0〜22kHz）。窓は Hann。
#include "fcdviz.h"
#include "fcdviz_tables.h"
#include "sgx_spectrum.h"
#include "dsp/fft_f32.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "video/bitmap8.h"
#include "video/vga.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define FFT_N 256u
#define TAP_MAX 4096u
#define SP_W 128u
#define SP_H 128u
#define SP_LX 16u
#define SP_RX 176u
#define SP_Y 48u
#define CD_RATE 44100u

#define UI_BG 64u
#define UI_FG 65u
#define UI_DIM 66u

// FFT の作業場（2026-10-30: CD の間だけ取る。窓は fcdviz_tables.h、回転子は src/dsp/fft_tab.c）。
// 複素数を (実部, 虚部) の順に並べる（2026-10-31: 計算は src/dsp/fft_f32 のアセンブラ）
#define FFT_BYTES FFT_WORK_BYTES(FFT_N) // 複素数 256 個 + 回転子の表（65 個）
#define FFT_LOG2 8u
static float *fx;
static float
    *dec_work; // PSRAM 上のデシメーション作業場（2048 + 1024 float = 12KB）
static volatile unsigned freq_div =
    1u; // 表示レンジ分母: 1, 2, 4, 8（r キーで切替）
static volatile unsigned max_freq_div =
    4u; // 上限分母（CD・VGM とも 4。【2026-11-28 ユーザー指示】CD も 1/4 まで。以前は 8）

// 横 3 x 縦 7 ドットのミニフォント（周波数レンジ表示用: 左端 x=0..15 / 右端 x=304..319）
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

static unsigned mini_width(const char *s) {
    unsigned w = 0;
    for (; (*s); (s++))
        w += ((((*s) == '.') ? 2u : 4u));
    return ((w ? (w - 1u) : 0u));
}

static void bm_put(uint8_t *bm, unsigned x, unsigned y, uint8_t c) {
    if (((x < BM8_W) && (y < BM8_H)))
        bm[((y * BM8_W) + x)] = c;
}

static void bm_fill(uint8_t *bm, unsigned x, unsigned y, unsigned w, unsigned h,
                    uint8_t c) {
    if (((x >= BM8_W) || (y >= BM8_H)))
        return;
    if (((x + w) > BM8_W))
        w = ((BM8_W - x));
    if (((y + h) > BM8_H))
        h = ((BM8_H - y));
    for (unsigned r = 0; (r < h); (r++))
        memset(((bm + ((y + r) * BM8_W)) + x), c, w);
}

static void bm_mini_text(uint8_t *bm, unsigned x, unsigned y, const char *s,
                         uint8_t c) {
    for (; (*s); (s++)) {
        const uint8_t *g = mini_glyph3x7((*s));
        const unsigned adv = ((((*s) == '.') ? 2u : 4u));
        if (g) {
            if (((*s) == '.')) {
                bm_put(bm, x, (y + 6u), c);
            } else {
                for (unsigned r = 0; (r < 7u); (r++))
                    for (unsigned b = 0; (b < 3u); (b++))
                        if ((g[r] & (4u >> b)))
                            bm_put(bm, (x + b), (y + r), c);
            }
        }
        x += adv;
    }
}

// モード 7 面の左端 (x=0..15) と右端 (x=304..319) の上下に横 3x縦 7 ドットで **KHz を表示
static void draw_freq_labels(void) {
    uint8_t *bm = bm8_vram();
    if ((!bm))
        return;
    const unsigned div = ((freq_div ? freq_div : 1u));
    const unsigned top10 = (unsigned)(((uint64_t)CD_RATE / (2u * div)) / 100u);
    char top_s[12];
    if ((top10 >= 100u))
        snprintf(top_s, sizeof top_s, "%u", (top10 / 10u));
    else
        snprintf(top_s, sizeof top_s, "%u.%u", (top10 / 10u), (top10 % 10u));

    bm_fill(bm, 0, SP_Y, SP_LX, SP_H, UI_BG);
    bm_fill(bm, (SP_RX + SP_W), SP_Y, (BM8_W - (SP_RX + SP_W)), SP_H, UI_BG);

    const unsigned y_top = SP_Y;
    const unsigned y_bot = (((SP_Y + SP_H) - 16u));
    const unsigned w_top = mini_width(top_s);
    const unsigned w_khz = mini_width("KHz");
    const unsigned w_zero = mini_width("0");

    const unsigned lx_top =
        (((SP_LX > (w_top + 1u)) ? ((SP_LX - w_top) - 1u) : 0u));
    const unsigned lx_khz =
        (((SP_LX > (w_khz + 1u)) ? ((SP_LX - w_khz) - 1u) : 0u));
    const unsigned lx_zero =
        (((SP_LX > (w_zero + 1u)) ? ((SP_LX - w_zero) - 1u) : 0u));
    bm_mini_text(bm, lx_top, y_top, top_s, UI_FG);
    bm_mini_text(bm, lx_khz, (y_top + 8u), "KHz", UI_DIM);
    bm_mini_text(bm, lx_zero, y_bot, "0", UI_FG);
    bm_mini_text(bm, lx_khz, (y_bot + 8u), "KHz", UI_DIM);

    const unsigned rx = (((SP_RX + SP_W) + 2u));
    bm_mini_text(bm, rx, y_top, top_s, UI_FG);
    bm_mini_text(bm, rx, (y_top + 8u), "KHz", UI_DIM);
    bm_mini_text(bm, rx, y_bot, "0", UI_FG);
    bm_mini_text(bm, rx, (y_bot + 8u), "KHz", UI_DIM);

    bm8_flush(0, SP_Y, SP_LX, SP_H);
    bm8_flush((SP_RX + SP_W), SP_Y, (BM8_W - (SP_RX + SP_W)), SP_H);
}

// dBFS x 10（-600 まで）。fadc.c と同じ近似（libm の log10f を SRAM に引かない）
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

// 1 チャンネルぶんの 128 列（上 = 高い周波数、下 = 低い周波数）
static inline uint32_t rbit32(uint32_t v) {
#if defined(__ARM_ARCH)
    __asm("rbit %0, %1"
          : "=r"(v)
          : "r"(v)); // GCC 10 には __builtin_arm_rbit / __rbit の実体が無い
    return v;
#else
    v = ((((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1)));
    v = ((((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2)));
    v = ((((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4)));
    return __builtin_bswap32(v);
#endif
}

// 11 タップ Half-Band FIR による 1/2 デシメーション（mplay / vgmplay と共通係数）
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

static void spectrum(const int16_t *pcm, unsigned frames, unsigned ch,
                     uint8_t *col) {
    const unsigned div = ((freq_div ? freq_div : 1u));
    unsigned dec_div = 1u;
    if (dec_work) {
        while ((((dec_div < div) && ((FFT_N * (dec_div << 1)) <= frames)) &&
                ((FFT_N * (dec_div << 1)) <= TAP_MAX)))
            dec_div <<= 1;
    }
    if ((dec_div == 1u)) {
        unsigned start = 0;
        const int16_t *src_p = pcm;
        if ((frames < FFT_N))
            start = ((FFT_N - frames));
        else
            src_p = ((pcm + ((frames - FFT_N) * 2u)));
        for (unsigned i = 0; (i < FFT_N);
             (i++)) { // 窓を掛け、ビット反転の位置へ置く
            const float s =
                (((i >= start)
                      ? ((float)src_p[(((i - start) * 2u) + ch)] / 32768.0f)
                      : 0.0f));
            const unsigned j = ((rbit32(i) >> (32u - FFT_LOG2)));
            fx[(2u * j)] = ((s * fcdviz_win[i]));
            fx[((2u * j) + 1u)] = 0.0f;
        }
    } else {
        const unsigned need = ((FFT_N * dec_div));
        const int16_t *src_p = ((pcm + ((frames - need) * 2u)));
        float *dec_a = dec_work;
        float *dec_b = ((dec_work + (TAP_MAX / 2u)));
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
        for (unsigned i = 0; (i < FFT_N); (i++)) {
            const unsigned j = ((rbit32(i) >> (32u - FFT_LOG2)));
            fx[(2u * j)] = ((cur[i] * fcdviz_win[i]));
            fx[((2u * j) + 1u)] = 0.0f;
        }
    }
    fft_cf32_stages(fx, FFT_LOG2, 0u, (fx + (2u * FFT_N)));
    float mags[128];
    fft_cf32_mag(fx, mags, 128u);
    const float span = ((((float)SP_H * (float)dec_div) / (float)div));
    for (unsigned y = 0; (y < SP_H); (y++)) {
        const float fbin = ((((float)y * span) / (float)SP_H));
        const unsigned b0 = (unsigned)fbin;
        const unsigned b1 = ((((b0 + 1u) < 128u) ? (b0 + 1u) : 127u));
        const float frac = ((fbin - (float)b0));
        const float mval = (((mags[b0] * (1.0f - frac)) + (mags[b1] * frac)));
        // Hann のコヒーレント利得 0.5 を戻す（全振幅の正弦で 1.0 になる）
        float mag = (((mval / (float)(FFT_N / 2u)) * 2.0f));
        if ((mag > 1.0f))
            mag = 1.0f;
        const int d = db10((uint32_t)(mag * 32767.0f));
        col[(127u - y)] =
            (uint8_t)sgx_spectrum_index(d); // 1 色 = 1 dB（0 dBFS = 60）
    }
}

static unsigned off_l, off_r; // 表示する列のずれ（bm8_line が循環して読む）

bool fcdviz_begin(void) {
    uint8_t *bm = bm8_vram();
    if ((!bm))
        return false;
    if ((!fx)) { // FFT の作業場は CD の間だけ SRAM に（PSRAM は非キャッシュで 16ms かかった）
        fx = app_alloc(FFT_BYTES, 8, "cdviz fft");
        if ((!fx))
            return false;
        fft_make_qtab((fx + (2u * FFT_N)),
                      FFT_N); // 回転子の表は CD の間ずっと使う
    }
    if ((!dec_work)) {
        dec_work =
            pmem_alloc((((TAP_MAX / 2u) + (TAP_MAX / 4u)) * sizeof(float)), 8,
                       VMEM_PLANE, "cdviz dec");
    }
    memset(bm, 0, (BM8_W * BM8_H));
    off_l = ((off_r = 0));
    freq_div = 1u;
    bm8_wrap_clear();
    bm8_wrap_set(SP_LX, SP_W, 0);
    bm8_wrap_set(SP_RX, SP_W, 0);
    for (unsigned i = 0; (i < 64u);
         (i++)) { // 0 dBFS = 60、+3 dB = 63、-60 dB 以下 = 0（sgx_spectrum.h）
        const uint8_t *c = sgx_spectrum_rgb[i];
        bm8_set_palette(i, RGB((c[0] >> 3), (c[1] >> 3), (c[2] >> 3)));
    }
    bm8_set_palette(UI_BG, RGB(0, 0, 0));
    bm8_set_palette(UI_FG, RGB(31, 31, 31));
    bm8_set_palette(UI_DIM, RGB(20, 20, 20));
    bm8_flush(0, 0, BM8_W, BM8_H);
    draw_freq_labels();
    return true;
}

void fcdviz_set_max_range(unsigned max_div) {
    if ((max_div < 1u))
        max_div = 1u;
    if ((max_div > 16u))
        max_div = 16u;
    max_freq_div = max_div;
    if ((freq_div > max_div)) {
        freq_div = 1u;
        draw_freq_labels();
    }
}

unsigned fcdviz_cycle_range(void) {
    const unsigned lim = ((max_freq_div ? max_freq_div : 8u));
    freq_div = (((freq_div >= lim) ? 1u : (freq_div << 1)));
    draw_freq_labels();
    return freq_div;
}

unsigned fcdviz_get_range(void) {
    return ((freq_div ? freq_div : 1u));
}

void fcdviz_end(void) {
    if (dec_work) {
        pmem_free(dec_work);
        dec_work = NULL;
    }
    if (fx) {
        app_free(fx);
        fx = NULL;
    }
}

// タスク版では USB に順番を譲る（fcdviz_task.c が上書きする。ホスト試験では何もしない）
__attribute__((weak)) void fcdviz_yield(void) {
}

void fcdviz_push(const int16_t *pcm, unsigned frames) {
    uint8_t *bm = bm8_vram();
    if (((((!bm) || (!pcm)) || (!frames)) || (!fx)))
        return;
    uint8_t col[2][SP_H];
    spectrum(pcm, frames, 0, col[0]);
    fcdviz_yield();
    spectrum(pcm, frames, 1, col[1]);
    // 列は 128 本の循環バッファ。いちばん新しい列を、右端に出る所へ書く。
    // 全体をずらすのは表示の読み出し位置（off_l/off_r）だけで済ませる（PSRAM の memmove をしない）
    const unsigned sl = off_l;
    const unsigned sr = off_r;
    for (unsigned y = 0; (y < SP_H); (y++)) {
        uint8_t *row = ((bm + ((SP_Y + y) * BM8_W)));
        row[(SP_LX + sl)] = col[0][y];
        row[(SP_RX + sr)] = col[1][y];
    }
    off_l = (((off_l + 1u) & (SP_W - 1u)));
    off_r = (((off_r + 1u) & (SP_W - 1u)));
    bm8_wrap_clear();
    bm8_wrap_set(SP_LX, SP_W, off_l);
    bm8_wrap_set(SP_RX, SP_W, off_r);
    bm8_flush((SP_LX + sl), SP_Y, 1, SP_H);
    bm8_flush((SP_RX + sr), SP_Y, 1, SP_H);
}
