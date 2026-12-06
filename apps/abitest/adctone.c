// 音声出力（DAC）→ ADC のループバックだけを見る診断（2026-11-11）。
// 1kHz の正弦波を voice 0 / 1 で鳴らし、ADC の既定 L/R（C: 46/47）と A6/A7（40/41）で
// 生の 1 ブロックを取り、RMS / peak / DC を出す。snd_* の戻り値も出す。
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define N 4096u
#define TONE_MHZ 1007812u

static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        sgx->term_write(b, (unsigned)n);
}
static void stat(const uint16_t *raw, unsigned frames, const char *label) {
    for (unsigned c = 0; (c < 2); (c++)) {
        double sum = 0;
        for (unsigned i = 0; (i < frames); (i++))
            sum += ((raw[((i * 2u) + c)] & 0x0FFFu));
        const double mean = ((sum / (double)frames));
        double ss = 0;
        float peak = 0;
        for (unsigned i = 0; (i < frames); (i++)) {
            const float x = (float)((raw[((i * 2u) + c)] & 0x0FFFu) - mean);
            ss += (((double)x * x));
            if ((fabsf(x) > peak))
                peak = fabsf(x);
        }
        sayf("  %-12s %c rms %.1f peak %.1f dc %.1f\n", label, (c ? 'R' : 'L'),
             sqrt((ss / (double)frames)), (double)peak, mean);
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    sayf("ADC tone loopback (ABI %u.%u)\n", sgx->abi_major, sgx->abi_minor);
    uint16_t *raw = sgx->psram_alloc(((N * 2u) * sizeof(uint16_t)), 4);
    if ((!raw)) {
        sayf("no PSRAM\n");
        return 1;
    }
    if ((sgx->size >= (offsetof(sgx_api_t, adc_temperature_mc) +
                       sizeof(sgx->adc_temperature_mc)))) {
        int32_t mc = 0;
        const int tr = sgx->adc_temperature_mc((&mc));
        sayf("temperature    %d %.3f C\n", tr, ((double)mc / 1000.0));
    }
    sayf("snd_open       %d\n", sgx->snd_open());
    sayf("snd_master     %d\n", sgx->snd_master(127));
    for (unsigned ch = 0; (ch < 2); (ch++)) {
        sgx->snd_all_off();
        const int w = sgx->snd_wave(ch, SGX_WAVE_SINE);
        const int a = sgx->snd_adsr(ch, 0, 0, 127, 0);
        const int v = sgx->snd_volume(ch, 100);
        const int n = sgx->snd_note_on(ch, 69, 100);
        const int f = sgx->snd_freq_mhz(ch, TONE_MHZ);
        sayf("voice %u: wave %d adsr %d vol %d note %d freq %d\n", ch, w, a, v,
             n, f);
        sgx->sleep_us(300000);
        sayf("  level %u phase %u\n", sgx->snd_level(ch), sgx->snd_phase(ch));
        for (unsigned p = 0; (p < 2); (p++)) {
            const unsigned l = ((p ? 40u : 46u)), r = ((p ? 41u : 47u));
            memset(raw, 0, ((N * 2u) * sizeof(uint16_t)));
            const int rc = sgx->adc_capture(l, r, raw, N);
            char label[32];
            snprintf(label, sizeof label, "voice%u %u/%u", ch, l, r);
            if ((rc == 0))
                stat(raw, N, label);
            else
                sayf("  %-12s capture rc %d\n", label, rc);
        }
    }
    sgx->snd_all_off();

    // 実績のある SMF（mode0 と同じ WTF4CH.mid）を鳴らして、同じループバックを見る。
    sgx_stat_t st;
    if (((sgx->stat("S:/testapp/WTF4CH.mid", (&st)) == SGX_OK) &&
         (!st.is_dir))) {
        void *mid = sgx->psram_alloc((st.size ? st.size : 1u), 4);
        uint32_t got = 0;
        const char *why = NULL;
        if ((mid && (sgx->read_file("S:/testapp/WTF4CH.mid", mid, st.size,
                                    (&got)) == SGX_OK))) {
            const int ok = sgx->seq_play(mid, got, true, (&why));
            sayf("seq_play       %d %s\n", ok, (why ? why : ""));
            sgx->sleep_us(500000);
            for (unsigned p = 0; (p < 2); (p++)) {
                const unsigned l = ((p ? 40u : 46u)), r = ((p ? 41u : 47u));
                memset(raw, 0, ((N * 2u) * sizeof(uint16_t)));
                const int rc = sgx->adc_capture(l, r, raw, N);
                char label[32];
                snprintf(label, sizeof label, "smf %u/%u", l, r);
                if ((rc == 0))
                    stat(raw, N, label);
                else
                    sayf("  %-12s capture rc %d\n", label, rc);
            }
            sgx->seq_stop();
        }
        if (mid)
            sgx->psram_free(mid);
    } else
        sayf("WTF4CH.mid not found\n");

    sgx->psram_free(raw);
    return 0;
}
