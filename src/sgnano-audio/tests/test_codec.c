// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#include "sgn_codec.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static sgn_codec_t codec;

static uint8_t *read_file(const char *name, uint32_t *size) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", SGN_TEST_DATA_DIR, name);
    FILE *fp = fopen(path, "rb");
    assert((fp != NULL));
    assert((fseek(fp, 0, SEEK_END) == 0));
    long n = ftell(fp);
    assert((n > 0));
    assert((fseek(fp, 0, SEEK_SET) == 0));
    uint8_t *data = malloc((size_t)n);
    assert((data != NULL));
    assert((fread(data, 1, (size_t)n, fp) == (size_t)n));
    fclose(fp);
    *size = (uint32_t)n;
    return data;
}

static void decode_all(const uint8_t *data, uint32_t size,
                       const sgn_codec_config_t *config,
                       sgn_codec_info_t *info_out, uint32_t *frames_out,
                       int32_t *peak_out) {
    assert((sgn_codec_open_memory((&codec), data, size, config) == SGN_OK));
    assert((sgn_codec_info((&codec), info_out) == SGN_OK));

    int16_t buf[1024 * 2];
    uint32_t total = 0;
    int32_t peak = 0;
    for (;;) {
        int n = sgn_codec_decode((&codec), buf, 1024);
        assert((n >= 0));
        if ((n == 0))
            break;
        for (int i = 0; (i < (n * 2)); (i++)) {
            int32_t v = (((buf[i] < 0) ? (-buf[i]) : buf[i]));
            if ((v > peak))
                peak = v;
        }
        total += (uint32_t)n;
    }
    *frames_out = total;
    *peak_out = peak;
    sgn_codec_close((&codec));
}

typedef struct {
    const uint8_t *data;
    uint32_t size;
    uint32_t pos;
    uint32_t chunk;
} reader_t;

static int reader_read(void *user, void *buffer, uint32_t bytes) {
    reader_t *r = (reader_t *)user;
    if ((r->pos >= r->size))
        return 0;
    uint32_t n = ((r->size - r->pos));
    if ((n > bytes))
        n = bytes;
    if (((r->chunk != 0u) && (n > r->chunk)))
        n = r->chunk;
    memcpy(buffer, (r->data + r->pos), n);
    r->pos += n;
    return (int)n;
}

static void test_stream(const char *name, const uint8_t *data, uint32_t size,
                        uint32_t chunk, sgn_codec_format_t format,
                        uint32_t rate, uint32_t expected_frames) {
    (void)name;
    reader_t reader = {data, size, 0, chunk};
    assert((sgn_codec_open_read((&codec), reader_read, (&reader), size, NULL) ==
            SGN_OK));

    sgn_codec_info_t info;
    assert((sgn_codec_info((&codec), (&info)) == SGN_OK));
    assert((info.format == format));
    assert((info.sample_rate == rate));
    assert(((info.channels == 1u) || (info.channels == 2u)));
    assert((info.frames == 0u));

    int16_t buf[1024 * 2];
    uint32_t total = 0;
    int32_t peak = 0;
    for (;;) {
        int n = sgn_codec_decode((&codec), buf, 1024);
        assert((n >= 0));
        if ((n == 0))
            break;
        for (int i = 0; (i < (n * 2)); (i++)) {
            int32_t v = (((buf[i] < 0) ? (-buf[i]) : buf[i]));
            if ((v > peak))
                peak = v;
        }
        total += (uint32_t)n;
    }
    if ((total != expected_frames))
        fprintf(stderr, "%s: streamed %u frames, expected %u\n", name, total,
                expected_frames);
    assert((total == expected_frames));
    assert((peak > 1000));
    assert((sgn_codec_seek((&codec), 0) == SGN_EUNSUP));
    sgn_codec_close((&codec));
}

static void test_probe(void) {
    static const uint8_t ogg[] = {'O', 'g', 'g', 'S', 0, 2, 0, 0};
    static const uint8_t wav[] = {'R', 'I', 'F', 'F', 0,   0,
                                  0,   0,   'W', 'A', 'V', 'E'};
    static const uint8_t id3[] = {'I', 'D', '3', 4, 0, 0, 0, 0};
    static const uint8_t mp3[] = {0xff, 0xfb, 0x90, 0x64};
    static const uint8_t unknown[] = {0x01, 0x02, 0x03, 0x04};

    assert((sgn_codec_probe(ogg, sizeof(ogg)) == SGN_CODEC_FORMAT_OGG));
    assert((sgn_codec_probe(wav, sizeof(wav)) == SGN_CODEC_FORMAT_WAV));
    assert((sgn_codec_probe(id3, sizeof(id3)) == SGN_CODEC_FORMAT_MP3));
    assert((sgn_codec_probe(mp3, sizeof(mp3)) == SGN_CODEC_FORMAT_MP3));
    assert((sgn_codec_probe(unknown, sizeof(unknown)) ==
            SGN_CODEC_FORMAT_UNKNOWN));
    assert((sgn_codec_probe(NULL, 0) == SGN_CODEC_FORMAT_UNKNOWN));
}

