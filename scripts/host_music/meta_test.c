// ホストの試しの道具（scripts/test_music_meta.py が組んで使う）。説明は music_meta.h。
#include "audio/music/music_meta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *load(const char *path, uint32_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) || ftell(f) < 0) { fclose(f); return NULL; }
    const long n = ftell(f);
    if (fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    uint8_t *d = malloc((size_t)n ? (size_t)n : 1u);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); fclose(f); return NULL; }
    fclose(f);
    *size = (uint32_t)n;
    return d;
}

static int mem_read(void *user, uint32_t off, uint8_t *dst, uint32_t len) {
    const struct { const uint8_t *d; uint32_t n; } *m = user;
    if (off > m->n || len > m->n - off) return -1;
    memcpy(dst, m->d + off, len);
    return 0;
}

// music.c の mp3_align_frame と同じ（ニセの同期を避けるため次のフレームも見る）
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

static void print_meta(const music_mp3_meta_t *m, uint32_t len_ms, bool exact) {
    printf("rate=%lu channels=%lu frame_samples=%lu frame_bytes=%lu bitrate=%lu\n",
           (unsigned long)m->sample_rate, (unsigned long)m->channels,
           (unsigned long)m->frame_samples, (unsigned long)m->frame_bytes,
           (unsigned long)m->bitrate_kbps);
    printf("audio_start=%lu audio_end=%lu scan_frames=%lu scan_bytes=%lu vbr=%d complete=%d\n",
           (unsigned long)m->audio_start, (unsigned long)m->audio_end,
           (unsigned long)m->scan_frames, (unsigned long)m->scan_bytes,
           m->vbr ? 1 : 0, m->complete ? 1 : 0);
    printf("xing_frames=%lu xing_bytes=%lu has_toc=%d\n",
           (unsigned long)m->xing_frames, (unsigned long)m->xing_bytes, m->has_toc ? 1 : 0);
    printf("len_ms=%lu exact=%d\n", (unsigned long)len_ms, exact ? 1 : 0);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    uint32_t size = 0;
    uint8_t *d = load(argv[2], &size);
    if (!d) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }

    if (!strcmp(argv[1], "mp3") || !strcmp(argv[1], "mp3full")) {
        const uint32_t head = !strcmp(argv[1], "mp3") && size > 256u * 1024u ? 256u * 1024u : size;
        music_mp3_meta_t m;
        if (!music_mp3_meta_scan(d, head, size, &m)) { fprintf(stderr, "no MP3 frame\n"); return 1; }
        bool exact = false;
        const uint32_t ms = music_mp3_length_ms(&m, size, &exact);
        print_meta(&m, ms, exact);
    } else if (!strcmp(argv[1], "seek")) {
        if (argc < 4) return 2;
        const uint32_t head = size > 256u * 1024u ? 256u * 1024u : size;
        music_mp3_meta_t m;
        if (!music_mp3_meta_scan(d, head, size, &m)) { fprintf(stderr, "no MP3 frame\n"); return 1; }
        uint64_t frame_at = 0;
        const uint32_t off = music_mp3_seek_offset(&m, size, (uint32_t)strtoul(argv[3], NULL, 0), &frame_at);
        const uint32_t aligned = off > m.audio_start ? align_frame(d, size, off) : m.audio_start;
        bool header = false;
        uint32_t fb = 0, fs = 0, rate = 0, br = 0, ch = 0;
        if (aligned != UINT32_MAX)
            header = music_mp3_parse_header(d + aligned, &fb, &fs, &rate, &br, &ch);
        printf("offset=%lu frame_at=%llu aligned=%ld header=%d\n",
               (unsigned long)off, (unsigned long long)frame_at,
               aligned == UINT32_MAX ? -1L : (long)aligned, header ? 1 : 0);
    } else if (!strcmp(argv[1], "ogg")) {
        uint8_t *tail = malloc(128u * 1024u);
        uint64_t samples = 0;
        const struct { const uint8_t *d; uint32_t n; } src = { d, size };
        const bool ok = tail && music_ogg_length(mem_read, (void *)&src, size, tail, 128u * 1024u, &samples);
        if (!ok) { fprintf(stderr, "no OGG page\n"); free(tail); free(d); return 1; }
        printf("samples=%llu ms=%llu\n", (unsigned long long)samples,
               (unsigned long long)(samples * 1000u / 44100u));
        free(tail);
    } else {
        fprintf(stderr, "unknown command\n");
        free(d);
        return 2;
    }
    free(d);
    return 0;
}
