// MP3 の飛び先（music_meta の TOC / CBR）でデコーダを開き直し、目標の位置の音が
// 頭からデコードした音と一致するかをホストで確かめる（scripts/test_music_seek.py）。
// music.c の do_seek と同じ順番で、位置合わせ -> 開き直し -> 捨てる、を行う。
#include "audio/music/music_meta.h"
#include "sgn_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *d; uint32_t n, pos; } reader_t;

static int reader_read(void *user, void *buf, uint32_t bytes) {
    reader_t *r = user;
    if (r->pos >= r->n) return 0;
    uint32_t n = r->n - r->pos;
    if (n > bytes) n = bytes;
    memcpy(buf, r->d + r->pos, n);
    r->pos += n;
    return (int)n;
}

static int drop(sgn_codec_t *c, uint64_t frames, int16_t *buf) {
    while (frames) {
        const unsigned n = frames > 512u ? 512u : (unsigned)frames;
        const int got = sgn_codec_decode(c, buf, n);
        if (got <= 0) return -1;
        frames -= (unsigned)got;
    }
    return 0;
}

// music.c の mp3_align_frame と同じ
static uint32_t align_frame(const uint8_t *d, uint32_t n, uint32_t pos) {
    for (; pos + 4u <= n; pos++) {
        uint32_t fb, fs, rate, br, ch;
        if (!music_mp3_parse_header(d + pos, &fb, &fs, &rate, &br, &ch)) continue;
        if ((uint64_t)pos + fb >= n) return pos;
        uint32_t fb2, fs2, rate2, br2, ch2;
        if (pos + fb + 4u <= n &&
            music_mp3_parse_header(d + pos + fb, &fb2, &fs2, &rate2, &br2, &ch2) && rate2 == rate)
            return pos;
    }
    return UINT32_MAX;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) return 2;
    uint8_t *d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);

    music_mp3_meta_t m;
    if (!music_mp3_meta_scan(d, (uint32_t)n, (uint64_t)n, &m)) return 2;
    uint64_t frame_at = 0;
    const uint32_t off = music_mp3_seek_offset(&m, (uint64_t)n, (uint32_t)strtoul(argv[2], NULL, 0), &frame_at);
    const uint32_t at = off > m.audio_start ? align_frame(d, (uint32_t)n, off) : m.audio_start;
    if (at == UINT32_MAX) { printf("aligned=-1\n"); return 1; }

    const uint64_t frame = (uint64_t)strtoul(argv[2], NULL, 0) * m.sample_rate / 1000u;
    uint64_t skip = 0;
    if (frame > frame_at + m.frame_samples) skip = frame - frame_at - m.frame_samples;

    static sgn_codec_t seeked, reference;
    reader_t r1 = { d, (uint32_t)n, at }, r2 = { d, (uint32_t)n, 0 };
    if (sgn_codec_open_read(&seeked, reader_read, &r1, 0, NULL)) return 1;
    if (sgn_codec_open_read(&reference, reader_read, &r2, 0, NULL)) return 1;

    int16_t buf[512 * 2];
    if (drop(&seeked, skip, buf)) return 1;
    // 参照は「飛び先のフレーム - 1 フレーム」から。TOC は 1% 刻みなので、そちらに合わせる。
    const uint64_t ref = frame_at + (off > m.audio_start ? m.frame_samples : 0) + skip;
    if (drop(&reference, ref, buf)) return 1;

    // MP3 のビットの貯金（bit reservoir）のぶん、最初の十数フレームは違ってよい
    for (int i = 0; i < 20; i++)
        if (sgn_codec_decode(&seeked, buf, 512) <= 0 || sgn_codec_decode(&reference, buf, 512) <= 0) return 1;

    int16_t a[512 * 2], b[512 * 2];
    const int ga = sgn_codec_decode(&seeked, a, 512);
    const int gb = sgn_codec_decode(&reference, b, 512);
    if (ga <= 0 || ga != gb) { printf("decoded a=%d b=%d\n", ga, gb); return 1; }
    int maxdiff = 0;
    for (int i = 0; i < ga * 2; i++) {
        int x = a[i] - b[i];
        if (x < 0) x = -x;
        if (x > maxdiff) maxdiff = x;
    }
    printf("at=%u off=%u frame_at=%llu skip=%llu decoded=%d maxdiff=%d\n",
           at, off, (unsigned long long)frame_at, (unsigned long long)skip, ga, maxdiff);
    free(d);
    return maxdiff == 0 ? 0 : 1;
}