static void test_wav(uint8_t *data, uint32_t size) {
    sgn_codec_info_t info;
    uint32_t frames;
    int32_t peak;
    decode_all(data, size, NULL, (&info), (&frames), (&peak));

    assert((info.format == SGN_CODEC_FORMAT_WAV));
    assert((info.sample_rate == 44100u));
    assert((info.channels == 2u));
    assert((info.frames == 88200u));
    assert((frames == 88200u));
    assert(((peak > 10000) && (peak < 13000)));

    /* WAV seek. */
    assert((sgn_codec_open_memory((&codec), data, size, NULL) == SGN_OK));
    assert((sgn_codec_seek((&codec), 44100) == SGN_OK));
    int16_t buf[1000 * 2];
    int n = sgn_codec_decode((&codec), buf, 1000);
    assert((n == 1000));
    int32_t p = 0;
    for (int i = 0; (i < (n * 2)); (i++)) {
        int32_t v = (((buf[i] < 0) ? (-buf[i]) : buf[i]));
        if ((v > p))
            p = v;
    }
    assert((p > 10000));
    assert((sgn_codec_seek((&codec), 9999999) == SGN_EINVAL));
    sgn_codec_close((&codec));
}

static void test_wav_resample(uint8_t *data, uint32_t size) {
    sgn_codec_config_t config;
    sgn_codec_config_default((&config));
    config.output_rate_hz = 22050;

    sgn_codec_info_t info;
    uint32_t frames;
    int32_t peak;
    decode_all(data, size, (&config), (&info), (&frames), (&peak));
    assert((info.sample_rate == 44100u));
    assert(((frames >= 44000u) && (frames <= 44200u)));
    assert((peak > 8000));
}

static void test_ogg(uint8_t *data, uint32_t size) {
    sgn_codec_info_t info;
    uint32_t frames;
    int32_t peak;
    decode_all(data, size, NULL, (&info), (&frames), (&peak));

    assert((info.format == SGN_CODEC_FORMAT_OGG));
    assert((info.sample_rate == 44100u));
    assert((info.channels == 2u));
    assert((info.frames > 80000u));
    assert(((frames > 80000u) && (frames <= 90000u)));
    assert((peak > 8000));
}

static void test_mp3(uint8_t *data, uint32_t size) {
    sgn_codec_info_t info;
    uint32_t frames;
    int32_t peak;
    decode_all(data, size, NULL, (&info), (&frames), (&peak));

    assert((info.format == SGN_CODEC_FORMAT_MP3));
    assert((info.sample_rate == 32000u));
    assert((info.channels == 1u));
    assert((frames > 100000u));
    assert((peak > 1000));
}

// 32kHz -> 44.1kHz. リサンプラが EOF で 1〜2 フレームを返し続ける退行の検査
// （2026-11-07、mixer.sgx.c のホストテストで発見）。
static void test_mp3_resample(uint8_t *data, uint32_t size) {
    sgn_codec_config_t config;
    sgn_codec_config_default((&config));
    config.output_rate_hz = 44100;

    sgn_codec_info_t info;
    uint32_t frames;
    int32_t peak;
    decode_all(data, size, (&config), (&info), (&frames), (&peak));

    assert((info.sample_rate == 32000u));
    assert(((frames >= 238000u) && (frames <= 238200u)));
    assert((peak > 1000));
}

static void test_invalid(void) {
    static const uint8_t unknown[] = {0x01, 0x02, 0x03, 0x04};
    sgn_codec_info_t info;
    int16_t buf[8];

    assert((sgn_codec_open_memory(NULL, unknown, sizeof(unknown), NULL) ==
            SGN_EINVAL));
    assert((sgn_codec_open_memory((&codec), NULL, sizeof(unknown), NULL) ==
            SGN_EINVAL));
    assert((sgn_codec_open_memory((&codec), unknown, sizeof(unknown), NULL) ==
            SGN_EINVAL));
    assert((sgn_codec_info(NULL, (&info)) == SGN_EINVAL));
    assert((sgn_codec_info((&codec), (&info)) == SGN_EINVAL));
    assert((sgn_codec_decode((&codec), buf, 8) == SGN_ESTATE));
    assert((sgn_codec_decode((&codec), NULL, 8) == SGN_EINVAL));
    assert((sgn_codec_seek((&codec), 0) == SGN_EINVAL));
    assert((sgn_codec_open_read((&codec), NULL, NULL, 0, NULL) == SGN_EINVAL));
    sgn_codec_close((&codec));
}

int main(void) {
    test_probe();
    test_invalid();

    uint32_t wav_size, ogg_size, mp3_size;
    uint8_t *wav = read_file("test_sine.wav", (&wav_size));
    uint8_t *ogg = read_file("test_sine.ogg", (&ogg_size));
    uint8_t *mp3 = read_file("l3-he_32khz.mp3", (&mp3_size));

    test_wav(wav, wav_size);
    test_wav_resample(wav, wav_size);
    test_ogg(ogg, ogg_size);
    test_mp3(mp3, mp3_size);
    test_mp3_resample(mp3, mp3_size);

    test_stream("MP3", mp3, mp3_size, 97u, SGN_CODEC_FORMAT_MP3, 32000u,
                172800u);
    test_stream("OGG", ogg, ogg_size, 97u, SGN_CODEC_FORMAT_OGG, 44100u,
                88200u);

    free(wav);
    free(ogg);
    free(mp3);
    return 0;
}
