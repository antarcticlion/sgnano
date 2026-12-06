// MPLAY.SGX: MP3 / Ogg Vorbis / WAV のプレイヤー（2026-11-07、ユーザー指示）。
//   mplay.sgx [-loop] <ファイル>   （ファイラーは拡張子の対応表 S:/SystemSettings/FileTypes.cfg から %f で渡す）
// 【2026-11-08】鳴らすのはファームの音楽の口（SGX ABI 4.4 の music_*、src/audio/music/music.c）。デコーダ（サブプロジェクト
// sgnano-audio の minimp3・stb_vorbis と WAV の流し読み）はファームの中にあり、ここは画面とキーだけ（前の版はデコーダを抱えていた）。
// 【2026-11-10】画面をモード 7 にし、音楽 CD と同じスペクトログラム（128x128 を左右 2 つ）を出す。FFT はファームの fft_real、
// 鳴らした PCM は ABI 4.9 の music_tap、列の横循環は bm_wrap_clear / bm_wrap_set（どれも CD の fcdviz と同じ）。
// Space 一時停止、← / → 10 秒戻す・進める、+ / - 音量、ESC で終わる
#include "sgx_api.h"
#include "sgx_spectrum.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

#define SEEK_MS 10000u

// CD の画面と同じ属性（背景は透過。ビットマップのスペクトログラムの上に字だけを重ねる）
#define C_TITLE (SGX_T_FG(15) | SGX_T_BG_TRANS | SGX_T_BOLD)
#define C_ACC (SGX_T_FG(10) | SGX_T_BG_TRANS)
#define C_DIM (SGX_T_FG(7) | SGX_T_BG_TRANS)

// CD の fcdviz.c と同じ置き方（320x200 のビットマップ、左右 128x128、上が高い周波数）
#define SP_W 128u
#define SP_H 128u
#define SP_LX 16u
#define SP_RX 176u
#define SP_Y 48u
#define FFT_MAX 2048u // 96kHz は 256 点（0-24kHz を 64 bin から 128 行へ）
#define TAP_MAX                                                                \
    4096u // music_tap の最大フレーム数（256 x 16 = 4096 で 1/16 まで実解像度）

static float fft_in_bss[FFT_MAX];
static float fft_mag_bss[FFT_MAX / 2u + 1u];
static float win_bss[FFT_MAX];
static int16_t pcm_bss[TAP_MAX * 2u];
static float
    dec_a[TAP_MAX / 2u]; // 多段ハーフバンド FIR デシメーション作業場（PSRAM）
static float dec_b[TAP_MAX / 4u];
static float *fft_in = fft_in_bss, *fft_mag = fft_mag_bss,
             *win = win_bss; // できれば SRAM へ
static int16_t *pcm = pcm_bss;
static uint8_t col[2][SP_H];
static unsigned fft_n,
    display_bins; // display_bins = 0〜24kHz を表す bin の数（128 行へ引き伸ばす）
static unsigned freq_div = 1; // 表示レンジ分母: 1, 2, 4, 8, 16（r キーで切替）
static uint32_t sample_rate;
static unsigned off_l, off_r;
static bool have_bm, have_viz, help, text_ui;
static uint8_t *draw_bm; // 描く面（ページ切替の後ろの面）
static uint32_t fft_us_sum, fft_us_max, fft_count, viz_cols;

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
static void mmss(char *o, unsigned n, uint32_t ms) {
    snprintf(o, n, "%lu:%02lu", (unsigned long)(ms / 60000u),
             (unsigned long)((ms / 1000u) % 60u));
}

// dBFS x 10（-600 まで）。fcdviz.c と同じ近似（libm の log10f を SRAM に引かない）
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

// 表示する帯域を CD と同じくらい（約 22〜24kHz）にするため、標本の速さで FFT の点数を変える。
// 96kHz は 256 点（作業場 2.3KB。SRAM に収まる）にし、0〜24kHz の 64 bin を 128 行へ引き伸ばす。
// 512 点（4.6KB）はモード 7 のビットマップのあと SRAM に取れず、PSRAM で 1.5〜3.6ms かかった（2026-11-10）。
static unsigned fft_n_for(uint32_t rate) {
    if ((rate <= 24000u))
        return 128u;
    if ((rate <= 96000u))
        return 256u;
    if ((rate <= 192000u))
        return (((sgx->sram_largest() >= 6000u) ? 512u : 256u));
    return (((sgx->sram_largest() >= 12000u) ? 1024u : 512u));
}

