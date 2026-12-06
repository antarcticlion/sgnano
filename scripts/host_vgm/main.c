// VGM の再生エンジン（src/audio/music/vgm_engine.c）をホストで走らせる（2026-11-07、scripts/test_vgm.py）。
//   vgmhost <曲.vgm|.vgz> [出力.wav] [最大秒]
// 最後まで（ループは 1 回）作り、チップ・長さ・RMS・ピーク・作るのにかかった時間（曲の時間に対する倍率）を出す
#include "vgm_engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void *a(uint32_t n) { return malloc(n); }
static void f(void *p) { free(p); }
// VGM_PAGED=1（2026-11-16）: 書き出しの「ページで引く形」（vgm_open_src）で鳴らす。キャッシュは 64KB と小さくして入れ替えを起こす
static uint8_t *pg_data; static uint32_t pg_len;
static int pg_read(void *u, uint32_t off, uint8_t *dst, uint32_t n) { (void)u; if (off + n > pg_len) return -1; memcpy(dst, pg_data + off, n); return 0; }
#include "miniz_tinfl.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: vgmhost file [out.wav] [max_s]\n"); return 2; }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)n);
    if (fread(d, 1, (size_t)n, fp) != (size_t)n) return 1;
    fclose(fp);
    const vgm_mem_t m = { a, f };
    vgm_set_mem(&m);
    const char *e;
    if (getenv("VGM_PAGED")) {
        pg_data = d; pg_len = (uint32_t)n;
        if (n >= 2 && d[0] == 0x1F && d[1] == 0x8B) {        // .vgz: 先に展開する（ファームは作業ファイルへ）
            size_t on = 0;
            uint32_t p = 10; const uint8_t flg = d[3];
            if (flg & 4u) p += 2u + (uint32_t)(d[10] | d[11] << 8);
            if (flg & 8u) { while (d[p]) p++; p++; }
            if (flg & 16u) { while (d[p]) p++; p++; }
            if (flg & 2u) p += 2u;
            pg_data = tinfl_decompress_mem_to_heap(d + p, (size_t)n - p - 8u, &on, 0);
            pg_len = (uint32_t)on;
        }
        const vgm_src_t src = { pg_len, pg_read, NULL };
        e = vgm_open_src(&src, 64u * 1024u);
    } else e = vgm_open(d, (uint32_t)n);
    if (e) { printf("ERROR %s\n", e); return 1; }
    vgm_set_loops(1);
    const vgm_info_t *in = vgm_info();
    const unsigned max_s = argc > 3 ? (unsigned)atoi(argv[3]) : 300u;
    const bool mixed = argc > 4 && !strcmp(argv[4], "mixed");   // 1 I2S 用（2026-11-10）
    FILE *wo = argc > 2 && strcmp(argv[2], "-") ? fopen(argv[2], "wb") : NULL;
    if (wo) fwrite("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x44\xac\0\0\x10\xb1\x02\0\x04\0\x10\0data\0\0\0\0", 1, 44, wo);
    static int16_t ob[VGM_MAX_OUT][4096 * 2], mixb[4096 * 2];
    int16_t *outs[VGM_MAX_OUT] = { ob[0], ob[1], ob[2], ob[3] };
    uint32_t oc[VGM_MAX_OUT];
    const unsigned nout = vgm_outputs(oc);
    uint64_t frames = 0; double sum = 0, osum[VGM_MAX_OUT] = {0}; int peak = 0, opeak[VGM_MAX_OUT] = {0};
    const clock_t t0 = clock();
    for (;;) {
        unsigned got;
        if (mixed) {
            got = vgm_render_mixed(mixb, 4096);
            if (!got) break;
            for (unsigned i = 0; i < got * 2u; i++) { const int v = mixb[i]; sum += (double)v * v; if (abs(v) > peak) peak = abs(v); }
        } else {
            got = vgm_render_multi(outs, 4096);   // チップごとの出力（WAV にはそれを混ぜたものを書く）
            if (!got) break;
            for (unsigned i = 0; i < got * 2u; i++) {
                int v = 0;
                for (unsigned k = 0; k < nout; k++) { const int x = ob[k][i]; v += x; osum[k] += (double)x * x; if (abs(x) > opeak[k]) opeak[k] = abs(x); }
                v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
                mixb[i] = (int16_t)v; sum += (double)v * v; if (abs(v) > peak) peak = abs(v);
            }
        }
        if (wo) fwrite(mixb, 4, got, wo);
        frames += got;
        if (frames > (uint64_t)max_s * VGM_OUT_RATE) break;
    }
    for (unsigned k = 0; k < nout; k++)
        printf("  out %u chip %02x rms %.0f peak %d\n", k, oc[k], frames ? sqrt(osum[k] / (double)(frames * 2u)) : 0.0, opeak[k]);
    const double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    if (wo) {
        const uint32_t db = (uint32_t)(frames * 4u), rb = db + 36u;
        fseek(wo, 4, SEEK_SET); fwrite(&rb, 4, 1, wo); fseek(wo, 40, SEEK_SET); fwrite(&db, 4, 1, wo); fclose(wo);
    }
    printf("OK ver %x chips %x unsupported %u total %u loop %u frames %llu rms %.0f peak %d speed %.1fx track \"%s\" game \"%s\"\n",
           in->version, in->chips, in->unsupported, in->total_samples, in->loop_samples, (unsigned long long)frames,
           frames ? sqrt(sum / (double)(frames * 2u)) : 0.0, peak, secs > 0 ? (double)frames / VGM_OUT_RATE / secs : 0.0, in->track, in->game);
    vgm_close();
    free(d);
    return 0;
}
