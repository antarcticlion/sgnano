// ADC の入力をそのまま見るモニタ（2026-11-11）。音は鳴らさない。
// AUDIO IN（C ボードは GP46/47、P ボードは GP40/41）に繋いだ機器のレベルを、
// 96kHz の生のブロックから RMS・ピーク・直流分・いちばん強い周波数として出す。
// 使い方: adcmon.sgx [秒] [左のピン]。既定は 2 秒、基板の既定 L/R。
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define N 4096u
#define PI 3.14159265358979323846f

static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        sgx->term_write(b, (unsigned)n);
}

// 1 ブロックの統計。out[0] = L、out[1] = R。
typedef struct {
    double sum, ss;
    unsigned lo, hi;
} acc_t;

static void add_block(const uint16_t *raw, unsigned frames, acc_t *l,
                      acc_t *r) {
    for (unsigned i = 0; (i < frames); (i++)) {
        const unsigned vl = ((raw[(i * 2u)] & 0x0FFFu));
        const unsigned vr = ((raw[((i * 2u) + 1u)] & 0x0FFFu));
        l->sum += vl;
        l->ss += (((double)vl * vl));
        r->sum += vr;
        r->ss += (((double)vr * vr));
        if ((vl < l->lo))
            l->lo = vl;
        if ((vl > l->hi))
            l->hi = vl;
        if ((vr < r->lo))
            r->lo = vr;
        if ((vr > r->hi))
            r->hi = vr;
    }
}

static void finish(const acc_t *a, unsigned frames, float *rms, float *peak,
                   float *dc) {
    const double mean = ((a->sum / (double)frames));
    double var = (((a->ss / (double)frames) - (mean * mean)));
    if ((var < 0))
        var = 0;
    *rms = (float)sqrt(var);
    *peak = (((float)(a->hi - a->lo) * 0.5f));
    *dc = (float)mean;
}

// 左チャンネルの 1 ブロックを Hann 窓で FFT し、いちばん強い bin を返す。
static double top_frequency(const uint16_t *raw, unsigned frames, float dc,
                            float *in, float *spec) {
    for (unsigned i = 0; (i < frames); (i++)) {
        const float w = ((0.5f - (0.5f * cosf((((2.0f * PI) * (float)i) /
                                               (float)(frames - 1u))))));
        in[i] = ((((float)(raw[(i * 2u)] & 0x0FFFu) - dc) * w));
    }
    if ((sgx->fft_real(in, spec, frames) != 0))
        return -1;
    double maxp = 0;
    unsigned maxk = 0;
    for (unsigned k = 4; (k <= (frames / 2u)); (k++)) { // 直流と窓の裾を避ける
        const double p = (((double)spec[k] * spec[k]));
        if ((p > maxp)) {
            maxp = p;
            maxk = k;
        }
    }
    return ((maxk ? (((double)maxk * 96000.0) / (double)frames) : -1));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if ((!(sgx->size >=
           (offsetof(sgx_api_t, adc_capture) + sizeof(sgx->adc_capture))))) {
        sayf("this firmware has no adc_capture (needs ABI 5.1)\n");
        return 1;
    }
    unsigned seconds = 2;
    if ((argc > 1)) {
        const int v = atoi(argv[1]);
        if (((v > 0) && (v <= 30)))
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
    if ((argc > 2)) {
        const unsigned want = (unsigned)atoi(argv[2]);
        if ((sgx->adc_can_read(want) && ((want % 2u) == 0))) {
            l = want;
            r = ((want + 1u));
        } else
            sayf("pin %u is not usable; using %u/%u\n", want, l, r);
    }
    if (((!sgx->adc_can_read(l)) || (!sgx->adc_can_read(r)))) {
        sayf("ADC pins %u/%u are not usable\n", l, r);
        return 1;
    }

    uint16_t *raw = sgx->psram_alloc(((N * 2u) * sizeof(uint16_t)), 4);
    float *in = sgx->psram_alloc((N * sizeof(float)), 4);
    float *spec = sgx->psram_alloc((((N / 2u) + 1u) * sizeof(float)), 4);
    if ((((!raw) || (!in)) || (!spec))) {
        sayf("no PSRAM\n");
        if (raw)
            sgx->psram_free(raw);
        if (in)
            sgx->psram_free(in);
        if (spec)
            sgx->psram_free(spec);
        return 1;
    }

    sayf("ADC monitor (ABI %u.%u): pins %u/%u, %u s, 96kHz, no sound output\n",
         sgx->abi_major, sgx->abi_minor, l, r, seconds);
    acc_t la = {0}, ra = {0};
    la.lo = ((ra.lo = 4095u));
    unsigned frames = 0, blocks = 0;
    const unsigned want_blocks = (((seconds * 96000u) / N));
    for (unsigned b = 0; (b < want_blocks); (b++)) {
        memset(raw, 0, ((N * 2u) * sizeof(uint16_t)));
        if ((sgx->adc_capture(l, r, raw, N) != 0)) {
            sayf("adc_capture failed at block %u\n", b);
            break;
        }
        add_block(raw, N, (&la), (&ra));
        frames += N;
        blocks++;
        float rms_l, peak_l, dc_l, rms_r, peak_r, dc_r;
        finish((&la), frames, (&rms_l), (&peak_l), (&dc_l));
        finish((&ra), frames, (&rms_r), (&peak_r), (&dc_r));
        // 最後のブロックで周波数を見る（途中経過の 1 秒ごとにも出す）
        if ((((b + 1u) == want_blocks) || (((b + 1u) % (96000u / N)) == 0))) {
            const double f = top_frequency(raw, N, dc_l, in, spec);
            sayf(
                "  %5.1f s  L rms %6.1f (%5.2f%%FS) peak %5.0f dc %6.1f | R rms %6.1f dc %6.1f | top %.1f Hz\n",
                ((double)frames / 96000.0), (double)rms_l,
                (((double)rms_l / 4096.0) * 100.0), (double)peak_l,
                (double)dc_l, (double)rms_r, (double)dc_r, f);
        }
    }
    if (blocks) {
        float rms_l, peak_l, dc_l, rms_r, peak_r, dc_r;
        finish((&la), frames, (&rms_l), (&peak_l), (&dc_l));
        finish((&ra), frames, (&rms_r), (&peak_r), (&dc_r));
        sayf(
            "total %u blocks (%u frames): L rms %.1f peak %.0f dc %.1f | R rms %.1f peak %.0f dc %.1f\n",
            blocks, frames, (double)rms_l, (double)peak_l, (double)dc_l,
            (double)rms_r, (double)peak_r, (double)dc_r);
        if (((rms_l < 2.0f) && (rms_r < 2.0f)))
            sayf(
                "(almost no signal -- check the AUDIO IN cable and the player's volume)\n");
    }
    sgx->psram_free(raw);
    sgx->psram_free(in);
    sgx->psram_free(spec);
    return 0;
}