static void win_make(unsigned n) {
    for (unsigned i = 0; (i < n); (i++))
        win[i] =
            ((0.5f -
              (0.5f * cosf(((6.28318530718f * (float)i) / (float)(n - 1u))))));
}

// 11 タップ Half-Band FIR による 1/2 デシメーション（DC ゲイン 1.0、ナイキスト 0.0、阻止帯域約 -45dB）
// h[0]=32/64, h[±1]=20/64, h[±3]=-5/64, h[±5]=1/64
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

// 1 チャンネルぶんの 128 列（上 = 高い周波数、下 = 低い周波数）。CD の spectrum() と同じ色の段。
// レンジ縮小時は dec_div 倍の長さの PCM を多段ハーフバンド FIR で間引いてから FFT し、実解像度を上げる
static void spectrum(const int16_t *p, unsigned frames, unsigned ch,
                     uint8_t *out) {
    unsigned dec_div = 1u;
    while ((((dec_div < freq_div) && ((fft_n * (dec_div << 1)) <= frames)) &&
            ((fft_n * (dec_div << 1)) <= TAP_MAX)))
        dec_div <<= 1;
    const unsigned need = ((fft_n * dec_div));
    const int16_t *src_p =
        ((p + ((frames - need) * 2u))); // 直近 need フレームを使う
    if ((dec_div == 1u)) {
        for (unsigned i = 0; (i < fft_n); (i++))
            fft_in[i] = ((((float)src_p[((i * 2u) + ch)] * (1.0f / 32768.0f)) *
                          win[i]));
    } else {
        unsigned cur_n = need;
        decimate2_i16(src_p, cur_n, ch, dec_a);
        cur_n >>= 1;
        const float *cur = dec_a;
        float *alt = dec_b;
        while ((cur_n > fft_n)) {
            decimate2_f32(cur, cur_n, alt);
            cur_n >>= 1;
            const float *tmp = cur;
            cur = alt;
            alt = (float *)tmp;
        }
        for (unsigned i = 0; (i < fft_n); (i++))
            fft_in[i] = ((cur[i] * win[i]));
    }
    const uint64_t t0 = sgx->us();
    const int rc = sgx->fft_real(fft_in, fft_mag, fft_n);
    const uint32_t dt = (uint32_t)(sgx->us() - t0);
    fft_us_sum += dt;
    if ((dt > fft_us_max))
        fft_us_max = dt;
    fft_count++;
    if ((rc != 0)) {
        memset(out, 0, SP_H);
        return;
    }
    // dec_div 倍にデシメーション済みなので、残りのズーム分だけスパンを調整
    const float span =
        ((((float)display_bins * (float)dec_div) / (float)freq_div));
    const unsigned max_bin = ((fft_n / 2u));
    for (unsigned y = 0; (y < SP_H); (y++)) {
        const float fbin = ((((float)y * span) / (float)SP_H));
        const unsigned b0 = (unsigned)fbin;
        const unsigned b1 = ((((b0 + 1u) <= max_bin) ? (b0 + 1u) : max_bin));
        const float frac = ((fbin - (float)b0));
        const float mval = ((
            (((b0 <= max_bin) ? fft_mag[b0] : 0.0f) * (1.0f - frac))
            // cppcheck-suppress knownConditionTrueFalse ; cppcheck の読み違い・表の大きさを変えたときの守り（2026-11-28）
            + (((b1 <= max_bin) ? fft_mag[b1] : 0.0f) * frac)));
        // Hann のコヒーレント利得 0.5 を戻す（全振幅の正弦で 1.0 になる）
        float mag = (((mval / (float)(fft_n / 2u)) * 2.0f));
        if ((mag > 1.0f))
            mag = 1.0f;
        const int d = db10((uint32_t)(mag * 32767.0f));
        out[((SP_H - 1u) - y)] = (uint8_t)sgx_spectrum_index(d); // 1 色 = 1 dB
    }
}

