// gfx の画像: PSRAM の面と、ファイルの中身（PNG・JPEG・GIF・TIFF・WebP）の読み込み（2026-11-13。WebP と EXIF の向きは 2026-12-05）。
// PNG・JPEG・GIF は stb_image（third_party/stb、パブリックドメイン / MIT。この 3 つだけを組む）、TIFF は gfx_tiff.c。
// どれもいったん RGBA8888 にしてから、作る形式（RGB555 か、見本の面のパレットの CLUT8）へ直す。α は別の面に持つ
// （全部不透明なら持たない）。PNG は src/image/png.c ではなく stb を使う（α を残す・インターレースも読むため）。
#include "gfx/gfx_int.h"

#include <string.h>

// ---- stb_image（JPEG・GIF・PNG だけ、確保は gfx の口へ） ----
static void *stb_realloc_sized(void *p, size_t old, size_t nsz) {
    void *n = gfx_alloc((uint32_t)nsz);
    if ((n && p))
        memcpy(n, p, ((old < nsz) ? old : nsz));
    gfx_free(p);
    return n;
}
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP // 2026-12-05: 書き出した BMP を読み戻せるように
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS 8192 // 2026-12-05: 壊れた頭で巨大な画面を取りに行かない（TIFF・WebP と同じ上限）
#define STBI_MALLOC(sz) gfx_alloc((uint32_t)(sz))
#define STBI_FREE(p) gfx_free(p)
#define STBI_REALLOC_SIZED(p, oldsz, newsz) stb_realloc_sized(p, oldsz, newsz)
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#include "stb/stb_image.h" // third_party/stb（sgnano-audio の stb と取り違えないよう、フォルダから）
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

uint8_t *gfx_tiff_decode(const uint8_t *data, uint32_t size, int32_t *w,
                         int32_t *h, const char **why); // gfx_tiff.c
uint8_t *gfx_webp_decode(const uint8_t *data, uint32_t size, int32_t *w,
                         int32_t *h, const char **why); // gfx_webp.c

// ---- 画像の面 ----
gfx_image_t *gfx_image_new(int32_t w, int32_t h, unsigned fmt) {
    if ((((((w <= 0) || (h <= 0)) || (w > 8192)) || (h > 8192)) ||
         (fmt > GFX_FMT_CLUT4)))
        return NULL;
    gfx_image_t *im = gfx_alloc(sizeof *im);
    if ((!im))
        return NULL;
    memset(im, 0, sizeof *im);
    const int32_t stride =
        (((fmt == GFX_FMT_RGB555)
              ? (w * 2)
              : ((fmt == GFX_FMT_CLUT8) ? w : ((w + 1) / 2))));
    const uint32_t bytes = (((uint32_t)stride * (uint32_t)h));
    im->mem = gfx_alloc(bytes);
    if ((!im->mem)) {
        gfx_free(im);
        return NULL;
    }
    memset(im->mem, 0, bytes);
    im->s.base = im->mem;
    im->s.w = w;
    im->s.h = h;
    im->s.stride = stride;
    im->s.fmt = (uint8_t)fmt;
    im->s.r_shift = 0;
    im->s.g_shift = 5;
    im->s.b_shift = 10;
    im->s.palette = im->pal;
    im->s.palette_n = (((fmt == GFX_FMT_CLUT4) ? 16u : 256u));
    for (unsigned i = 0; (i < 256u); (i++)) {
        const unsigned g = (((i * 31u) / 255u));
        im->pal[i] = (uint16_t)((g | (g << 5)) | (g << 10));
    }
    return im;
}
void gfx_image_free(gfx_image_t *im) {
    if ((!im))
        return;
    gfx_free(im->alpha);
    gfx_free(im->mem);
    gfx_free(im);
}

const char *gfx_image_kind(const uint8_t *d, uint32_t n) {
    if (((!d) || (n < 8u)))
        return NULL;
    if (((((d[0] == 0x89) && (d[1] == 'P')) && (d[2] == 'N')) && (d[3] == 'G')))
        return "png";
    if (((d[0] == 0xFF) && (d[1] == 0xD8)))
        return "jpeg";
    if (((((d[0] == 'G') && (d[1] == 'I')) && (d[2] == 'F')) && (d[3] == '8')))
        return "gif";
    if ((((((d[0] == 'I') && (d[1] == 'I')) && (d[2] == 42)) && (d[3] == 0)) ||
         ((((d[0] == 'M') && (d[1] == 'M')) && (d[2] == 0)) && (d[3] == 42))))
        return "tiff";
    if (n >= 12u && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4))
        return "webp";
    if (n >= 26u && d[0] == 'B' && d[1] == 'M')
        return "bmp";
    return NULL;
}

