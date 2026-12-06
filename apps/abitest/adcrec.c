// ADC 入力を CD 品質（44.1kHz / 16bit / ステレオ）の WAV に録る（2026-11-11）。
// C ボードの AUDIO IN（GP46/47）を 96kHz で 1 回の DMA で取り、64 相の FIR で
// 44.1kHz に変換して HDD へ書く。使い方: adcrec.sgx [出力パス] [秒]。
// 既定は A:/ADC_REC.WAV に 8 秒。PSRAM の空きに合わせて秒数を落とす。
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define SRC_RATE 96000u
#define DST_RATE 44100u
#define RATIO_NUM 147u // 44100 / 96000 = 147 / 320（出力の数）
#define RATIO_DEN 320u // 1 出力あたりの入力の進み = 320 / 147
#define TAPS 128u
#define PHASES 64u
#define MARGIN (TAPS / 2u)
#define PI 3.14159265358979323846f
#define FC_HZ 20000.0f // 44.1kHz のナイキスト（22.05kHz）より下

static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        sgx->term_write(b, (unsigned)n);
}

static void put16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// 96kHz -> 44.1kHz の 64 相 FIR。1 相あたり TAPS 個。DC 利得を 1 にそろえる。
static void make_coeff(float *c) {
    const float a = (((2.0f * FC_HZ) / (float)SRC_RATE));
    for (unsigned p = 0; (p < PHASES); (p++)) {
        const float frac = (((float)p / (float)PHASES));
        float sum = 0;
        for (unsigned k = 0; (k < TAPS); (k++)) {
            const float m = ((((float)k - (float)MARGIN) - frac));
            const float x = ((a * m));
            const float s =
                (((fabsf(x) < 1e-6f) ? 1.0f : (sinf((PI * x)) / (PI * x))));
            const float w =
                (((0.42f - (0.5f * cosf((((2.0f * PI) * (float)k) /
                                         (float)(TAPS - 1u))))) +
                  (0.08f *
                   cosf((((4.0f * PI) * (float)k) / (float)(TAPS - 1u))))));
            const float h = (((a * s) * w));
            c[((p * TAPS) + k)] = h;
            sum += h;
        }
        if ((sum != 0))
            for (unsigned k = 0; (k < TAPS); (k++))
                c[((p * TAPS) + k)] /= sum;
    }
}