static void palette_init(void) {
    // 0 dBFS = 60、+3 dB = 63、-60 dB 以下 = 0。1 色 = 1 dB（sgx_spectrum.h）
    for (unsigned i = 0; (i < 64u); (i++)) {
        const uint8_t *c = sgx_spectrum_rgb[i];
        sgx->bm_palette((int)i, sgx->rgb(c[0], c[1], c[2]));
    }
    // 64〜67 はビットマップに描く UI の色（テキスト面を閉じるため）
    sgx->bm_palette(64, sgx->rgb(0, 0, 0));
    sgx->bm_palette(65, sgx->rgb(255, 255, 255));
    sgx->bm_palette(66, sgx->rgb(160, 160, 160));
    sgx->bm_palette(67, sgx->rgb(0, 255, 0));
}

// FFT の入出力・窓・タップを SRAM に取る（CD の fcdviz と同じ）。PSRAM に置くと、
// 60Hz の FFT がビデオの PSRAM 読みと帯域を奪い合って画面にラインノイズが出る（2026-11-10）。
static void viz_alloc(unsigned n) {
    const uint32_t need = (uint32_t)(((n * sizeof(float)) * 2u) +
                                     (((n / 2u) + 1u) * sizeof(float)));
    void *p =
        (((sgx->sram_largest() >= need) ? sgx->sram_alloc(need, 8) : NULL));
    pcm = pcm_bss; // 最大 4096 フレーム (16KB) の tap 受け場は PSRAM に置く
    if (p) {
        uintptr_t a = (uintptr_t)p;
        fft_in = (float *)a;
        a += ((n * sizeof(float)));
        fft_mag = (float *)a;
        a += ((((n / 2u) + 1u) * sizeof(float)));
        win = (float *)a;
        printf("[mplay] fft buffers: SRAM (%lu B)\n", (unsigned long)need);
    } else {
        fft_in = fft_in_bss;
        fft_mag = fft_mag_bss;
        win = win_bss;
        printf("[mplay] fft buffers: PSRAM (%lu B)\n", (unsigned long)need);
    }
}

static bool viz_begin(void) {
    uint8_t *bm = sgx->bm_vram();
    if (((!bm) || (!have_viz)))
        return false;
    draw_bm = bm; // NO_TEXT で SRAM に載った前面へ直に描く
    printf("[mplay] bitmap %p (%s), front draw\n", (void *)bm,
           ((((uintptr_t)bm >= 0x20000000u) && ((uintptr_t)bm < 0x20080000u))
                ? "SRAM"
                : "PSRAM"));
    memset(bm, 0, (SGX_BM_W * SGX_BM_H));
    palette_init();
    if ((sgx->size >= (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush))))
        sgx->bm_flush(0, 0, SGX_BM_W, SGX_BM_H);
    off_l = ((off_r = 0));
    sgx->bm_wrap_clear();
    sgx->bm_wrap_set(SP_LX, SP_W, 0);
    sgx->bm_wrap_set(SP_RX, SP_W, 0);
    return true;
}

static void viz_end(void) {
    if (have_bm)
        sgx->bm_wrap_clear();
}

static void viz_push(const int16_t *p, unsigned n) {
    if ((!draw_bm))
        return;
    spectrum(p, n, 0, col[0]);
    sgx->yield(); // 音楽タスク（優先度 9）に先に作らせる
    spectrum(p, n, 1, col[1]);
    sgx->yield();
    // 列は 128 本の循環バッファ。いちばん新しい列を、右端に出る所へ書く。
    // 全体をずらすのは表示の読み出し位置（off_l/off_r）だけで済ませる（CD の fcdviz と同じ）。
    // SRAM の前面に書くので、PSRAM のバイト書き込みのような待ちは無い。
    const unsigned wl = off_l, wr = off_r;
    for (unsigned y = 0; (y < SP_H); (y++)) {
        uint8_t *row = ((draw_bm + ((SP_Y + y) * SGX_BM_W)));
        row[(SP_LX + wl)] = col[0][y];
        row[(SP_RX + wr)] = col[1][y];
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
    viz_cols++;
}

// ---- ビットマップ UI（NO_TEXT でテキスト面を閉じているため）----
#define UI_BG 64u
#define UI_FG 65u
#define UI_DIM 66u
#define UI_ACC 67u

static void bm_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint8_t c) {
    if ((!draw_bm))
        return;
    if (((x >= SGX_BM_W) || (y >= SGX_BM_H)))
        return;
    if (((x + w) > SGX_BM_W))
        w = ((SGX_BM_W - x));
    if (((y + h) > SGX_BM_H))
        h = ((SGX_BM_H - y));
    for (unsigned r = 0; (r < h); (r++))
        memset(((draw_bm + ((y + r) * SGX_BM_W)) + x), c, w);
}

