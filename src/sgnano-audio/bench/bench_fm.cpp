// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#include "sgn_fm.h"

#include <cstdint>
#include <cstdio>
#include <ctime>

static double now_sec() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int main() {
    static sgn_fm_t fm;
    sgn_fm_config_t config;
    sgn_fm_config_default(&config);
    config.output_rate_hz = 49716;

    if (sgn_fm_init(&fm, &config) != SGN_OK) {
        std::printf("sgn_fm_init failed\n");
        return 1;
    }
    if (sgn_fm_note_on(&fm, 0, 60, 100) != SGN_OK ||
        sgn_fm_note_on(&fm, 1, 64, 100) != SGN_OK ||
        sgn_fm_note_on(&fm, 2, 67, 100) != SGN_OK) {
        std::printf("sgn_fm_note_on failed\n");
        return 1;
    }

    const unsigned rate = config.output_rate_hz;
    const unsigned seconds = 10;
    const unsigned total = rate * seconds;
    int16_t buf[256];
    volatile int64_t sum = 0;
    unsigned done = 0;

    const double t0 = now_sec();
    while (done < total) {
        unsigned n = total - done;
        if (n > 256)
            n = 256;
        sgn_fm_generate_mono(&fm, buf, n);
        for (unsigned i = 0; i < n; i++)
            sum += buf[i];
        done += n;
    }
    const double elapsed = now_sec() - t0;

    std::printf("rate=%u frames=%u elapsed=%.6f s audio=%.3f s realtime=%.2fx ns/frame=%.2f sum=%lld\n",
                rate, total, elapsed, (double)seconds,
                (double)seconds / elapsed, elapsed * 1e9 / total,
                (long long)sum);
    return 0;
}
