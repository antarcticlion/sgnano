// ADC（ABI 5.1、2026-11-11）の試し。ファイラーから走らせる。
// 使えるピンを列挙して単発で読み、96kHz の連続取り込みを既定 L/R で 100ms 回す。
// C ボードでは A6/A7（GP40/41）でも回す。さらに DAC の出力を ADC に入れたループバックで、
// 1kHz の正弦波を生の 1 ブロック（4096 フレーム）取り込み、RMS・ピーク・SNR・THD+N を出す。
// 入力に何もつないでいなくても測定値は出る（ループバックの判定だけ FAIL になる）。
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define HAS(field)                                                             \
    (sgx->size >= offsetof(sgx_api_t, field) + sizeof(sgx->field))
#define N 4096u
#define TONE_BIN 43u // 4096 点、96kHz で 1007.8125 Hz
#define TONE_MHZ 1007812u
#define PI 3.14159265358979323846f

static unsigned fails, checks;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        say(b);
}
static void check(const char *name, bool ok) {
    checks++;
    if ((!ok))
        fails++;
    sayf("  %-24s %s\n", name, (ok ? "ok" : "FAIL"));
}

// 生の 12 ビット（L,R 交互）の時間領域。左チャンネルだけを見る。
static void time_stats(const uint16_t *raw, unsigned frames, const char *label,
                       float *rms, float *peak, float *dc) {
    const unsigned n = ((frames * 2u));
    double sum = 0;
    for (unsigned i = 0; (i < n); (i++))
        sum += ((raw[i] & 0x0FFFu));
    const double mean = ((sum / (double)n));
    double ss = 0;
    float pk = 0;
    for (unsigned i = 0; (i < frames); (i++)) {
        const float x = (float)((raw[(i * 2u)] & 0x0FFFu) - mean);
        ss += (((double)x * x));
        if ((fabsf(x) > pk))
            pk = fabsf(x);
    }
    *rms = (float)sqrt((ss / (double)frames));
    *peak = pk;
    *dc = (float)mean;
    sayf("  %-10s rms %.1f peak %.1f dc %.1f (12-bit, L)\n", label,
         (double)(*rms), (double)(*peak), (double)(*dc));
}