static void bm_put(unsigned x, unsigned y, uint8_t c) {
    if (((x < SGX_BM_W) && (y < SGX_BM_H)))
        draw_bm[((y * SGX_BM_W) + x)] = c;
}

// 1 文字。戻り値は進める幅（半角 8、全角 16）。フォント ROM はファームの font_glyph
static unsigned bm_char(uint32_t cp, unsigned x, unsigned y, uint8_t c) {
    uint16_t rows[16];
    bool half = true;
    if ((!sgx->font_glyph(cp, rows, (&half))))
        return 4;
    // 8x16 の字形を 4x8 に縮める（ビットマップは表示で縦横 2 倍。テキスト面の 8x16 と同じ大きさ）
    if (half) {
        for (unsigned r = 0; (r < 8); (r++)) {
            const uint16_t a = (uint16_t)(rows[(2u * r)] >> 8),
                           b = (uint16_t)(rows[((2u * r) + 1u)] >> 8);
            for (unsigned j = 0; (j < 4); (j++)) {
                const unsigned sh = ((6u - (2u * j)));
                if (((a | b) & (0x80u >> (2u * j))))
                    bm_put((x + j), (y + r), c);
                (void)sh;
            }
        }
        return 4;
    }
    for (unsigned r = 0; (r < 8); (r++)) {
        const uint16_t a = rows[(2u * r)], b = rows[((2u * r) + 1u)];
        for (unsigned j = 0; (j < 8); (j++))
            if (((a | b) & (0x8000u >> (2u * j))))
                bm_put((x + j), (y + r), c);
    }
    return 8;
}

static void bm_text(unsigned x, unsigned y, const char *s, uint8_t c) {
    while (((*s) && (x < SGX_BM_W))) {
        const uint8_t *p = (const uint8_t *)s;
        uint32_t cp = (*(p++));
        if ((cp >= 0xF0u)) {
            cp &= 0x07u;
            for (unsigned k = 0; ((k < 3) && (*p)); (k++))
                cp = (((cp << 6) | ((*(p++)) & 0x3Fu)));
        } else if ((cp >= 0xE0u)) {
            cp &= 0x0Fu;
            for (unsigned k = 0; ((k < 2) && (*p)); (k++))
                cp = (((cp << 6) | ((*(p++)) & 0x3Fu)));
        } else if ((cp >= 0xC0u)) {
            cp &= 0x1Fu;
            if ((*p))
                cp = (((cp << 6) | ((*(p++)) & 0x3Fu)));
        }
        x += bm_char(cp, x, y, c);
        s = (const char *)p;
    }
}

