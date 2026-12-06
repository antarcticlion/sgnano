// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// P0 stub. The real YM2203 core (ymfm port) will be added in P1.

#include "sgn_fm.h"

#include <string.h>

#define SGN_FM_MAGIC 0x53474E46u /* "SGNF" */

typedef struct fm_state {
    uint32_t magic;
    sgn_fm_config_t config;
} fm_state_t;

_Static_assert((sizeof(fm_state_t) <= SGN_FM_STATE_BYTES),
               "fm_state_t does not fit in sgn_fm_t");

static fm_state_t *fm_state(sgn_fm_t *fm) {
    if ((fm == NULL))
        return NULL;
    fm_state_t *state = (fm_state_t *)(void *)fm->opaque;
    return (((state->magic == SGN_FM_MAGIC) ? state : NULL));
}

static const fm_state_t *fm_state_const(const sgn_fm_t *fm) {
    if ((fm == NULL))
        return NULL;
    const fm_state_t *state = (const fm_state_t *)(const void *)fm->opaque;
    return (((state->magic == SGN_FM_MAGIC) ? state : NULL));
}

void sgn_fm_config_default(sgn_fm_config_t *config) {
    if ((config == NULL))
        return;
    memset(config, 0, sizeof(*config));
    config->clock_hz = 3579545u;
    config->output_rate_hz = 49716u;
    config->gain_q15 = 32768;
    config->ssg_enable = 1;
}

int sgn_fm_init(sgn_fm_t *fm, const sgn_fm_config_t *config) {
    if (((fm == NULL) || (config == NULL)))
        return SGN_EINVAL;
    if (((config->clock_hz < SGN_FM_MIN_CLOCK_HZ) ||
         (config->clock_hz > SGN_FM_MAX_CLOCK_HZ)))
        return SGN_EINVAL;
    if (((config->output_rate_hz < SGN_FM_MIN_RATE_HZ) ||
         (config->output_rate_hz > SGN_FM_MAX_RATE_HZ)))
        return SGN_EINVAL;
    if ((config->ssg_enable > 1u))
        return SGN_EINVAL;

    memset(fm, 0, sizeof(*fm));
    fm_state_t *state = (fm_state_t *)(void *)fm->opaque;
    state->magic = SGN_FM_MAGIC;
    state->config = (*config);
    if ((state->config.gain_q15 < 0))
        state->config.gain_q15 = 0;
    if ((state->config.gain_q15 > 32768))
        state->config.gain_q15 = 32768;
    return SGN_OK;
}

void sgn_fm_reset(sgn_fm_t *fm) {
    fm_state_t *state = fm_state(fm);
    if ((state == NULL))
        return;
    sgn_fm_config_t config = state->config;
    memset(fm, 0, sizeof(*fm));
    state = (fm_state_t *)(void *)fm->opaque;
    state->magic = SGN_FM_MAGIC;
    state->config = config;
}

void sgn_fm_write_addr(sgn_fm_t *fm, uint8_t addr) {
    (void)fm;
    (void)addr;
}

void sgn_fm_write_data(sgn_fm_t *fm, uint8_t data) {
    (void)fm;
    (void)data;
}

void sgn_fm_write(sgn_fm_t *fm, uint8_t addr, uint8_t data) {
    sgn_fm_write_addr(fm, addr);
    sgn_fm_write_data(fm, data);
}

int sgn_fm_note_on(sgn_fm_t *fm, unsigned channel, unsigned note,
                   unsigned velocity) {
    (void)note;
    (void)velocity;
    if (((fm_state(fm) == NULL) || (channel >= SGN_FM_CHANNELS)))
        return SGN_EINVAL;
    return SGN_EUNSUP;
}

int sgn_fm_note_off(sgn_fm_t *fm, unsigned channel) {
    if (((fm_state(fm) == NULL) || (channel >= SGN_FM_CHANNELS)))
        return SGN_EINVAL;
    return SGN_EUNSUP;
}

void sgn_fm_set_gain(sgn_fm_t *fm, int32_t gain_q15) {
    fm_state_t *state = fm_state(fm);
    if ((state == NULL))
        return;
    if ((gain_q15 < 0))
        gain_q15 = 0;
    if ((gain_q15 > 32768))
        gain_q15 = 32768;
    state->config.gain_q15 = gain_q15;
}

int32_t sgn_fm_get_gain(const sgn_fm_t *fm) {
    const fm_state_t *state = fm_state_const(fm);
    return (((state != NULL) ? state->config.gain_q15 : 0));
}

uint8_t sgn_fm_read_status(sgn_fm_t *fm) {
    return (((fm_state(fm) != NULL) ? 0u : 0u));
}

void sgn_fm_generate_mono(sgn_fm_t *fm, int16_t *dst, unsigned frames) {
    if ((((fm_state(fm) == NULL) || (dst == NULL)) || (frames == 0)))
        return;
    memset(dst, 0, ((size_t)frames * sizeof(*dst)));
}

void sgn_fm_generate_stereo(sgn_fm_t *fm, int16_t *dst, unsigned frames) {
    if ((((fm_state(fm) == NULL) || (dst == NULL)) || (frames == 0)))
        return;
    memset(dst, 0, (((size_t)frames * 2u) * sizeof(*dst)));
}
