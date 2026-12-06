// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// P0 stub. minimp3 + stb_vorbis + WAV will be added in P2.

#include "sgn_codec.h"

#include <string.h>

void sgn_codec_config_default(sgn_codec_config_t *config) {
    if ((config == NULL))
        return;
    memset(config, 0, sizeof(*config));
    config->output_rate_hz = 0;
}

sgn_codec_format_t sgn_codec_probe(const void *data, uint32_t size) {
    if (((data == NULL) || (size < 4u)))
        return SGN_CODEC_FORMAT_UNKNOWN;

    const uint8_t *p = (const uint8_t *)data;

    if (((size >= 4u) && (memcmp(p, "OggS", 4) == 0)))
        return SGN_CODEC_FORMAT_OGG;
    if ((((size >= 12u) && (memcmp(p, "RIFF", 4) == 0)) &&
         (memcmp((p + 8), "WAVE", 4) == 0)))
        return SGN_CODEC_FORMAT_WAV;
    if (((size >= 4u) && (memcmp(p, "fLaC", 4) == 0)))
        return SGN_CODEC_FORMAT_FLAC;
    if (((size >= 3u) && (memcmp(p, "ID3", 3) == 0)))
        return SGN_CODEC_FORMAT_MP3;
    if ((((size >= 2u) && (p[0] == 0xFFu)) && ((p[1] & 0xE0u) == 0xE0u)))
        return SGN_CODEC_FORMAT_MP3;

    return SGN_CODEC_FORMAT_UNKNOWN;
}

int sgn_codec_open_memory(sgn_codec_t *codec, const void *data, uint32_t size,
                          const sgn_codec_config_t *config) {
    (void)config;
    if ((((codec == NULL) || (data == NULL)) || (size == 0u)))
        return SGN_EINVAL;
    if ((sgn_codec_probe(data, size) == SGN_CODEC_FORMAT_UNKNOWN))
        return SGN_EINVAL;
    return SGN_EUNSUP;
}

int sgn_codec_open_read(sgn_codec_t *codec, sgn_read_fn read, void *user,
                        uint64_t size, const sgn_codec_config_t *config) {
    (void)user;
    (void)size;
    (void)config;
    if (((codec == NULL) || (read == NULL)))
        return SGN_EINVAL;
    return SGN_EUNSUP;
}

int sgn_codec_info(const sgn_codec_t *codec, sgn_codec_info_t *info) {
    if (((codec == NULL) || (info == NULL)))
        return SGN_EINVAL;
    return SGN_ESTATE;
}

int sgn_codec_decode(sgn_codec_t *codec, int16_t *stereo, uint32_t frames) {
    if ((((codec == NULL) || (stereo == NULL)) || (frames == 0u)))
        return SGN_EINVAL;
    return SGN_ESTATE;
}

int sgn_codec_seek(sgn_codec_t *codec, uint64_t frame) {
    (void)frame;
    if ((codec == NULL))
        return SGN_EINVAL;
    return SGN_EUNSUP;
}

void sgn_codec_close(sgn_codec_t *codec) {
    (void)codec;
}