// 1kHz の正弦波を Hann 窓で FFT し、fundamental と 2〜5 次高調波、残り（雑音）に分ける。
static double analyze_quality(const uint16_t *raw, unsigned frames, float dc,
                              float *in, float *spec) {
    for (unsigned i = 0; (i < frames); (i++)) {
        const float w = ((0.5f - (0.5f * cosf((((2.0f * PI) * (float)i) /
                                               (float)(frames - 1u))))));
        in[i] = ((((float)(raw[(i * 2u)] & 0x0FFFu) - dc) * w));
    }
    if ((sgx->fft_real(in, spec, frames) != 0))
        return -1.0;
    double fund = 0, harm = 0, noise = 0, maxp = 0;
    unsigned maxk = 0;
    for (unsigned k = 1; (k <= (frames / 2u)); (k++)) {
        const double p = (((double)spec[k] * spec[k]));
        if ((p > maxp)) {
            maxp = p;
            maxk = k;
        }
        const int kk = (int)k;
        const int near_f =
            (((kk >= ((int)TONE_BIN - 2)) && (kk <= ((int)TONE_BIN + 2))));
        const int near_h = (((((abs((kk - ((int)TONE_BIN * 2))) <= 2) ||
                               (abs((kk - ((int)TONE_BIN * 3))) <= 2)) ||
                              (abs((kk - ((int)TONE_BIN * 4))) <= 2)) ||
                             (abs((kk - ((int)TONE_BIN * 5))) <= 2)));
        if (near_f)
            fund += p;
        else if (near_h)
            harm += p;
        else
            noise += p;
    }
    sayf("  peak %.1f Hz (bin %u)\n",
         (((double)maxk * 96000.0) / (double)frames), maxk);
    return (((fund > 0) ? (sqrt(((harm + noise) / fund)) * 100.0) : -1.0));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    sayf("ADC ABI test (firmware ABI %u.%u, table %lu)\n", sgx->abi_major,
         sgx->abi_minor, (unsigned long)sgx->size);
    if ((!HAS(adc_can_read))) {
        say("this firmware has no ADC (needs ABI 5.1)\n");
        return 1;
    }

    uint8_t pins[SGX_ADC_MAX_PINS];
    const unsigned n = sgx->adc_pins(pins, SGX_ADC_MAX_PINS);
    sayf("pins:");
    for (unsigned i = 0; (i < n); (i++))
        sayf(" %u", pins[i]);
    say("\n");
    check("adc_pins > 0", (n > 0));

    for (unsigned i = 0; (i < n); (i++)) {
        const int v = sgx->adc_read(pins[i]);
        char name[32];
        snprintf(name, sizeof name, "read %u", pins[i]);
        check(name, ((v >= 0) && (v <= 4095)));
        check("can_read", sgx->adc_can_read(pins[i]));
    }
    check("bad pin refused", (sgx->adc_read(0) == -SGX_EINVAL));
    if (HAS(adc_temperature_mc)) {
        int32_t mc = 0;
        const int tr = sgx->adc_temperature_mc((&mc));
        sayf("  temperature %.3f C\n", ((double)mc / 1000.0));
        check("temperature", (((tr == 0) && (mc > -40000)) && (mc < 150000)));
    }

    // 96kHz の連続取り込み（ボイス 0 で鳴らす）
    const int rc = sgx->adc_start(0, 0);
    check("adc_start(default)", (rc == 0));
    if ((rc == 0)) {
        check("adc_active", sgx->adc_active());
        check("adc_read busy", (sgx->adc_read(46) == -SGX_EBUSY));
        sgx->sleep_us(100000);
        sgx_adc_stats_t st;
        memset((&st), 0, sizeof st);
        sgx->adc_stats((&st));
        sayf(
            "    frames %lu dropped %lu underruns %lu over %lu peak %u/%u dc %u/%u\n",
            (unsigned long)st.frames, (unsigned long)st.dropped,
            (unsigned long)st.underruns, (unsigned long)st.fifo_over,
            st.peak[0], st.peak[1], st.dc[0], st.dc[1]);
        check("frames > 0", (st.frames > 0));
        sgx->adc_stop();
        check("adc_stop", (!sgx->adc_active()));
    }

    unsigned cap_l = 40, cap_r = 41; // P の既定 L/R
    for (unsigned i = 0; (i < n); (i++))
        if ((pins[i] == 46)) {
            cap_l = 46;
            cap_r = 47;
        } // C の専用 L/R

    if (sgx->adc_can_read(46)) {
        const int r2 = sgx->adc_start(40, 41); // C ボードの A6/A7
        check("adc_start(40,41)", (r2 == 0));
        if ((r2 == 0)) {
            sgx->sleep_us(100000);
            sgx_adc_stats_t st;
            memset((&st), 0, sizeof st);
            sgx->adc_stats((&st));
            check("A6/A7 frames > 0", (st.frames > 0));
            sgx->adc_stop();
        }
    }

    // ループバックの音質。DAC の 1kHz 正弦波を、既定 L/R と（C なら）A6/A7 の両方で測る。
    if ((!HAS(adc_capture))) {
        say("adc_capture is not in this firmware\n");
    } else if ((!sgx->snd_open())) {
        say("audio could not open -- skipping the loopback quality test\n");
    } else {
        uint16_t *raw = sgx->psram_alloc(((N * 2u) * sizeof(uint16_t)), 4);
        float *in = sgx->psram_alloc((N * sizeof(float)), 4);
        float *spec = sgx->psram_alloc((((N / 2u) + 1u) * sizeof(float)), 4);
        if ((((!raw) || (!in)) || (!spec))) {
            say("no PSRAM for the quality test\n");
        } else {
            unsigned pair[2][2] = {{cap_l, cap_r}, {40, 41}};
            unsigned npair = ((sgx->adc_can_read(46) ? 2u : 1u));
            float best_sig = 0, best_noise = 0;
            double best_snr = -999.0, best_thd = -1.0;
            sgx->snd_master(127);
            sgx->snd_wave(1, SGX_WAVE_SINE);
            sgx->snd_adsr(1, 0, 0, 127, 0);
            sgx->snd_volume(1, 127);
            sgx->snd_expression(1, 127);
            for (unsigned p = 0; (p < npair); (p++)) {
                const unsigned l = pair[p][0], r = pair[p][1];
                sgx->snd_note_on(1, 69, 127);
                sgx->snd_freq_mhz(1, TONE_MHZ);
                sgx->sleep_us(200000);
                memset(raw, 0, ((N * 2u) * sizeof(uint16_t)));
                const int tr = sgx->adc_capture(l, r, raw, N);
                float sig_rms = 0, sig_peak = 0, sig_dc = 0;
                char label[32];
                snprintf(label, sizeof label, "tone %u/%u", l, r);
                if ((tr == 0))
                    time_stats(raw, N, label, (&sig_rms), (&sig_peak),
                               (&sig_dc));
                const double thd =
                    (((tr == 0) ? analyze_quality(raw, N, sig_dc, in, spec)
                                : -1.0));
                sgx->snd_all_off();
                sgx->sleep_us(200000);
                memset(raw, 0, ((N * 2u) * sizeof(uint16_t)));
                const int nr = sgx->adc_capture(l, r, raw, N);
                float noise_rms = 1.0f, noise_peak = 0, noise_dc = 0;
                snprintf(label, sizeof label, "silence %u/%u", l, r);
                if ((nr == 0))
                    time_stats(raw, N, label, (&noise_rms), (&noise_peak),
                               (&noise_dc));
                const double snr = ((
                    ((sig_rms > 0) && (noise_rms > 0))
                        ? (20.0 * log10(((double)sig_rms / (double)noise_rms)))
                        : 0.0));
                sayf(
                    "  pair %u/%u: signal %.1f, noise %.1f, SNR %.1f dB, THD+N %.2f%%\n",
                    l, r, (double)sig_rms, (double)noise_rms, snr, thd);
                if (((tr == 0) && (nr == 0))) {
                    if ((((sig_rms > 20.0f) &&
                          (sig_rms > (noise_rms * 4.0f))) &&
                         (snr > best_snr))) {
                        best_snr = snr;
                        best_sig = sig_rms;
                        best_noise = noise_rms;
                    }
                    if (((thd >= 0) && ((best_thd < 0) || (thd < best_thd))))
                        best_thd = thd;
                }
            }
            sayf(
                "  loopback best: signal %.1f, noise %.1f, SNR %.1f dB, THD+N %.2f%%\n",
                (double)best_sig, (double)best_noise, best_snr, best_thd);
            sayf(
                "  (signal is %.1f%% of full scale; SNR/THD+N are noise-limited at this level)\n",
                (double)((best_sig / 4096.0f) * 100.0f));
            check("loopback tone",
                  ((best_sig > 20.0f) && (best_sig > (best_noise * 2.0f))));
            check("THD+N < 50%", ((best_thd >= 0) && (best_thd < 50.0)));
        }
        if (raw)
            sgx->psram_free(raw);
        if (in)
            sgx->psram_free(in);
        if (spec)
            sgx->psram_free(spec);
    }

    sayf("%s: %u checks, %u failed\n", (fails ? "FAIL" : "PASS"), checks,
         fails);
    return ((fails ? 1 : 0));
}