static void bm_row(unsigned y, const char *s, uint8_t c) {
    bm_fill(0, y, SGX_BM_W, 8, UI_BG);
    bm_text(0, y, s, c);
    if ((sgx->size >= (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush))))
        sgx->bm_flush(0, y, SGX_BM_W, 8);
}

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
            if (((*s) == '.')) {
                bm_put(x, (y + 6u), c);
            } else {
                for (unsigned r = 0; (r < 7u); (r++)) {
                    for (unsigned b = 0; (b < 3u); (b++)) {
                        if ((g[r] & (4u >> b)))
                            bm_put((x + b), (y + r), c);
                    }
                }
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
        (((fft_n && freq_div)
              ? (unsigned)((((uint64_t)sample_rate * display_bins) /
                            ((uint64_t)fft_n * freq_div)) /
                           100u)
              : 0u));
    char top_s[12];
    if ((top10 >= 100u))
        snprintf(top_s, sizeof top_s, "%u", (top10 / 10u));
    else
        snprintf(top_s, sizeof top_s, "%u.%u", (top10 / 10u), (top10 % 10u));

    // 左右余白 (0..15, 304..319) をクリアして上端・下端に 2 段 (数値 + KHz) で描画
    bm_fill(0, SP_Y, SP_LX, SP_H, UI_BG);
    bm_fill((SP_RX + SP_W), SP_Y, (SGX_BM_W - (SP_RX + SP_W)), SP_H, UI_BG);

    const unsigned y_top = SP_Y;
    const unsigned y_bot = (((SP_Y + SP_H) - 16u));
    const unsigned w_top = bm_mini_width(top_s);
    const unsigned w_khz = bm_mini_width("KHz");
    const unsigned w_zero = bm_mini_width("0");

    // 左端 (x=0..15 右寄せ気味)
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

    // 右端 (x=304..319 左寄せ)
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

// テキスト面の UI（-text の切り分けと、モード 7 が取れなかったとき）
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

static void draw_static(const sgx_music_info_t *mi) {
    if ((have_bm && (!text_ui))) {
        char b[160];
        snprintf(b, sizeof b, " MPLAY SPECTRUM  %.30s", mi->title);
        bm_row(0, b, UI_FG);
        bm_row(16, " Space pause <- -> 10s +/- vol r range ESC quit", UI_DIM);
        bm_text(8, 8, "L", UI_ACC);
        bm_text(88, 8, "R", UI_ACC);
        return;
    }
    sgx->text_clear(SGX_T_BG_TRANS);
    char b[160];
    snprintf(b, sizeof b, " MPLAY SPECTRUM   %.60s", mi->title);
    row_text(0, b, C_TITLE, false);
    sgx->text_puts(2, 1, "L", C_ACC);
    sgx->text_puts(22, 1, "R", C_ACC);
    row_text(
        2,
        " Space: pause  Left/Right: +-10s  +/-: vol(200%)  r: range  ESC: quit",
        C_DIM, false);
}

static void draw_status(const sgx_music_info_t *mi, unsigned vol_pct,
                        bool paused) {
    char a[16], b[16];
    mmss(a, sizeof a, mi->pos_ms);
    mmss(b, sizeof b, mi->len_ms);
    if ((have_bm && (!text_ui))) {
        char bar[13];
        const unsigned fill =
            ((mi->len_ms ? (unsigned)(((uint64_t)mi->pos_ms * 12u) / mi->len_ms)
                         : 0u));
        for (unsigned i = 0; (i < 12u); (i++))
            bar[i] = (((i < fill) ? '#' : '-'));
        bar[12] = 0;
        char s[100];
        snprintf(s, sizeof s, "%s/%s [%s] v%u%% l%u%% u%u %s", a,
                 (mi->len_ms ? b : "?"), bar, vol_pct, mi->load_pct,
                 mi->underruns, (paused ? "PAUSE" : ""));
        bm_row(192, s, UI_DIM);
        return;
    }
    char bar[33];
    const unsigned fill =
        ((mi->len_ms ? (unsigned)(((uint64_t)mi->pos_ms * 32u) / mi->len_ms)
                     : 0u));
    for (unsigned i = 0; (i < 32u); (i++))
        bar[i] = (((i < fill) ? '#' : '-'));
    bar[32] = 0;
    char b2[200];
    snprintf(b2, sizeof b2,
             "  %s / %s  [%s]  vol %u%%  load %u%%  underruns %u  %s", a,
             (mi->len_ms ? b : "?"), bar, vol_pct, mi->load_pct, mi->underruns,
             (paused ? "PAUSED" : ""));
    row_text((text_ui ? 24u : 8u), b2, C_DIM, true);
}

// F1 の凡例（2026-11-10）。ビットマップ UI では上下の帯に出す（スペクトログラムは残す）
static void draw_help(void) {
    if ((have_bm && (!text_ui))) {
        bm_row(0, "MPLAY SPECTRUM   COLOUR LEGEND", UI_FG);
        bm_row(8, "1 colour step = 1 dB   0 dBFS = colour 60", UI_DIM);
        bm_row(16, "+3 red (63)   0 red-orange (60)   -3 orange (57)", UI_DIM);
        bm_row(24, "-6 amber (54)  -10 yellow (50)  -15 yellow-green (45)",
               UI_DIM);
        bm_row(32, "-20 green (40)  -30 cyan-green (30)", UI_DIM);
        bm_row(40,
               "-40 cyan (20)  -50 blue (10)  -59 purple (1)  -60 black (0)",
               UI_DIM);
        bm_row(176, "-60 dB and below = black (silence)", UI_DIM);
        bm_row(184, "F1 / ESC: close", UI_DIM);
        return;
    }
    sgx->text_clear((SGX_T_FG(15) | SGX_T_BG(0)));
    row_text(0, " MPLAY SPECTRUM   COLOUR LEGEND", C_TITLE, true);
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

static void draw_info(const sgx_music_info_t *mi, unsigned flags) {
    static const char *const kind[] = {"?", "MP3", "Ogg", "WAV", "VGM"};
    const unsigned top10 =
        (((fft_n && freq_div)
              ? (unsigned)((((uint64_t)sample_rate * display_bins) /
                            ((uint64_t)fft_n * freq_div)) /
                           100u)
              : 0u));
    char b[200];
    if ((have_bm && (!text_ui))) {
        bm_fill(0, 184, SGX_BM_W, 8, UI_BG);
        snprintf(b, sizeof b, "  %s %luHz %upt 0-%u.%ukHz (1/%u)%s",
                 kind[((mi->format < 5u) ? mi->format : 0u)],
                 (unsigned long)sample_rate, fft_n, (top10 / 10u),
                 (top10 % 10u), freq_div,
                 ((flags & SGX_MUSIC_LOOP) ? " loop" : ""));
        bm_text(0, 184, b, UI_DIM);
        if ((sgx->size >=
             (offsetof(sgx_api_t, bm_flush) + sizeof(sgx->bm_flush))))
            sgx->bm_flush(0, 184, SGX_BM_W, 8);
        return;
    }
    snprintf(b, sizeof b, "  %s, %lu Hz, 0-%u.%u kHz (1/%u)%s",
             kind[((mi->format < 5u) ? mi->format : 0u)],
             (unsigned long)sample_rate, (top10 / 10u), (top10 % 10u), freq_div,
             ((flags & SGX_MUSIC_LOOP) ? ", loop" : ""));
    row_text((text_ui ? 23u : 5u), b, C_DIM, true);
}

// 画面と再生の本体。SGX のメイン（優先度 9）ではなく、音楽（優先度 9）より下の
// タスク（優先度 10）で動かす。MP3 / OGG のデコード中に FFT やページ切替が
// 時間を奪わないようにするため（2026-11-10）。
static int run_player(const char *path, unsigned flags, bool text_only,
                      bool bm_only, bool tap_only, bool fft_only) {
    // ABI 4.9 の口があるか（size で確かめる）。無ければテキストのプレイヤーとして動く
    have_viz =
        ((((((((((!text_only) && (!bm_only)) && (!tap_only)) && (!fft_only)) &&
              (sgx->size >=
               (offsetof(sgx_api_t, music_tap) + sizeof(sgx->music_tap)))) &&
             (sgx->size >=
              (offsetof(sgx_api_t, bm_wrap_set) + sizeof(sgx->bm_wrap_set)))) &&
            sgx->music_tap) &&
           sgx->bm_wrap_set) &&
          sgx->bm_wrap_clear));

    have_bm = false;
    text_ui = false;
    const bool has_cached = (((sgx->size >= (offsetof(sgx_api_t, bm_flush) +
                                             sizeof(sgx->bm_flush))) &&
                              sgx->bm_flush));
    if ((((have_viz || bm_only) || fft_only) && (!tap_only))) {
        int mode = SGX_MODE_TEXT_BM8;
        if ((have_viz && has_cached))
            text_ui =
                true; // テキスト面を残し、ビットマップは SRAM（駄目ならキャッシュ付き PSRAM）
        else
            mode |=
                SGX_MODE_NO_TEXT; // テキスト面を閉じてビットマップを SRAM に
        // 4.12 の小さいテキスト面（25 行・グリフ 19 行。mplay が使うのは最大 18 行）。4.11 以前はこのビットを無視する。
        // ビットマップは bm8_open がまず SRAM を試し、入らなければ BM_CACHED の PSRAM へ落ちる。
        if (text_ui)
            mode |= ((SGX_MODE_BM_CACHED | SGX_MODE_TEXT_SMALL));
        const char *why = sgx->set_mode(mode);
        if (why)
            printf("[mplay] mode 7: %s\n", why);
        else {
            have_bm = true;
            draw_bm = sgx->bm_vram();
            if (text_ui)
                say("\x1b[2J\x1b[1;1H  MPLAY  loading...\n");
            else {
                palette_init();
                memset(draw_bm, 0, (SGX_BM_W * SGX_BM_H));
                bm_row(0, " MPLAY  loading...", UI_FG);
            }
        }
    }
    if ((!have_bm)) {
        have_viz = false;
        sgx->set_mode(1);
        say("\x1b[2J\x1b[1;1H  MPLAY  loading...\n");
    }

    if (sgx->music_play(path, flags)) {
        sgx_music_info_t mi;
        sgx->music_info((&mi));
        if (have_bm)
            sgx->set_mode(SGX_MODE_TEXT);
        sayf("\x1b[2J\x1b[1;1Hmplay: %s: %s\n", path, mi.error);
        return 1;
    }
    sgx_music_info_t mi;
    sgx->music_info((&mi));
    sample_rate = ((mi.rate ? mi.rate : 44100u));
    fft_n = fft_n_for(sample_rate);
    const uint64_t want_bins =
        ((((uint64_t)24000u * fft_n) / sample_rate)); // 0〜24kHz を表す bin
    display_bins = (unsigned)((want_bins > SP_H) ? SP_H : want_bins);
    if ((display_bins > (fft_n / 2u)))
        display_bins = ((fft_n / 2u));
    if ((!display_bins))
        display_bins = 1u;
    if (have_bm) {
        viz_alloc(fft_n);
        win_make(fft_n);
        if ((!viz_begin())) {
            have_viz = ((have_bm = false));
            sgx->set_mode(SGX_MODE_TEXT);
        }
    }
    draw_static((&mi));
    draw_info((&mi), flags);
    draw_freq_labels();
    bool paused = false;
    unsigned vol_pct = 100u;               // 0..200% (100% = 127, 200% = 254)
    unsigned viz_period = 1, viz_tick = 0; // 重いデコーダでは列を間引く
    // SRAM のビットマップに直接書くので、圧縮形式でも 60 列/秒のまま
    uint32_t next_status = sgx->ms();
    uint32_t next_log = ((next_status + 1000u));
    draw_status((&mi), vol_pct, paused);
    for (;;) {
        sgx->music_info((&mi));
        if (((mi.state == SGX_MUSIC_ENDED) || (mi.state == SGX_MUSIC_IDLE)))
            break;
        if ((mi.state == SGX_MUSIC_ERROR)) {
            char eb[200];
            snprintf(eb, sizeof eb, "mplay: %s", mi.error);
            if ((text_ui || (!have_bm)))
                row_text((text_ui ? 24u : 9u), eb, C_DIM, true);
            else
                bm_row(0, eb, UI_FG);
            break;
        }
        const uint32_t now = sgx->ms();
        if (((tap_only && (!paused)) && (mi.state == SGX_MUSIC_PLAYING))) {
            (void)sgx->music_tap(pcm_bss, fft_n);
            sgx->wait_frames(1);
        } else if (((fft_only && (!paused)) &&
                    (mi.state == SGX_MUSIC_PLAYING))) {
            unsigned want = ((fft_n * freq_div));
            if ((want > TAP_MAX))
                want = TAP_MAX;
            const unsigned n = sgx->music_tap(pcm, want);
            if ((n >= fft_n)) {
                spectrum(pcm, n, 0, col[0]);
                sgx->yield();
                spectrum(pcm, n, 1, col[1]);
                sgx->yield();
            }
            sgx->wait_frames(1);
        } else if (((have_viz && (!paused)) &&
                    (mi.state == SGX_MUSIC_PLAYING))) {
            if (((++viz_tick) >= viz_period)) {
                viz_tick = 0;
                unsigned want = ((fft_n * freq_div));
                if ((want > TAP_MAX))
                    want = TAP_MAX;
                const unsigned n = sgx->music_tap(pcm, want);
                if ((n >= fft_n))
                    viz_push(pcm, n);
                else
                    sgx->wait_frames(1); // まだ窓が埋まっていない
            } else
                sgx->wait_frames(1);
        }
        if (((int32_t)(now - next_status) >= 0)) {
            next_status = ((now + 250u));
            if ((!help))
                draw_status((&mi), vol_pct, paused);
        }
        if (((int32_t)(now - next_log) >= 0)) { // 切り分け用（UART のログだけ）
            next_log = ((now + 1000u));
            printf(
                "[mplay] fft avg %lu us max %lu us, cols %lu, load %u%%, underruns %u, sram largest %lu\n",
                (unsigned long)(fft_count ? (fft_us_sum / fft_count) : 0u),
                (unsigned long)fft_us_max, (unsigned long)viz_cols, mi.load_pct,
                mi.underruns, (unsigned long)sgx->sram_largest());
            fft_us_sum = ((fft_us_max = ((fft_count = ((viz_cols = 0))))));
        }
        for (int k; ((k = sgx->key(false)) >= 0);) {
            k &= 0xFF;
            if ((k == SGX_KEY_F(1))) { // 凡例（F1）
                help = (!help);
                if (help)
                    draw_help();
                else {
                    if (text_ui)
                        sgx->text_clear(SGX_T_BG_TRANS);
                    draw_static((&mi));
                    draw_info((&mi), flags);
                    draw_freq_labels();
                    draw_status((&mi), vol_pct, paused);
                }
                continue;
            }
            if ((help && (k == 0x1B))) { // ヘルプを閉じる
                help = false;
                if (text_ui)
                    sgx->text_clear(SGX_T_BG_TRANS);
                draw_static((&mi));
                draw_info((&mi), flags);
                draw_freq_labels();
                draw_status((&mi), vol_pct, paused);
                continue;
            }
            if ((k == 0x1B))
                goto done;
            if ((k == ' ')) {
                paused = (!paused);
                sgx->music_pause(paused);
            }
            if ((k == SGX_KEY_LEFT))
                (void)sgx->music_seek(
                    ((mi.pos_ms > SEEK_MS) ? (mi.pos_ms - SEEK_MS) : 0u));
            if ((k == SGX_KEY_RIGHT))
                (void)sgx->music_seek((mi.pos_ms + SEEK_MS));
            if ((((k == '+') || (k == ';')) || (k == '='))) {
                vol_pct = ((((vol_pct + 10u) > 200u) ? 200u : (vol_pct + 10u)));
                sgx->music_volume(((vol_pct * 127u) / 100u));
                if ((!help))
                    draw_status((&mi), vol_pct, paused);
            }
            if (((k == '-') || (k == '_'))) {
                vol_pct = (((vol_pct > 10u) ? (vol_pct - 10u) : 0u));
                sgx->music_volume(((vol_pct * 127u) / 100u));
                if ((!help))
                    draw_status((&mi), vol_pct, paused);
            }
            if (((k == 'r') || (k == 'R'))) {
                freq_div = (((freq_div >= 8u) ? 1u : (freq_div << 1)));
                if ((!help)) {
                    draw_info((&mi), flags);
                    draw_freq_labels();
                }
            }
        }
        if (sgx->stop_requested())
            break;
        sgx->sleep_us(1000u);
    }
done:
    sgx->music_stop();
    viz_end();
    // モード 7 のまま終わる（2026-11-11）。ここでモード 1 にすると、ビットマップを
    // 開いたまま 30 行のテキスト面を開こうとして失敗し、小さい面へ落ちる。
    // 終わったあとはランタイムが元の画面モードへ戻す。
    say("\x1b[10;1H");
    return 0;
}

typedef struct {
    const char *path;
    unsigned flags;
    bool text_only;
    bool bm_only;
    bool tap_only;
    bool fft_only;
    int rc;
} player_arg_t;

static void player_task(void *arg) {
    player_arg_t *a = arg;
    a->rc = run_player(a->path, a->flags, a->text_only, a->bm_only, a->tap_only,
                       a->fft_only);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    unsigned flags = 0;
    bool text_only = false, bm_only = false, tap_only = false, fft_only = false;
    int ai = 1;
    if (((ai < argc) && (!strcmp(argv[ai], "-loop")))) {
        flags |= SGX_MUSIC_LOOP;
        ai++;
    }
    if (((ai < argc) && (!strcmp(argv[ai], "-text")))) {
        text_only = true;
        ai++;
    } // 切り分け用（スペクトログラムなし）
    if (((ai < argc) && (!strcmp(argv[ai], "-bm")))) {
        bm_only = true;
        ai++;
    } // 切り分け用（モード7だけ）
    if (((ai < argc) && (!strcmp(argv[ai], "-tap")))) {
        tap_only = true;
        ai++;
    } // 切り分け用（タップだけ）
    if (((ai < argc) && (!strcmp(argv[ai], "-fft")))) {
        fft_only = true;
        ai++;
    } // 切り分け用（FFTだけ）
    if ((ai >= argc)) {
        say("usage: mplay [-loop] <file.mp3|.ogg|.wav>\n");
        return 2;
    }
    player_arg_t a = {argv[ai], flags,    text_only, bm_only,
                      tap_only, fft_only, 0};
    sgx_task_t *t =
        sgx->task_create(player_task, (&a), 8192u, 1u, false, "mplay player");
    if ((!t))
        return run_player(a.path, a.flags, a.text_only, a.bm_only, a.tap_only,
                          a.fft_only); // タスクを作れないときは従来どおり
    (void)sgx->task_join(t, SGX_WAIT_FOREVER);
    return a.rc;
}
