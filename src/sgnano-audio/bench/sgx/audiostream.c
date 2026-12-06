// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// P4 SGX test: three independent voices.
//   voice 0 = MP3 (SFX-like), voice 1 = OGG (BGM), voice 2 = YM2203 FM.
// Hardware test for SGX ABI 4.2.  The feeder keeps every ring as full as it can
// (no fixed 256-frame quota and no per-loop sleep), so underruns reflect the
// CPU, not the test's pacing.

#include "sgx_api.h"
#include "sgn_codec.h"
#include "sgn_fm.h"

#include <stdio.h>
#include <string.h>

extern const unsigned char audiotest_ogg[];
extern const unsigned int audiotest_ogg_len;
extern const unsigned char audiotest_mp3[];
extern const unsigned int audiotest_mp3_len;

#define OGG_PORT 1u
#define FM_PORT 2u
#define MP3_PORT 0u
#define FM_RATE 49716u
#define CHUNK 512u
#define RUN_MS 8000u

static sgn_codec_t ogg_codec;
static sgn_codec_t mp3_codec;
static sgn_fm_t fm;
static int16_t tmp[CHUNK * 2];
static int16_t mono[CHUNK];

static void out(const sgx_api_t *api, const char *s) {
    api->term_write(s, (unsigned)strlen(s));
}

static void out_num(const sgx_api_t *api, const char *name, int v) {
    char line[96];
    snprintf(line, sizeof(line), "%s: %d\n", name, v);
    out(api, line);
}

static int feed_codec(const sgx_api_t *api, sgn_codec_t *codec, unsigned port,
                      int *eof, int *frames) {
    if ((*eof))
        return 0;
    int n = sgn_codec_decode(codec, tmp, CHUNK);
    if ((n <= 0)) {
        *eof = 1;
        return 0;
    }
    int w = api->stream_write(port, tmp, (unsigned)n);
    if ((w > 0))
        *frames += w;
    return w;
}

static int feed_fm(const sgx_api_t *api, int *eof, int *frames) {
    if ((*eof))
        return 0;
    unsigned remain = (((FM_RATE * 2u) - (unsigned)(*frames)));
    if ((remain == 0)) {
        *eof = 1;
        return 0;
    }
    unsigned n = (((remain < CHUNK) ? remain : CHUNK));
    sgn_fm_generate_mono((&fm), mono, n);
    for (unsigned i = 0; (i < n); (i++)) {
        tmp[(i * 2u)] = mono[i];
        tmp[((i * 2u) + 1u)] = mono[i];
    }
    int w = api->stream_write(FM_PORT, tmp, n);
    if ((w > 0))
        *frames += w;
    return w;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;

    out(api, "AUDIOSTREAM (sgnano-audio P4, ABI 4.2)\n");

    int ogg_ok = ((sgn_codec_open_memory((&ogg_codec), audiotest_ogg,
                                         audiotest_ogg_len, NULL) == SGN_OK));
    int mp3_ok = ((sgn_codec_open_memory((&mp3_codec), audiotest_mp3,
                                         audiotest_mp3_len, NULL) == SGN_OK));

    int e_ogg = ((ogg_ok ? api->stream_open(OGG_PORT, 44100) : -1));
    int e_fm = api->stream_open(FM_PORT, FM_RATE);
    int e_mp3 = ((mp3_ok ? api->stream_open(MP3_PORT, 32000) : -1));
    out_num(api, "stream_open OGG", e_ogg);
    out_num(api, "stream_open FM", e_fm);
    out_num(api, "stream_open MP3", e_mp3);

    sgn_fm_config_t cfg;
    sgn_fm_config_default((&cfg));
    cfg.output_rate_hz = FM_RATE;
    if ((sgn_fm_init((&fm), (&cfg)) == SGN_OK)) {
        sgn_fm_note_on((&fm), 0, 60, 110);
        sgn_fm_note_on((&fm), 1, 64, 100);
        sgn_fm_note_on((&fm), 2, 67, 90);
    }

    int ogg_eof = (!ogg_ok), mp3_eof = (!mp3_ok), fm_eof = ((e_fm != 0));
    int ogg_frames = 0, mp3_frames = 0, fm_frames = 0;
    const uint32_t start = api->ms();
    for (;;) {
        if ((((api->ms() - start) > RUN_MS) || api->stop_requested()))
            break;
        if (((((e_ogg != 0) || ogg_eof) && ((e_mp3 != 0) || mp3_eof)) &&
             ((e_fm != 0) || fm_eof)))
            break;
        int fed = 0;
        /* Fill whichever rings have room; the emptiest stream is served every pass. */
        if ((((e_ogg == 0) && (!ogg_eof)) &&
             (api->stream_space(OGG_PORT) >= CHUNK))) {
            (void)feed_codec(api, (&ogg_codec), OGG_PORT, (&ogg_eof),
                             (&ogg_frames));
            fed = 1;
        }
        if ((((e_mp3 == 0) && (!mp3_eof)) &&
             (api->stream_space(MP3_PORT) >= CHUNK))) {
            (void)feed_codec(api, (&mp3_codec), MP3_PORT, (&mp3_eof),
                             (&mp3_frames));
            fed = 1;
        }
        if ((((e_fm == 0) && (!fm_eof)) &&
             (api->stream_space(FM_PORT) >= CHUNK))) {
            (void)feed_fm(api, (&fm_eof), (&fm_frames));
            fed = 1;
        }
        if ((!fed))
            api->sleep_us(500);
    }

    out_num(api, "OGG frames", ogg_frames);
    out_num(api, "MP3 frames", mp3_frames);
    out_num(api, "FM frames", fm_frames);
    out_num(api, "OGG underruns", (int)api->stream_underruns(OGG_PORT));
    out_num(api, "FM underruns", (int)api->stream_underruns(FM_PORT));
    out_num(api, "MP3 underruns", (int)api->stream_underruns(MP3_PORT));

    api->sleep_us(200000); /* drain the 4KB rings before closing */

    if ((e_ogg == 0))
        api->stream_close(OGG_PORT);
    if ((e_fm == 0))
        api->stream_close(FM_PORT);
    if ((e_mp3 == 0))
        api->stream_close(MP3_PORT);
    if (ogg_ok)
        sgn_codec_close((&ogg_codec));
    if (mp3_ok)
        sgn_codec_close((&mp3_codec));

    out(api, "done (any key)\n");
    api->key(true);
    return 0;
}
