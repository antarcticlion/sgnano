// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// SGX audio test for P3.
//
// Decodes an embedded OGG and MP3, generates an FM chord, and plays them
// through the existing PCM API (one stream on the last port). This is a
// bring-up/CPU test, not the final multi-stream voice layout.

#include "sgx_api.h"
#include "sgn_codec.h"
#include "sgn_fm.h"

#include <stdio.h>
#include <string.h>

extern const unsigned char audiotest_ogg[];
extern const unsigned int audiotest_ogg_len;
extern const unsigned char audiotest_mp3[];
extern const unsigned int audiotest_mp3_len;

#define OGG_MAX_FRAMES 88200u
#define MP3_MAX_FRAMES 172800u
#define FM_MAX_FRAMES 100000u
#define FM_RATE 49716u

static sgn_codec_t codec;
static sgn_fm_t fm;

static int16_t ogg_l[OGG_MAX_FRAMES];
static int16_t ogg_r[OGG_MAX_FRAMES];
static int16_t mp3_mono[MP3_MAX_FRAMES];
static int16_t fm_mono[FM_MAX_FRAMES];
static int16_t tmp[1024 * 2];

static void out(const sgx_api_t *api, const char *s) {
    api->term_write(s, (unsigned)strlen(s));
}

static void out_result(const sgx_api_t *api, const char *name, uint32_t frames,
                       uint32_t rate, uint64_t us) {
    char line[160];
    double sec = ((us / 1000000.0));
    double audio = ((rate ? ((double)frames / (double)rate) : 0.0));
    double realtime = (((sec > 0.0) ? (audio / sec) : 0.0));
    snprintf(line, sizeof(line),
             "%s: %u frames, %u us (%.3f s audio, %.1fx realtime)\n", name,
             frames, (unsigned)us, audio, realtime);
    out(api, line);
}

static uint32_t decode_ogg(const sgx_api_t *api, int *ok) {
    sgn_codec_info_t info;
    if ((sgn_codec_open_memory((&codec), audiotest_ogg, audiotest_ogg_len,
                               NULL) != SGN_OK)) {
        out(api, "OGG open failed\n");
        *ok = 0;
        return 0;
    }
    if ((sgn_codec_info((&codec), (&info)) != SGN_OK)) {
        out(api, "OGG info failed\n");
        sgn_codec_close((&codec));
        *ok = 0;
        return 0;
    }

    const uint64_t t0 = api->us();
    uint32_t frames = 0;
    for (;;) {
        int n = sgn_codec_decode((&codec), tmp, 1024);
        if ((n <= 0))
            break;
        if (((frames + (uint32_t)n) > OGG_MAX_FRAMES))
            break;
        for (int i = 0; (i < n); (i++)) {
            ogg_l[(frames + (uint32_t)i)] = tmp[(i * 2)];
            ogg_r[(frames + (uint32_t)i)] = tmp[((i * 2) + 1)];
        }
        frames += (uint32_t)n;
    }
    const uint64_t t1 = api->us();
    sgn_codec_close((&codec));
    out_result(api, "OGG decode", frames, info.sample_rate, (t1 - t0));
    *ok = 1;
    return frames;
}

static uint32_t decode_mp3(const sgx_api_t *api, int *ok) {
    sgn_codec_info_t info;
    if ((sgn_codec_open_memory((&codec), audiotest_mp3, audiotest_mp3_len,
                               NULL) != SGN_OK)) {
        out(api, "MP3 open failed\n");
        *ok = 0;
        return 0;
    }
    if ((sgn_codec_info((&codec), (&info)) != SGN_OK)) {
        out(api, "MP3 info failed\n");
        sgn_codec_close((&codec));
        *ok = 0;
        return 0;
    }

    const uint64_t t0 = api->us();
    uint32_t frames = 0;
    for (;;) {
        int n = sgn_codec_decode((&codec), tmp, 1024);
        if ((n <= 0))
            break;
        if (((frames + (uint32_t)n) > MP3_MAX_FRAMES))
            break;
        for (int i = 0; (i < n); (i++))
            mp3_mono[(frames + (uint32_t)i)] =
                tmp[(i * 2)]; /* source is mono */
        frames += (uint32_t)n;
    }
    const uint64_t t1 = api->us();
    sgn_codec_close((&codec));
    out_result(api, "MP3 decode", frames, info.sample_rate, (t1 - t0));
    *ok = 1;
    return frames;
}

