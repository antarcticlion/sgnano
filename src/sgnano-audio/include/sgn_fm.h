#ifndef SGN_FM_H
#define SGN_FM_H

#include "sgn_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * YM2203 (OPN) FM sound source.
 *
 * The caller owns the state. sgn_fm_t is intentionally a fixed-size union so
 * that it can live in SRAM, PSRAM, or a static buffer without malloc.
 *
 * Output is signed 16-bit. Mono output is the chip's natural output; the
 * stereo helper duplicates it to left/right. The caller is responsible for
 * buffering and for feeding the stream to the platform audio device.
 */

#define SGN_FM_STATE_BYTES (16u * 1024u)
#define SGN_FM_CHANNELS 3u
#define SGN_FM_SSG_CHANNELS 3u

#define SGN_FM_MIN_CLOCK_HZ 1000000u
#define SGN_FM_MAX_CLOCK_HZ 8000000u
#define SGN_FM_MIN_RATE_HZ 8000u
#define SGN_FM_MAX_RATE_HZ 50000u

typedef union sgn_fm {
    uint64_t align;
    uint8_t opaque[SGN_FM_STATE_BYTES];
} sgn_fm_t;

typedef struct sgn_fm_config {
    uint32_t clock_hz;       /* 3579545 (PC-98) or 4000000, etc. */
    uint32_t output_rate_hz; /* 49716 (native), 44100, 50000, ... */
    int32_t gain_q15;        /* 32768 = 1.0, 0 = mute */
    uint8_t ssg_enable;      /* 0 = FM only, 1 = FM + SSG */
    uint8_t reserved[3];
} sgn_fm_config_t;

/* Fills config with the default: 3579545 Hz clock, 49716 Hz output,
 * gain 1.0, SSG enabled. */
void sgn_fm_config_default(sgn_fm_config_t *config);

/* Initializes the chip state. Returns SGN_OK or a negative error. */
int sgn_fm_init(sgn_fm_t *fm, const sgn_fm_config_t *config);

/* Resets the chip registers and internal state, keeping the config. */
void sgn_fm_reset(sgn_fm_t *fm);

/* Raw register access. The YM2203 has an address port and a data port. */
void sgn_fm_write_addr(sgn_fm_t *fm, uint8_t addr);
void sgn_fm_write_data(sgn_fm_t *fm, uint8_t data);

/* Convenience: write address then data. */
void sgn_fm_write(sgn_fm_t *fm, uint8_t addr, uint8_t data);

/* Thin note helpers. These use a small default patch table and are meant for
 * simple sound effects and tests; full music should use raw register writes. */
int sgn_fm_note_on(sgn_fm_t *fm, unsigned channel, unsigned note,
                   unsigned velocity);
int sgn_fm_note_off(sgn_fm_t *fm, unsigned channel);

/* Master gain, 0..32768 (32768 = 1.0). Values outside the range are clamped. */
void sgn_fm_set_gain(sgn_fm_t *fm, int32_t gain_q15);
int32_t sgn_fm_get_gain(const sgn_fm_t *fm);

/* YM2203 status register (busy/timer flags). */
uint8_t sgn_fm_read_status(sgn_fm_t *fm);

/* Generates signed 16-bit samples. 'frames' is the number of mono samples. */
void sgn_fm_generate_mono(sgn_fm_t *fm, int16_t *dst, unsigned frames);

/* Generates interleaved stereo (L, R, L, R, ...). 'frames' is per channel. */
void sgn_fm_generate_stereo(sgn_fm_t *fm, int16_t *dst, unsigned frames);

#ifdef __cplusplus
}
#endif

#endif /* SGN_FM_H */
