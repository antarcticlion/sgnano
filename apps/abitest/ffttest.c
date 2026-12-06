// SGX の FFT ABI の試し（2026-10-30、ABI 1.7 で追加。2026-10-31 から ABI 2.0）。A:/ などに置いて Enter で走らせる。
// 256 点と 1024 点で、正弦波のピーク・逆変換の往復・実数入力の振幅を確かめる。
// 配列はアプリの .bss（PSRAM）に置く（SDK の malloc は使わない）。
// 画面はテキスト。終わると SGX_F_WAIT_KEY でキーを待つ（FLAGS 4）。
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define PI 3.14159265358979323846f
#define MAXN 1024u

static float re[MAXN], im[MAXN], ir[MAXN], ii[MAXN], sig[MAXN], out[MAXN];

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        say(b);
}

static bool near(float a, float b, float tol) {
    return ((fabsf((a - b)) <= tol));
}

static bool test_n(unsigned n, unsigned bin) {
    if (((n < 2u) || (n > MAXN)))
        return false;
    for (unsigned i = 0; (i < n); (i++)) {
        const float v =
            cosf(((((2.0f * PI) * (float)bin) * (float)i) / (float)n));
        re[i] = v;
        im[i] = 0.0f;
        sig[i] = v;
    }
    const int e1 = sgx->fft(re, im, n, false);
    unsigned peak = 0;
    float pm = 0.0f;
    for (unsigned k = 0; (k <= (n / 2u)); (k++)) {
        const float m = sqrtf(((re[k] * re[k]) + (im[k] * im[k])));
        if ((m > pm)) {
            pm = m;
            peak = k;
        }
    }
    const bool ok1 = ((((e1 == 0) && (peak == bin)) &&
                       near(pm, ((float)n / 2.0f), ((float)n / 100.0f))));

    memcpy(ir, re, (n * sizeof(float)));
    memcpy(ii, im, (n * sizeof(float)));
    const int e2 = sgx->fft(ir, ii, n, true);
    float maxerr = 0.0f;
    for (unsigned i = 0; (i < n); (i++)) {
        const float want =
            cosf(((((2.0f * PI) * (float)bin) * (float)i) / (float)n));
        const float d = fabsf(((ir[i] / (float)n) - want));
        if ((d > maxerr))
            maxerr = d;
    }
    const bool ok2 = (((e2 == 0) && (maxerr < 0.01f)));

    const int e3 = sgx->fft_real(sig, out, n);
    unsigned peak2 = 0;
    float pm2 = 0.0f;
    for (unsigned k = 0; (k <= (n / 2u)); (k++))
        if ((out[k] > pm2)) {
            pm2 = out[k];
            peak2 = k;
        }
    const bool ok3 = ((((e3 == 0) && (peak2 == bin)) &&
                       near(pm2, ((float)n / 2.0f), ((float)n / 100.0f))));

    sayf(
        "  n=%u bin=%u: peak %u (%.1f), inverse err %.4f, real peak %u (%.1f) -> %s\n",
        n, bin, peak, (double)pm, (double)maxerr, peak2, (double)pm2,
        (((ok1 && ok2) && ok3) ? "ok" : "NG"));
    return (((ok1 && ok2) && ok3));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    say("FFT: set_mode\n");
    const char *why = api->set_mode(SGX_MODE_TEXT);
    if (why) {
        sayf("set_mode: %s\n", why);
        return 1;
    }
    sayf("FFT ABI test (ABI %u.%u, table %lu)\n", api->abi_major,
         api->abi_minor, (unsigned long)api->size);
    bool ok = true;
    ok &= test_n(256, 16);
    ok &= test_n(1024, 64);
    const int bad = api->fft(NULL, NULL, 100, false);
    const bool okbad = ((bad == -SGX_EINVAL));
    sayf("  invalid n: %d (want %d) -> %s\n", bad, -SGX_EINVAL,
         (okbad ? "ok" : "NG"));
    ok &= okbad;
    say((ok ? "FFT: all ok\n" : "FFT: NG\n"));
    return ((ok ? 0 : 1));
}