// RGBA8888 から画像を作る。like は形式の見本（RGB555 の並び・CLUT8 のパレット。NULL なら RGB555 の既定の並び）
static gfx_image_t *from_rgba(const uint8_t *rgba, int32_t w, int32_t h,
                              unsigned as, const gfx_surface_t *like) {
    if ((as != GFX_FMT_CLUT8))
        as = GFX_FMT_RGB555;
    gfx_image_t *im = gfx_image_new(w, h, as);
    if ((!im))
        return NULL;
    if ((like && (like->fmt == GFX_FMT_RGB555))) {
        im->s.r_shift = like->r_shift;
        im->s.g_shift = like->g_shift;
        im->s.b_shift = like->b_shift;
    }
    if ((((as == GFX_FMT_CLUT8) && like) && like->palette)) {
        const unsigned n =
            (((like->palette_n < 256u) ? like->palette_n : 256u));
        memcpy(im->pal, like->palette, (n * 2u));
        im->s.palette_n = (uint16_t)n;
        im->s.r_shift = like->r_shift;
        im->s.g_shift = like->g_shift;
        im->s.b_shift = like->b_shift;
    }
    bool any_alpha = false;
    for (int32_t i = 0; ((i < (w * h)) && (!any_alpha)); (i++))
        any_alpha = ((rgba[((i * 4) + 3)] != 255u));
    if (any_alpha) {
        im->alpha = gfx_alloc((uint32_t)(w * h));
        if (im->alpha) {
            for (int32_t i = 0; (i < (w * h)); (i++))
                im->alpha[i] = rgba[((i * 4) + 3)];
            im->s.alpha = im->alpha;
        }
    }
    // CLUT8 へは近い色の表（32768 通り）を作って
    uint16_t *near = NULL;
    if ((as == GFX_FMT_CLUT8)) {
        near = gfx_alloc((32768u * 2u));
        if (near)
            memset(near, 0xFF, (32768u * 2u));
    }
    for (int32_t y = 0; (y < h); (y++))
        for (int32_t x = 0; (x < w); (x++)) {
            const uint8_t *p =
                ((rgba + ((((size_t)y * (size_t)w) + (size_t)x) * 4u)));
            const uint32_t rgb =
                (((((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8)) | p[2]));
            uint32_t v;
            if ((as == GFX_FMT_RGB555))
                v = gfx_from_rgb888((&im->s), rgb);
            else {
                const uint32_t k =
                    (((((rgb >> 9) & 0x7C00u) | ((rgb >> 6) & 0x03E0u)) |
                      ((rgb >> 3) & 0x001Fu)));
                if ((near && (near[k] != 0xFFFFu)))
                    v = near[k];
                else {
                    v = gfx_from_rgb888((&im->s), rgb);
                    if (near)
                        near[k] = (uint16_t)v;
                }
            }
            gfx_raw_set((&im->s), x, y, v);
        }
    gfx_free(near);
    return im;
}

gfx_image_t *gfx_image_decode(const uint8_t *data, uint32_t size, unsigned as,
                              const gfx_surface_t *like, const char **why) {
    const char *kind = gfx_image_kind(data, size);
    const bool orient = !(as & GFX_LOAD_NO_ORIENT);
    as &= 0xFFu;
    if (why)
        *why = NULL;
    if ((!kind)) {
        if (why)
            *why = "not a PNG, JPEG, GIF, TIFF, WebP or BMP file";
        return NULL;
    }
    int32_t w = 0, h = 0;
    uint8_t *rgba = NULL;
    if ((!strcmp(kind, "tiff")))
        rgba = gfx_tiff_decode(data, size, (&w), (&h), why);
    else if ((!strcmp(kind, "webp")))
        rgba = gfx_webp_decode(data, size, (&w), (&h), why);
    else {
        int iw = 0, ih = 0, comp = 0;
        rgba = stbi_load_from_memory(data, (int)size, (&iw), (&ih), (&comp), 4);
        if ((!rgba)) {
            if (why)
                *why = stbi_failure_reason();
            return NULL;
        }
        w = iw;
        h = ih;
    }
    if ((!rgba)) {
        if ((why && (!(*why))))
            *why = "cannot decode the image";
        return NULL;
    }
    // EXIF の向き（JPEG・TIFF・WebP・PNG）で直す（2026-12-05）。GIF には EXIF が無い
    if (orient && strcmp(kind, "gif")) {
        gfx_exif_t ex;
        if (gfx_exif_parse(data, size, (&ex)) && ex.orientation >= 2u && ex.orientation <= 8u)
            rgba = gfx_rgba_orient(rgba, (&w), (&h), ex.orientation);
    }
    gfx_image_t *im = from_rgba(rgba, w, h, as, like);
    gfx_free(rgba);
    if (((!im) && why))
        *why = "not enough memory for the image";
    return im;
}
