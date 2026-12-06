// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#define _POSIX_C_SOURCE 200809L

#include "sgn_codec.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static sgn_codec_t codec;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, (&ts));
    return (((double)ts.tv_sec + ((double)ts.tv_nsec * 1e-9)));
}

static uint8_t *read_file(const char *name, uint32_t *size) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", SGN_TEST_DATA_DIR, name);
    FILE *fp = fopen(path, "rb");
    if ((!fp)) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(1);
    }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)n);
    if (((!data) || (fread(data, 1, (size_t)n, fp) != (size_t)n))) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(1);
    }
    fclose(fp);
    *size = (uint32_t)n;
    return data;
}

static void bench(const char *name, const uint8_t *data, uint32_t size) {
    if ((sgn_codec_open_memory((&codec), data, size, NULL) != SGN_OK)) {
        fprintf(stderr, "%s: open failed\n", name);
        return;
    }
    sgn_codec_info_t info;
    if ((sgn_codec_info((&codec), (&info)) != SGN_OK)) {
        fprintf(stderr, "%s: info failed\n", name);
        sgn_codec_close((&codec));
        return;
    }

    int16_t buf[1024 * 2];
    volatile int64_t sum = 0;
    uint32_t frames = 0;
    const double t0 = now_sec();
    for (;;) {
        int n = sgn_codec_decode((&codec), buf, 1024);
        if ((n <= 0))
            break;
        for (int i = 0; (i < (n * 2)); (i++))
            sum += buf[i];
        frames += (uint32_t)n;
    }
    const double elapsed = ((now_sec() - t0));
    const double audio =
        ((info.sample_rate ? ((double)frames / info.sample_rate) : 0.0));
    sgn_codec_close((&codec));

    printf(
        "%s: frames=%u rate=%u ch=%u audio=%.3f s elapsed=%.6f s realtime=%.1fx ns/frame=%.1f sum=%lld\n",
        name, frames, info.sample_rate, info.channels, audio, elapsed,
        ((elapsed > 0.0) ? (audio / elapsed) : 0.0),
        (frames ? ((elapsed * 1e9) / frames) : 0.0), (long long)sum);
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

static void bench_stream(const char *name, const uint8_t *data, uint32_t size,
                         uint32_t chunk) {
    reader_t reader = {data, size, 0, chunk};
    if ((sgn_codec_open_read((&codec), reader_read, (&reader), size, NULL) !=
         SGN_OK)) {
        fprintf(stderr, "%s stream: open failed\n", name);
        return;
    }
    sgn_codec_info_t info;
    if ((sgn_codec_info((&codec), (&info)) != SGN_OK)) {
        fprintf(stderr, "%s stream: info failed\n", name);
        sgn_codec_close((&codec));
        return;
    }

    int16_t buf[1024 * 2];
    volatile int64_t sum = 0;
    uint32_t frames = 0;
    const double t0 = now_sec();
    for (;;) {
        int n = sgn_codec_decode((&codec), buf, 1024);
        if ((n <= 0))
            break;
        for (int i = 0; (i < (n * 2)); (i++))
            sum += buf[i];
        frames += (uint32_t)n;
    }
    const double elapsed = ((now_sec() - t0));
    const double audio =
        ((info.sample_rate ? ((double)frames / info.sample_rate) : 0.0));
    sgn_codec_close((&codec));

    printf(
        "%s stream: frames=%u rate=%u ch=%u audio=%.3f s elapsed=%.6f s realtime=%.1fx sum=%lld\n",
        name, frames, info.sample_rate, info.channels, audio, elapsed,
        ((elapsed > 0.0) ? (audio / elapsed) : 0.0), (long long)sum);
}

int main(void) {
    uint32_t mp3_size, ogg_size, wav_size;
    uint8_t *mp3 = read_file("l3-he_32khz.mp3", (&mp3_size));
    uint8_t *ogg = read_file("test_sine.ogg", (&ogg_size));
    uint8_t *wav = read_file("test_sine.wav", (&wav_size));

    bench("MP3", mp3, mp3_size);
    bench("OGG", ogg, ogg_size);
    bench("WAV", wav, wav_size);
    bench_stream("MP3", mp3, mp3_size, 4096u);
    bench_stream("OGG", ogg, ogg_size, 4096u);

    free(mp3);
    free(ogg);
    free(wav);
    return 0;
}
