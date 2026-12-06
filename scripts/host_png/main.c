// png.c をホストで動かす: PNG を読み、解読した RGB888 を標準出力へ書く（失敗なら理由を標準エラーへ、終了コード 1）
#include "../../src/image/png.c"
#include <stdio.h>
#include <stdlib.h>

static uint32_t rows_seen;
static void on_row(uint32_t y, const uint8_t *rgb, void *user) {
    const png_info_t *i = user;
    if (y != rows_seen) { fprintf(stderr, "row order: got %u, want %u\n", y, rows_seen); exit(2); }
    rows_seen++;
    fwrite(rgb, 1, i->width * 3u, stdout);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    static uint8_t data[8 << 20];
    const size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    png_info_t info;
    const char *e = png_info(data, (uint32_t)n, &info);
    if (e) { fprintf(stderr, "%s\n", e); return 1; }
    const uint32_t wb = png_work_bytes(&info);
    uint8_t *work = malloc(wb);
    e = png_decode(data, (uint32_t)n, work, wb, on_row, &info);
    if (e) { fprintf(stderr, "%s\n", e); return 1; }
    if (rows_seen != info.height) { fprintf(stderr, "rows %u of %u\n", rows_seen, info.height); return 1; }
    return 0;
}
