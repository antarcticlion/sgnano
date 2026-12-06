// PDF の芯（apps/pdfview/pdf_*.c）を PC で走らせ、ページを PPM に描く試し（2026-12-05）。
// 使い方: pdftest file.pdf page(0..) scale out.ppm
#include "pdf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

typedef struct {
    FILE *fp;
} hio_t;
static bool h_read(void *u, uint32_t off, void *dst, uint32_t n) {
    hio_t *h = u;
    if (fseek(h->fp, (long)off, SEEK_SET))
        return false;
    return fread(dst, 1, n, h->fp) == n;
}
static pdf_doc_t d;
static bool h_inflate(const uint8_t *src, uint32_t n, uint8_t **out, uint32_t *outn) {
    // 実機（pdfview.c の fw_inflate1）と同じ見込み
    uint32_t cap = d.inflate_hint ? d.inflate_hint + 1024u : n * 12u + 65536u, len = 0;
    uint8_t *o = malloc(cap);
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit(&z) != Z_OK)
        return false;
    z.next_in = (Bytef *)src;
    z.avail_in = n;
    for (;;) {
        if (len == cap) {
            cap *= 2;
            o = realloc(o, cap);
        }
        z.next_out = o + len;
        z.avail_out = cap - len;
        int r = inflate(&z, Z_NO_FLUSH);
        len = cap - z.avail_out;
        if (r == Z_STREAM_END)
            break;
        if (r != Z_OK && r != Z_BUF_ERROR) {
            break;
        }
        if (r == Z_BUF_ERROR && z.avail_in == 0)
            break;
    }
    inflateEnd(&z);
    *out = o;
    *outn = len;
    return len > 0;
}

#ifdef PDF_MEMTEST // 実機のヒープの量を測る（頁の絵は実機ではヒープの外なので数えない）
void *__real_malloc(size_t n);
#define PX_ALLOC(n) __real_malloc(n)
#else
#define PX_ALLOC(n) malloc(n)
#endif

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "pdftest file.pdf page scale out.ppm\n");
        return 2;
    }
    hio_t h = {fopen(argv[1], "rb")};
    if (!h.fp)
        return 1;
    fseek(h.fp, 0, SEEK_END);
    pdf_io_t io = {h_read, &h, (uint32_t)ftell(h.fp)};
    if (!pdf_open(&d, &io, h_inflate)) {
        fprintf(stderr, "open failed: %s\n", d.why ? d.why : "?");
        return 1;
    }
    int page = atoi(argv[2]);
    float scale = (float)atof(argv[3]);
    float pw, ph;
    pdf_page_size(&d, (uint32_t)page, &pw, &ph);
    fprintf(stderr, "pages=%u size=%.1fx%.1f\n", d.npages, pw, ph);
    pdf_ras_t r;
    pdf_dev_t dev;
    const int W = (int)(pw * scale + .5f), H = (int)(ph * scale + .5f);
    uint16_t *px = PX_ALLOC((size_t)W * H * 2);
    for (int i = 0; i < W * H; i++)
        px[i] = 0x7FFF;
    pdf_ras_init(&r, &dev, px, W, H, W);
    // PDF_PRE=頁: 実機のように先に別の頁を描く（フォントの置き場が残る）
    if (getenv("PDF_PRE"))
        pdf_render(&d, (uint32_t)atoi(getenv("PDF_PRE")), &dev, scale, 0, 0);
    bool ok = pdf_render(&d, (uint32_t)page, &dev, scale, 0, 0);
    fprintf(stderr, "render %s\n", ok ? "ok" : "failed");
    FILE *o = fopen(argv[4], "wb");
    fprintf(o, "P6\n%d %d\n255\n", r.w, r.h);
    for (int i = 0; i < r.w * r.h; i++) {
        uint16_t p = px[i];
        uint8_t c[3] = {(uint8_t)((p & 31) * 255 / 31), (uint8_t)(((p >> 5) & 31) * 255 / 31), (uint8_t)(((p >> 10) & 31) * 255 / 31)};
        fwrite(c, 1, 3, o);
    }
    fclose(o);
    pdf_ras_free(&r);
    pdf_close(&d);
    return 0;
}
