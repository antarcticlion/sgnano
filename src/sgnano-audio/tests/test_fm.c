// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#include "sgn_fm.h"

#include <assert.h>
#include <string.h>

static sgn_fm_t fm;
static int16_t samples[512 * 2];

static int is_silent(const int16_t *p, size_t count) {
    for (size_t i = 0; (i < count); (i++)) {
        if ((p[i] != 0))
            return 0;
    }
    return 1;
}

static int has_signal(const int16_t *p, size_t count) {
    for (size_t i = 0; (i < count); (i++)) {
        if ((p[i] != 0))
            return 1;
    }
    return 0;
}

int main(void) {
    sgn_fm_config_t config;
    sgn_fm_config_default((&config));
    assert((config.clock_hz == 3579545u));
    assert((config.output_rate_hz == 49716u));
    assert((config.gain_q15 == 32768));
    assert((config.ssg_enable == 1u));

    assert((sgn_fm_init((&fm), (&config)) == SGN_OK));
    assert((sgn_fm_get_gain((&fm)) == 32768));

    memset(samples, 0x7f, sizeof(samples));
    sgn_fm_generate_mono((&fm), samples, 256);
    assert(is_silent(samples, 256));

    assert((sgn_fm_note_on((&fm), 0, 60, 100) == SGN_OK));
    memset(samples, 0, sizeof(samples));
    sgn_fm_generate_mono((&fm), samples, 512);
    assert(has_signal(samples, 512));

    assert((sgn_fm_note_on((&fm), 1, 64, 100) == SGN_OK));
    memset(samples, 0, sizeof(samples));
    sgn_fm_generate_stereo((&fm), samples, 512);
    assert(has_signal(samples, (512 * 2)));
    for (unsigned i = 0; (i < 512); (i++))
        assert((samples[(i * 2)] == samples[((i * 2) + 1)]));

    assert((sgn_fm_note_off((&fm), 0) == SGN_OK));
    assert((sgn_fm_note_off((&fm), 1) == SGN_OK));

    assert((sgn_fm_note_on((&fm), 0, 60, 0) == SGN_OK));
    assert((sgn_fm_note_on((&fm), 3, 60, 100) == SGN_EINVAL));
    assert((sgn_fm_note_on((&fm), 0, 128, 100) == SGN_EINVAL));
    assert((sgn_fm_note_on((&fm), 0, 60, 128) == SGN_EINVAL));
    assert((sgn_fm_note_off((&fm), 3) == SGN_EINVAL));

    sgn_fm_write_addr((&fm), 0x28);
    sgn_fm_write_data((&fm), 0x00);
    sgn_fm_write((&fm), 0x28, 0x00);
    (void)sgn_fm_read_status((&fm));

    sgn_fm_set_gain((&fm), 12345);
    assert((sgn_fm_get_gain((&fm)) == 12345));
    sgn_fm_set_gain((&fm), 99999);
    assert((sgn_fm_get_gain((&fm)) == 32768));
    sgn_fm_set_gain((&fm), -1);
    assert((sgn_fm_get_gain((&fm)) == 0));

    sgn_fm_reset((&fm));
    memset(samples, 0x7f, sizeof(samples));
    sgn_fm_generate_mono((&fm), samples, 256);
    assert(is_silent(samples, 256));
    assert((sgn_fm_get_gain((&fm)) == 0));

    /* SSG smoke test: three tones, fixed volume. */
    sgn_fm_set_gain((&fm), 32768);
    sgn_fm_write((&fm), 0x00, 0x55);
    sgn_fm_write((&fm), 0x01, 0x00);
    sgn_fm_write((&fm), 0x02, 0x77);
    sgn_fm_write((&fm), 0x03, 0x00);
    sgn_fm_write((&fm), 0x04, 0x99);
    sgn_fm_write((&fm), 0x05, 0x00);
    sgn_fm_write((&fm), 0x07, 0x38);
    sgn_fm_write((&fm), 0x08, 0x0c);
    sgn_fm_write((&fm), 0x09, 0x0c);
    memset(samples, 0, sizeof(samples));
    sgn_fm_generate_mono((&fm), samples, 512);
    assert(has_signal(samples, 512));

    /* Timer A smoke test: load and enable, then advance enough samples. */
    sgn_fm_reset((&fm));
    sgn_fm_write((&fm), 0x24, 0xff);
    sgn_fm_write((&fm), 0x25, 0x03);
    sgn_fm_write((&fm), 0x27, 0x05);
    for (int i = 0; (i < 8); (i++))
        sgn_fm_generate_mono((&fm), samples, 256);
    assert(((sgn_fm_read_status((&fm)) & 0x01u) != 0u));

    /* 4 MHz / 44.1 kHz path. */
    sgn_fm_config_t cfg4 = config;
    cfg4.clock_hz = 4000000u;
    cfg4.output_rate_hz = 44100u;
    assert((sgn_fm_init((&fm), (&cfg4)) == SGN_OK));
    assert((sgn_fm_note_on((&fm), 0, 69, 100) == SGN_OK));
    memset(samples, 0, sizeof(samples));
    sgn_fm_generate_mono((&fm), samples, 512);
    assert(has_signal(samples, 512));

    sgn_fm_config_t bad = config;
    bad.clock_hz = 0;
    assert((sgn_fm_init((&fm), (&bad)) == SGN_EINVAL));
    bad = config;
    bad.output_rate_hz = 100;
    assert((sgn_fm_init((&fm), (&bad)) == SGN_EINVAL));
    bad = config;
    bad.ssg_enable = 2;
    assert((sgn_fm_init((&fm), (&bad)) == SGN_EINVAL));
    assert((sgn_fm_init(NULL, (&config)) == SGN_EINVAL));
    assert((sgn_fm_init((&fm), NULL) == SGN_EINVAL));

    return 0;
}