static void wav_header(uint8_t *h, uint32_t data_bytes) {
    memcpy(h, "RIFF", 4);
    put32((h + 4), (36u + data_bytes));
    memcpy((h + 8), "WAVEfmt ", 8);
    put32((h + 16), 16);
    put16((h + 20), 1);
    put16((h + 22), 2); // PCM、ステレオ
    put32((h + 24), DST_RATE);
    put32((h + 28), (DST_RATE * 4u));
    put16((h + 32), 4);
    put16((h + 34), 16);
    memcpy((h + 36), "data", 4);
    put32((h + 40), data_bytes);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if ((!(sgx->size >=
           (offsetof(sgx_api_t, adc_capture) + sizeof(sgx->adc_capture))))) {
        sayf("this firmware has no adc_capture (needs ABI 5.1)\n");
        return 1;
    }
    const char *path = (((argc > 1) ? argv[1] : "A:/ADC_REC.WAV"));
    unsigned seconds = 8;
    if ((argc > 2)) {
        const int v = atoi(argv[2]);
        if (((v > 0) && (v <= 10)))
            seconds = (unsigned)v;
    }

    uint8_t pins[SGX_ADC_MAX_PINS];
    const unsigned npins = sgx->adc_pins(pins, SGX_ADC_MAX_PINS);
    unsigned l = 40, r = 41;
    for (unsigned i = 0; (i < npins); (i++))
        if ((pins[i] == 46)) {
            l = 46;
            r = 47;
        }
    if (((!sgx->adc_can_read(l)) || (!sgx->adc_can_read(r)))) {
        sayf("ADC pins %u/%u are not usable\n", l, r);
        return 1;
    }

    float *coef = sgx->psram_alloc(((PHASES * TAPS) * sizeof(float)), 4);
    if ((!coef)) {
        sayf("no PSRAM for the filter\n");
        return 1;
    }
    make_coeff(coef);

    // PSRAM の空きに合わせて秒数を決める（raw 96kHz + wav 44.1kHz + フィルタ）。
    const uint32_t per_sec = (((SRC_RATE * 4u) + (DST_RATE * 4u)));
    const uint32_t largest = sgx->psram_largest();
    unsigned max_sec =
        (((largest > 131072u) ? ((largest - 131072u) / per_sec) : 0));
    if ((max_sec < 1)) {
        sayf("not enough PSRAM (largest %lu B)\n", (unsigned long)largest);
        sgx->psram_free(coef);
        return 1;
    }
    if ((seconds > max_sec)) {
        sayf("PSRAM: %u s is too long; using %u s\n", seconds, max_sec);
        seconds = max_sec;
    }

    uint16_t *raw = NULL;
    uint8_t *wav = NULL;
    uint32_t src_frames = 0, out_frames = 0;
    for (unsigned s = seconds; (s >= 1); (s--)) {
        src_frames = ((s * SRC_RATE));
        out_frames = ((((src_frames - (2u * MARGIN)) * RATIO_NUM) / RATIO_DEN));
        raw = sgx->psram_alloc(((src_frames * 2u) * sizeof(uint16_t)), 4);
        wav = ((raw ? sgx->psram_alloc((44u + (out_frames * 4u)), 4) : NULL));
        if ((raw && wav)) {
            seconds = s;
            break;
        }
        if (raw)
            sgx->psram_free(raw);
        if (wav)
            sgx->psram_free(wav);
        raw = NULL;
        wav = NULL;
    }
    if (((!raw) || (!wav))) {
        sayf("no PSRAM for a %u s recording\n", seconds);
        sgx->psram_free(coef);
        return 1;
    }

    sayf("ADC record: %u/%u -> %s, %u s (44.1kHz/16bit stereo)\n", l, r, path,
         seconds);
    sayf("recording... (play the source now)\n");
    const int rc = sgx->adc_capture(l, r, raw, src_frames);
    if (((rc != 0) ||
         sgx->stop_requested())) { // -SGX_ECANCELED = 止めの頼みでやめた（ファーム 2026-11-27 から）
        sayf("adc_capture failed: %d\n", rc);
        sgx->psram_free(raw);
        sgx->psram_free(wav);
        sgx->psram_free(coef);
        return 1;
    }

    // 直流分（AUDIO IN のセンター 1.25V 相当）を引いてから 44.1kHz に変換する。
    uint64_t sum_l = 0, sum_r = 0;
    for (uint32_t i = 0; (i < src_frames); (i++)) {
        sum_l += ((raw[(i * 2u)] & 0x0FFFu));
        sum_r += ((raw[((i * 2u) + 1u)] & 0x0FFFu));
    }
    const int32_t dc_l = (int32_t)(((double)sum_l / (double)src_frames) + 0.5);
    const int32_t dc_r = (int32_t)(((double)sum_r / (double)src_frames) + 0.5);
    sayf("captured %lu frames; dc %ld/%ld; resampling to 44.1kHz...\n",
         (unsigned long)src_frames, (long)dc_l, (long)dc_r);

    int16_t *dst = (int16_t *)(void *)(wav + 44);
    const uint64_t first = (((uint64_t)MARGIN * RATIO_NUM));
    for (uint32_t n = 0; (n < out_frames); (n++)) {
        // 【2026-11-27】変換は 1 秒ぶんで数秒かかる。止めの頼みを 4096 フレームごとに見る（見ていなかったので RSTOP / ESC で止まらなかった）
        if ((((n & 4095u) == 0u) && sgx->stop_requested())) {
            sayf("stopped\n");
            sgx->psram_free(raw);
            sgx->psram_free(wav);
            sgx->psram_free(coef);
            return 1;
        }
        const uint64_t t = ((first + ((uint64_t)n * RATIO_DEN)));
        const uint32_t src = (uint32_t)(t / RATIO_NUM);
        const uint32_t ph = (uint32_t)(((t % RATIO_NUM) * PHASES) / RATIO_NUM);
        const float *c = ((coef + (ph * TAPS)));
        const uint16_t *x = ((raw + ((size_t)(src - MARGIN) * 2u)));
        float al = 0, ar = 0;
        for (unsigned k = 0; (k < TAPS); (k++)) {
            const float cl = c[k];
            al += ((cl * (float)((int)x[(k * 2u)] - dc_l)));
            ar += ((cl * (float)((int)x[((k * 2u) + 1u)] - dc_r)));
        }
        int32_t sl = (int32_t)(al * 16.0f);
        int32_t sr = (int32_t)(ar * 16.0f);
        if ((sl > 32767))
            sl = 32767;
        else if ((sl < -32768))
            sl = -32768;
        if ((sr > 32767))
            sr = 32767;
        else if ((sr < -32768))
            sr = -32768;
        dst[(n * 2u)] = (int16_t)sl;
        dst[((n * 2u) + 1u)] = (int16_t)sr;
    }
    const uint32_t data_bytes = ((out_frames * 4u));
    wav_header(wav, data_bytes);

    if (sgx->stop_requested()) {
        sayf("stopped\n");
        sgx->psram_free(raw);
        sgx->psram_free(wav);
        sgx->psram_free(coef);
        return 1;
    }
    sayf("writing %lu bytes to %s...\n", (unsigned long)(44u + data_bytes),
         path);
    const int wr = sgx->write_file(path, wav, (44u + data_bytes));
    if ((wr != 0)) {
        sayf("write_file failed: %d (%s)\n", wr, sgx->strerror(wr));
    } else {
        sgx_stat_t st;
        if ((sgx->stat(path, (&st)) == 0))
            sayf("done: %s, %lu bytes, %.2f s\n", path, (unsigned long)st.size,
                 ((double)st.size / (double)(DST_RATE * 4u)));
        else
            sayf("done: %s (%lu bytes)\n", path,
                 (unsigned long)(44u + data_bytes));
    }
    sgx->psram_free(raw);
    sgx->psram_free(wav);
    sgx->psram_free(coef);
    return (((wr == 0) ? 0 : 1));
}