static uint32_t generate_fm(const sgx_api_t *api, int *ok) {
    sgn_fm_config_t config;
    sgn_fm_config_default((&config));
    config.output_rate_hz = FM_RATE;
    if ((sgn_fm_init((&fm), (&config)) != SGN_OK)) {
        out(api, "FM init failed\n");
        *ok = 0;
        return 0;
    }
    sgn_fm_note_on((&fm), 0, 60, 110);
    sgn_fm_note_on((&fm), 1, 64, 100);
    sgn_fm_note_on((&fm), 2, 67, 90);

    const uint64_t t0 = api->us();
    uint32_t frames = 0;
    while ((frames < FM_MAX_FRAMES)) {
        unsigned n = ((FM_MAX_FRAMES - frames));
        if ((n > 128u))
            n = 128u;
        sgn_fm_generate_mono((&fm), tmp, n);
        memcpy((fm_mono + frames), tmp, ((size_t)n * sizeof(int16_t)));
        frames += n;
    }
    const uint64_t t1 = api->us();
    out_result(api, "FM generate", frames, FM_RATE, (t1 - t0));
    *ok = 1;
    return frames;
}

static void wait_play(const sgx_api_t *api, unsigned ch, uint32_t timeout_ms) {
    const uint32_t start = api->ms();
    while (api->pcm_playing(ch)) {
        if (api->stop_requested())
            break;
        if (((api->ms() - start) > timeout_ms)) {
            out(api, "play wait timeout\n");
            break;
        }
        api->sleep_us(10000);
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;

    out(api, "AUDIOTEST (sgnano-audio P3)\n");
    out(api, "PCM: one stream on the last port (prototype)\n");

    int ogg_ok = 0, mp3_ok = 0, fm_ok = 0;
    uint32_t ogg_frames = decode_ogg(api, (&ogg_ok));
    uint32_t mp3_frames = decode_mp3(api, (&mp3_ok));
    uint32_t fm_frames = generate_fm(api, (&fm_ok));

    if ((!api->pcm_open(44100, 2))) {
        out(api, "pcm_open failed\n");
    } else {
        if ((ogg_ok && (ogg_frames > 0))) {
            out(api, "play OGG...\n");
            api->pcm_play(0, ogg_l, ogg_frames, SGX_PCM_S16, 44100, 255, 0);
            api->pcm_play(1, ogg_r, ogg_frames, SGX_PCM_S16, 44100, 0, 255);
            wait_play(api, 0, 4000);
            wait_play(api, 1, 4000);
            api->pcm_stop(0);
            api->pcm_stop(1);
            out(api, "OGG done\n");
        }
        if ((mp3_ok && (mp3_frames > 0))) {
            out(api, "play MP3...\n");
            api->pcm_play(0, mp3_mono, mp3_frames, SGX_PCM_S16, 32000, 128,
                          128);
            wait_play(api, 0, 8000);
            api->pcm_stop(0);
            out(api, "MP3 done\n");
        }
        if ((fm_ok && (fm_frames > 0))) {
            out(api, "play FM...\n");
            api->pcm_play(0, fm_mono, fm_frames, SGX_PCM_S16, FM_RATE, 128,
                          128);
            wait_play(api, 0, 4000);
            api->pcm_stop(0);
            out(api, "FM done\n");
        }
        api->pcm_close();
    }

    out(api, "done (any key)\n");
    api->key(true);
    return 0;
}
