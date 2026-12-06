// smf2vgm（apps/smf2vgm の C 版）をホストで走らせる（2026-11-14、scripts/test_smf2vgm_c.py が Python 版と比べる）。
//   s2vhost in.mid out.vgz|out.vgm [options]   （引数は scripts/smf2vgm.py と同じ。--sf2 は要る）
// 実機と同じく、.vgz は「大きさを数えるために 1 回圧縮 -> もう一度圧縮して書く」をして、2 回の大きさが同じか確かめる
#include "s2v.h"
#include "s2v_args.h"
#include "s2v_gz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *h_open(const char *path, uint32_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *size = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    return f;
}
static int h_read(void *h, uint32_t off, void *dst, uint32_t len) {
    FILE *f = h;
    if (fseek(f, (long)off, SEEK_SET)) return -1;
    return fread(dst, 1, len, f) == len ? 0 : -1;
}
static void h_close(void *h) { fclose(h); }
static void h_msg(const char *s) { fprintf(stderr, "%s\n", s); }

static int to_file(void *ctx, const uint8_t *p, uint32_t n) { return fwrite(p, 1, n, ctx) == n ? 0 : -1; }

int main(int argc, char **argv) {
    s2v_args_t a; char err[200];
    if (s2v_parse_args(argc, argv, &a, err, sizeof err) || !a.out) { fprintf(stderr, "%s\n%s", a.help ? "" : err, s2v_usage()); return 2; }
    const s2v_plat_t pl = { h_open, h_read, h_close, h_msg, NULL };
    s2v_t *s = s2v_open(&pl, a.in, &a.o, err, sizeof err);
    if (!s) { fprintf(stderr, "error: %s\n", err); return 1; }
    FILE *f = fopen(a.out, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", a.out); s2v_close(s); return 1; }
    int r;
    uint32_t total = s2v_size(s);
    if (s2v_out_is_gz(a.out)) {
        uint32_t c1 = 0, c2 = 0;
        s2v_gz_t *g = s2v_gz_begin(NULL, NULL, a.level);       // 大きさを数える
        r = g ? s2v_emit(s, s2v_gz_write, g, err, sizeof err) : -1;
        if (g) { const int e = s2v_gz_end(g, &c1); if (!r) r = e; }
        if (!r) {
            g = s2v_gz_begin(to_file, f, a.level);
            r = g ? s2v_emit(s, s2v_gz_write, g, err, sizeof err) : -1;
            if (g) { const int e = s2v_gz_end(g, &c2); if (!r) r = e; }
            if (!r && c1 != c2) { fprintf(stderr, "error: gzip size differs between passes (%u / %u)\n", c1, c2); r = -1; }
        }
        total = c2;
    } else r = s2v_emit(s, to_file, f, err, sizeof err);
    fclose(f);
    if (r) { fprintf(stderr, "error: %s\n", err); s2v_close(s); return 1; }
    printf("%s: %s, %u samples, %.2f s, %u voices, %u steals, %u bytes\n", a.out, s2v_chip_name(s), s2v_samples(s),
           s2v_samples(s) / 44100.0, s2v_voices(s), s2v_steals(s), total);
    s2v_close(s);
    return 0;
}
