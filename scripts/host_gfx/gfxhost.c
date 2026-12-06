// gfx のホスト試験の実行器（2026-11-13）。gfxhost <場面> <形式 0|1|2> <出力> を走らせ、面の画素を書き出す。
// 出力: "GFX w h fmt\n" のあとに w*h 個の uint16（リトルエンディアン。CLUT は色の番号）。
#include "gfx/gfx.h"
#include "gfx/gfx_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 160
#define H 120

static uint16_t pal[256];
static const char *arg_file;

static void host_fallback(gfx_ttf_t *self, void *ctx) {
    gfx_ttf_set_fallback(self, (gfx_ttf_t *)ctx);
}
static uint8_t *read_file(const char *path, uint32_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); const long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)sz);
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); b = NULL; }
    fclose(f);
    *n = (uint32_t)sz;
    return b;
}

static void ivs_count_cb(void *u, uint32_t base, uint32_t vs, unsigned glyph) {
    (void)base; (void)vs; (void)glyph;
    (*((unsigned *)u))++;
}

typedef struct { FILE *f; unsigned long long bytes; } fontfile_t;
static bool fontfile_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    fontfile_t *r = ctx;
    if (fseek(r->f, off, SEEK_SET)) return false;
    if (fread(dst, 1, len, r->f) != len) return false;
    r->bytes += len;
    return true;
}
static gfx_ttf_t *open_paged_face(const char *path, fontfile_t *r,
                                  unsigned face) {
    r->f = fopen(path, "rb"); r->bytes = 0;
    if (!r->f) return NULL;
    if (fseek(r->f, 0, SEEK_END)) { fclose(r->f); r->f = NULL; return NULL; }
    const long sz = ftell(r->f);
    if (sz <= 0) { fclose(r->f); r->f = NULL; return NULL; }
    gfx_ttf_t *t = gfx_ttf_new_paged_face(fontfile_read, r, (uint32_t)sz, face);
    return t;
}
static gfx_ttf_t *open_paged(const char *path, fontfile_t *r) {
    return open_paged_face(path, r, 0);
}

static void scene(const char *name, gfx_dc_t *dc) {
    const uint32_t white = gfx_fmt_mask(&dc->s) == 0x7FFFu ? 0x7FFFu : 1u;
    if (!strcmp(name, "rect")) {                       // 中は 2、輪郭は 1
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_rectangle(dc, 10, 20, 50, 60);
    } else if (!strcmp(name, "rect_nopen")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_NULL); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_rectangle(dc, 10, 20, 50, 60);
    } else if (!strcmp(name, "ellipse_fill")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_NULL); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_ellipse(dc, 20, 10, 140, 110);
    } else if (!strcmp(name, "ellipse")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_ellipse(dc, 20, 10, 141, 111);
    } else if (!strcmp(name, "tri_xor")) {             // 辺を共有する 2 つの三角形を XOR で: 重なりもすき間も無ければ正方形が 1 色
        gfx_set_pen(dc, 0, 1, GFX_PS_NULL); gfx_set_brush(dc, 3, GFX_BS_SOLID); gfx_set_rop2(dc, GFX_ROP2_XOR);
        const gfx_point_t a[3] = { { 10, 10 }, { 110, 10 }, { 10, 110 } }, b[3] = { { 110, 10 }, { 110, 110 }, { 10, 110 } };
        // 多角形は頂点の画素の中心を通るので、正方形 [10.5, 110.5) の画素 = 10..109 を 2 つで塗り分ける
        gfx_polygon(dc, a, 3); gfx_polygon(dc, b, 3);
    } else if (!strcmp(name, "star_nonzero") || !strcmp(name, "star_evenodd")) {
        gfx_set_pen(dc, 0, 1, GFX_PS_NULL); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_set_fill_rule(dc, name[5] == 'e' ? GFX_FILL_EVENODD : GFX_FILL_NONZERO);
        const gfx_point_t s[5] = { { 80, 5 }, { 108, 100 }, { 30, 40 }, { 130, 40 }, { 52, 100 } };
        gfx_polygon(dc, s, 5);
    } else if (!strcmp(name, "line")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_line(dc, 5, 7, 125, 50);
    } else if (!strcmp(name, "square_xor")) {          // 閉じた折れ線を XOR で: 角の画素も 1 回
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_rop2(dc, GFX_ROP2_XOR);
        const gfx_point_t q[5] = { { 10, 10 }, { 60, 10 }, { 60, 40 }, { 10, 40 }, { 10, 10 } };
        gfx_polyline(dc, q, 5);
    } else if (!strcmp(name, "wide")) {                // 幅 9 の横線（平らな端）
        gfx_set_pen(dc, 1, 9, GFX_PS_SOLID); gfx_set_pen_ext(dc, GFX_CAP_FLAT, GFX_JOIN_MITER);
        gfx_line(dc, 20, 60, 140, 60);
    } else if (!strcmp(name, "wide_xor")) {            // 幅 7 の折れ線を XOR で: つなぎ目が重なっても 1 回
        gfx_set_pen(dc, 1, 7, GFX_PS_SOLID); gfx_set_rop2(dc, GFX_ROP2_XOR);
        const gfx_point_t q[4] = { { 20, 20 }, { 120, 30 }, { 40, 100 }, { 140, 100 } };
        gfx_polyline(dc, q, 4);
    } else if (!strcmp(name, "aa")) {
        gfx_set_aa(dc, true); gfx_set_pen(dc, 0, 1, GFX_PS_NULL); gfx_set_brush(dc, white, GFX_BS_SOLID);
        gfx_ellipse(dc, 20, 10, 140, 110);
    } else if (!strcmp(name, "clip")) {
        gfx_set_clip(dc, 40, 30, 100, 80);
        gfx_set_pen(dc, 1, 3, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_ellipse(dc, 0, 0, 160, 120); gfx_line(dc, 0, 0, 159, 119);
    } else if (!strcmp(name, "path_matrix")) {         // 単位の正方形 (0,0)-(1,1) を 40 倍して (20, 30) へ
        gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_set_matrix(dc, 40 << 16, 0, 0, 40 << 16, 20 << 8, 30 << 8);
        gfx_path_begin(dc);
        gfx_path_move_to(dc, 0, 0); gfx_path_line_to(dc, 256, 0); gfx_path_line_to(dc, 256, 256); gfx_path_line_to(dc, 0, 256);
        gfx_path_close(dc);
        gfx_path_fill(dc);
    } else if (!strcmp(name, "bezier")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID);
        const gfx_point_t b[4] = { { 10, 100 }, { 40, 0 }, { 120, 0 }, { 150, 100 } };
        gfx_poly_bezier(dc, b, 4);
    } else if (!strcmp(name, "quad_glyph")) {          // TrueType の形: 2 次ベジェの輪と穴（even-odd でなくても向きで穴）
        gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_path_begin(dc);
        gfx_path_move_to(dc, 80 << 8, 10 << 8);
        gfx_path_quad_to(dc, 150 << 8, 10 << 8, 150 << 8, 60 << 8); gfx_path_quad_to(dc, 150 << 8, 110 << 8, 80 << 8, 110 << 8);
        gfx_path_quad_to(dc, 10 << 8, 110 << 8, 10 << 8, 60 << 8);  gfx_path_quad_to(dc, 10 << 8, 10 << 8, 80 << 8, 10 << 8);
        gfx_path_close(dc);
        gfx_path_move_to(dc, 80 << 8, 40 << 8);              // 穴（逆向き）
        gfx_path_quad_to(dc, 60 << 8, 40 << 8, 60 << 8, 60 << 8); gfx_path_quad_to(dc, 60 << 8, 80 << 8, 80 << 8, 80 << 8);
        gfx_path_quad_to(dc, 100 << 8, 80 << 8, 100 << 8, 60 << 8); gfx_path_quad_to(dc, 100 << 8, 40 << 8, 80 << 8, 40 << 8);
        gfx_path_close(dc);
        gfx_path_fill(dc);
    } else if (!strcmp(name, "pie")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_pie(dc, 20, 10, 140, 110, 140, 60, 80, 10);   // 右（0 度）から上（90 度）まで: 右上の 4 分の 1
    } else if (!strcmp(name, "chord")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_chord(dc, 20, 10, 140, 110, 140, 60, 20, 60);   // 上半分
    } else if (!strcmp(name, "roundrect")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID); gfx_set_brush(dc, 2, GFX_BS_SOLID);
        gfx_round_rect(dc, 10, 10, 150, 110, 40, 30);
    } else if (!strcmp(name, "hatch")) {
        gfx_set_pen(dc, 0, 1, GFX_PS_NULL); gfx_set_brush(dc, 1, GFX_BS_CROSS); gfx_set_bk(dc, GFX_BK_OPAQUE, 2);
        gfx_rectangle(dc, 0, 0, 64, 64);
    } else if (!strcmp(name, "dash")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_DASH); gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_line(dc, 0, 5, 159, 5);
    } else if (!strcmp(name, "arc")) {
        gfx_set_pen(dc, 1, 1, GFX_PS_SOLID);
        gfx_arc(dc, 20, 10, 141, 111, 141, 60, 20, 60);   // 上半分の弧
    } else if (!strcmp(name, "blt")) {                 // 16x16 の模様を写す・2 倍に・左右を裏返す・透明色
        gfx_image_t *im = gfx_image_new(16, 16, dc->s.fmt);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
            uint8_t *row = im->s.base + y * im->s.stride;
            const uint32_t v = (uint32_t)((x + y) & 7);
            if (im->s.fmt == GFX_FMT_RGB555) ((uint16_t *)(void *)row)[x] = (uint16_t)v;
            else if (im->s.fmt == GFX_FMT_CLUT8) row[x] = (uint8_t)v;
            else row[x >> 1] = (uint8_t)((x & 1) ? ((row[x >> 1] & 0xF0) | v) : ((row[x >> 1] & 0x0F) | (v << 4)));
        }
        im->s.palette = dc->s.palette; im->s.palette_n = dc->s.palette_n;   // 同じパレット = 番号のまま
        gfx_bitblt(dc, 10, 10, 16, 16, &im->s, 0, 0, GFX_SRCCOPY, -1);
        gfx_stretch_blt(dc, 40, 10, 32, 32, &im->s, 0, 0, 16, 16, GFX_SRCCOPY, -1);
        gfx_stretch_blt(dc, 100, 10, -16, 16, &im->s, 0, 0, 16, 16, GFX_SRCCOPY, -1);   // 左右を裏返す: [84, 100)
        gfx_fill_rect(dc, 10, 60, 26, 76, 9);
        gfx_bitblt(dc, 10, 60, 16, 16, &im->s, 0, 0, GFX_SRCCOPY, 0);   // 0 は透明
        gfx_image_free(im);
    } else if (!strcmp(name, "image")) {               // ファイルを読んで (0, 0) へ
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        const char *why = NULL;
        gfx_image_t *im = d ? gfx_image_decode(d, n, dc->s.fmt == GFX_FMT_RGB555 ? GFX_FMT_RGB555 : GFX_FMT_CLUT8, &dc->s, &why) : NULL;
        if (!im) { fprintf(stderr, "decode failed: %s\n", why ? why : "?"); exit(3); }
        printf("IMAGE %d %d alpha %d\n", im->s.w, im->s.h, im->alpha ? 1 : 0);
        gfx_fill_rect(dc, 0, 0, W, H, gfx_rgb(&dc->s, 0, 0, 31));   // 青の上に（α を混ぜる）
        gfx_bitblt(dc, 0, 0, im->s.w, im->s.h, &im->s, 0, 0, GFX_SRCCOPY, -1);
        gfx_image_free(im); free(d);
    } else if (!strcmp(name, "image_raw")) {           // 向きを直さずに読む（EXIF の試し）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        const char *why = NULL;
        gfx_image_t *im = d ? gfx_image_decode(d, n, GFX_FMT_RGB555 | GFX_LOAD_NO_ORIENT, &dc->s, &why) : NULL;
        if (!im) { fprintf(stderr, "decode failed: %s\n", why ? why : "?"); exit(3); }
        printf("IMAGE %d %d alpha %d\n", im->s.w, im->s.h, im->alpha ? 1 : 0);
        gfx_bitblt(dc, 0, 0, im->s.w, im->s.h, &im->s, 0, 0, GFX_SRCCOPY, -1);
        gfx_image_free(im); free(d);
    } else if (!strcmp(name, "exif")) {                // EXIF の値を出す
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_exif_t e;
        const bool ok = d && gfx_exif_parse(d, n, &e);
        printf("EXIF %d orient %u make [%s] model [%s] sw [%s] dt [%s] dto [%s] exp %u/%u f %u/%u iso %u focal %u/%u "
               "flash %u size %d %d gps %d %d %d alt %d\n",
               ok, e.orientation, e.make, e.model, e.software, e.datetime, e.datetime_original, (unsigned)e.exposure_num,
               (unsigned)e.exposure_den, (unsigned)e.fnumber_num, (unsigned)e.fnumber_den, (unsigned)e.iso,
               (unsigned)e.focal_num, (unsigned)e.focal_den, e.flash, (int)e.width, (int)e.height, e.has_gps,
               (int)e.latitude_e7, (int)e.longitude_e7, (int)e.altitude_cm);
        free(d);
    } else if (!strcmp(name, "save")) {                // arg = 入力|種類|品質|出力。読んで、その形式で書き出す
        char a[1024];
        snprintf(a, sizeof a, "%s", arg_file);
        char *in = strtok(a, "|"), *ks = strtok(NULL, "|"), *qs = strtok(NULL, "|"), *outp = strtok(NULL, "|");
        uint32_t n = 0;
        uint8_t *d = read_file(in, &n);
        const char *why = NULL;
        gfx_image_t *im = d ? gfx_image_decode(d, n, dc->s.fmt == GFX_FMT_RGB555 ? GFX_FMT_RGB555 : GFX_FMT_CLUT8, &dc->s, &why) : NULL;
        if (!im) { fprintf(stderr, "decode failed: %s\n", why ? why : "?"); exit(3); }
        int kind = atoi(ks);
        if (kind < 0) kind = gfx_save_kind_of(outp);
        uint32_t len = 0;
        uint8_t *o = gfx_surface_encode(&im->s, im->alpha, 0, 0, 0, 0, (unsigned)kind, atoi(qs), &len, &why);
        if (!o) { fprintf(stderr, "encode failed: %s\n", why ? why : "?"); exit(4); }
        FILE *f = fopen(outp, "wb"); fwrite(o, 1, len, f); fclose(f);
        printf("SAVED %u\n", (unsigned)len);
        gfx_free(o); gfx_image_free(im); free(d);
    } else if (!strcmp(name, "xform")) {               // arg = 入力|op|a|b|c|d。変形して (0, 0) へ
        char a[1024];
        snprintf(a, sizeof a, "%s", arg_file);
        char *in = strtok(a, "|");
        int v[5];
        for (int i = 0; i < 5; i++) { char *t = strtok(NULL, "|"); v[i] = t ? atoi(t) : 0; }
        uint32_t n = 0;
        uint8_t *d = read_file(in, &n);
        const char *why = NULL;
        gfx_image_t *im = d ? gfx_image_decode(d, n, dc->s.fmt == GFX_FMT_RGB555 ? GFX_FMT_RGB555 : GFX_FMT_CLUT8, &dc->s, &why) : NULL;
        if (!im) { fprintf(stderr, "decode failed: %s\n", why ? why : "?"); exit(3); }
        gfx_image_t *r = gfx_image_xform(&im->s, im->alpha, (unsigned)v[0], v[1], v[2], v[3], v[4]);
        if (!r) { fprintf(stderr, "xform failed\n"); exit(5); }
        printf("IMAGE %d %d alpha %d\n", r->s.w, r->s.h, r->alpha ? 1 : 0);
        gfx_fill_rect(dc, 0, 0, W, H, gfx_rgb(&dc->s, 0, 0, 31));
        gfx_bitblt(dc, 0, 0, r->s.w, r->s.h, &r->s, 0, 0, GFX_SRCCOPY, -1);
        gfx_image_free(r); gfx_image_free(im); free(d);
    } else if (!strcmp(name, "dib")) {                 // RGB888 の 4 色を描く（CLUT の先は近い色の番号）
        uint8_t px[4 * 3] = { 255, 255, 255,  0, 0, 0,  128, 128, 128,  255, 0, 0 };
        gfx_draw_dib(dc, 0, 0, 40, 10, px, GFX_DIB_RGB888, 4, 1, 12, NULL, 0, 0, 0, 4, 1, GFX_SRCCOPY);
    } else if (!strcmp(name, "text")) {                // 8x8 を高さ 16（2 倍）で "Hi" を (4, 4) に
        static gfx_font_t f;
        gfx_font_init(&f, &gfx_font_8x8, 16, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f); gfx_set_text(dc, 1, GFX_TA_LEFT | GFX_TA_TOP, 0); gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "Hi", 2);
        int32_t w = 0, h = 0; gfx_text_extent(dc, "Hi", 2, &w, &h);
        printf("EXTENT %d %d\n", w, h);
    } else if (!strcmp(name, "text_rot")) {            // 90 度（下から上へ）
        static gfx_font_t f;
        gfx_font_init(&f, &gfx_font_8x8, 8, GFX_FW_NORMAL, 0, 900);
        gfx_set_font(dc, &f); gfx_set_text(dc, 1, 0, 0); gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 50, 100, "AB", 2);
    } else if (!strcmp(name, "ttf") || !strcmp(name, "ttf_aa") ||
               !strcmp(name, "ttf_rot")) {             // TrueType（arg_file のフォント）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        const bool aa = !strcmp(name, "ttf_aa");
        const bool rot = !strcmp(name, "ttf_rot");
        gfx_ttf_init(&f, t, 32, GFX_FW_NORMAL, 0, rot ? 900 : 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, aa ? white : 1, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_aa(dc, aa);
        gfx_text_out(dc, rot ? 90 : 4, rot ? 110 : 4, "Ag", 2);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_ja")) {              // 日本語（CJK の CFF も）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 32, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 1, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "あ", (uint32_t)strlen("あ"));
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_paged") || !strcmp(name, "ttf_paged_ja")) {
        fontfile_t r;
        gfx_ttf_t *t = open_paged(arg_file, &r);
        if (!t) { fprintf(stderr, "cannot load paged font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 32, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 1, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        const char *s = (name[9] == 'j') ? "あ" : "Ag";
        gfx_text_out(dc, 4, 4, s, (uint32_t)strlen(s));
        printf("PAGED %llu\n", r.bytes);
        gfx_ttf_free(t);
        fclose(r.f);
    } else if (!strcmp(name, "aa_thin")) {              // 1 画素未満の線（普通の AA と、1 画素に持ち上げる）
        gfx_set_aa(dc, true);
        for (unsigned k = 0; (k < 2); k++) {
            const float h = (k ? 0.25f : 0.5f);
            for (unsigned m = 0; (m < 2); m++) {
                gfx_path_t *p = gfx_path_new();
                const float y = (20.0f + (k * 40.0f) + (m * 15.0f));
                gfx_path_move(p, 10.0f, y);
                gfx_path_line(p, 150.0f, y);
                gfx_path_line(p, 150.0f, (y + h));
                gfx_path_line(p, 10.0f, (y + h));
                gfx_path_close_contour(p);
                if (m)
                    gfx_fill_path_minwidth(dc, p, GFX_FILL_NONZERO, 2, 0x7FFF);
                else
                    gfx_fill_path(dc, p, GFX_FILL_NONZERO, 2, 0x7FFF);
                gfx_path_free(p);
            }
        }
    } else if (!strcmp(name, "ttf_alpha")) {        // 文字の不透明度（本体と AA の縁）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        // 背景（緑）
        gfx_set_pen(dc, 0, 0, GFX_PS_NULL);
        gfx_set_brush(dc, 0x03E0, GFX_BS_SOLID);
        gfx_rectangle(dc, 0, 0, W, H);
        gfx_set_text(dc, 0, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_text_alpha(dc, 128, 255); // 本体 50%
        gfx_text_out(dc, 4, 20, "A", 1);
        gfx_set_text_alpha(dc, 255, 64); // 縁を弱く
        gfx_text_out(dc, 60, 20, "A", 1);
        gfx_set_text_alpha(dc, 255, 255); // ふつう
        gfx_text_out(dc, 116, 20, "A", 1);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_outline")) {      // 縁取り（色と太さ）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_text_outline(dc, gfx_rgb(&dc->s, 31, 0, 0), 2); // 赤 2px
        gfx_text_out(dc, 4, 20, "A", 1);
        gfx_set_text_outline(dc, gfx_rgb(&dc->s, 0, 0, 31), 4); // 青 4px
        gfx_text_out(dc, 80, 20, "A", 1);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_shadow")) {       // 影（向き・距離・色・強さ）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        const uint32_t sc = gfx_rgb(&dc->s, 31, 0, 0);
        gfx_fill_rect(dc, 0, 0, 4, 4, sc); // 影の色の目印
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_text_shadow(dc, sc, 8, 8, 255);
        gfx_text_out(dc, 6, 6, "A", 1);
        gfx_set_text_shadow(dc, sc, 8, 8, 128);
        gfx_text_out(dc, 70, 6, "A", 1);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_texture")) {     // テクスチャ + 縁取り + 影（複合）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        const uint32_t c1 = gfx_rgb(&dc->s, 31, 0, 0),
                       c2 = gfx_rgb(&dc->s, 0, 31, 0),
                       oc = gfx_rgb(&dc->s, 0, 0, 31),
                       sc = gfx_rgb(&dc->s, 31, 31, 0);
        gfx_image_t *im = gfx_image_new(8, 8, GFX_FMT_RGB555);
        if (!im) { fprintf(stderr, "cannot make the texture\n"); exit(3); }
        for (int y = 0; (y < 8); y++)
            for (int x = 0; (x < 8); x++)
                gfx_raw_set((&im->s), x, y, (((x ^ y) & 1) ? c1 : c2));
        printf("TEX %u %u %u %u\n", c1, c2, oc, sc);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_text_texture(dc, im, 100, 0);
        gfx_set_text_outline(dc, oc, 2);
        gfx_set_text_shadow(dc, sc, 5, 5, 255);
        gfx_text_out(dc, 6, 6, "A", 1);
        gfx_image_free(im);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_texture_rotate")) { // テクスチャ + 回転（縞の向きを見る）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        const uint32_t c1 = gfx_rgb(&dc->s, 31, 0, 0),
                       c2 = gfx_rgb(&dc->s, 0, 31, 0);
        gfx_image_t *im = gfx_image_new(8, 8, GFX_FMT_RGB555);
        if (!im) { fprintf(stderr, "cannot make the texture\n"); exit(3); }
        for (int y = 0; (y < 8); y++)
            for (int x = 0; (x < 8); x++)
                gfx_raw_set((&im->s), x, y, ((x < 2) ? c1 : c2));
        printf("TEXR %u %u\n", c1, c2);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_text_texture(dc, im, 100, 0);
        gfx_set_text_rotate(dc, 0);
        gfx_text_out(dc, 6, 6, "W", 1);
        gfx_set_text_rotate(dc, 60); // 90 度
        gfx_text_out(dc, 80, 6, "W", 1);
        gfx_set_text_rotate(dc, 0);
        gfx_image_free(im);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_texture_alpha")) { // テクスチャの PNG α
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        const uint32_t c1 = gfx_rgb(&dc->s, 31, 0, 0);
        gfx_image_t *im = gfx_image_new(8, 8, GFX_FMT_RGB555);
        if (!im) { fprintf(stderr, "cannot make the texture\n"); exit(3); }
        for (int y = 0; (y < 8); y++)
            for (int x = 0; (x < 8); x++)
                gfx_raw_set((&im->s), x, y, c1);
        uint8_t *a0 = gfx_alloc(64u), *a1 = gfx_alloc(64u);
        if ((!a0) || (!a1)) { fprintf(stderr, "cannot make the alpha\n"); exit(3); }
        memset(a0, 0, 64u);
        memset(a1, 255, 64u);
        im->alpha = a0;
        im->s.alpha = a0;
        printf("TEXA %u\n", c1);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_text_texture(dc, im, 100, 0);
        gfx_text_out(dc, 6, 6, "W", 1);
        gfx_free(a0);
        im->alpha = a1;
        im->s.alpha = a1;
        gfx_text_out(dc, 80, 6, "W", 1);
        gfx_image_free(im);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_texture_png")) {  // PNG の α をテクスチャに使う
        const char *png = getenv("TEX_PNG");
        uint32_t pn = 0;
        uint8_t *pd = png ? read_file(png, &pn) : NULL;
        const char *why = NULL;
        gfx_image_t *im = pd ? gfx_image_decode(pd, pn, GFX_FMT_RGB555, NULL, &why) : NULL;
        if (!im) {
            fprintf(stderr, "cannot decode %s (%s)\n", png ? png : "?",
                    why ? why : "?");
            exit(3);
        }
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        printf("PNGALPHA %d %d %d\n", (im->s.alpha != NULL), im->s.w, im->s.h);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_text_texture(dc, im, 100, 0);
        gfx_text_out(dc, 6, 6, "W", 1);
        gfx_image_free(im);
        free(pd);
        gfx_ttf_free(t);
        free(d);
    } else if (!strcmp(name, "ttf_rotate")) {      // 8 ビットの回転（0..239）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 40, GFX_FW_NORMAL, 0, 0);
        gfx_set_aa(dc, true);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_text_rotate(dc, 0);
        gfx_text_out(dc, 10, 10, "A", 1);
        gfx_set_text_rotate(dc, 40); // 60 度
        gfx_text_out(dc, 80, 10, "A", 1);
        gfx_set_text_rotate(dc, 60); // 90 度
        gfx_text_out(dc, 10, 40, "A", 1);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_fallback")) {        // 主に無い字（PUP）を予備のフォントから
        const char *fbpath = getenv("FALLBACK_FONT");
        uint32_t n = 0, m = 0;
        uint8_t *d = read_file(arg_file, &n);
        uint8_t *f = fbpath ? read_file(fbpath, &m) : NULL;
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        gfx_ttf_t *fb = f ? gfx_ttf_new(f, m) : NULL;
        if ((!t) || (!fb)) { fprintf(stderr, "cannot load fonts\n"); exit(3); }
        // 予備は「主に無い字」を描くときに読む（遅延。2026-12-02 の口を試す）
        gfx_ttf_set_fallback_source(t, host_fallback, fb);
        static gfx_font_t fo;
        gfx_ttf_init(&fo, t, 24, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &fo);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "本", (uint32_t)strlen("本"));
        static const char pup[] = "\xF4\x80\x80\x80"; // U+100000 (GJ)
        gfx_text_out(dc, 40, 4, pup, 4);
        gfx_ttf_free(t); gfx_ttf_free(fb); free(d); free(f);
    } else if (!strcmp(name, "ttf_ni")) {              // 明朝の「日」の上の細い線
        const char *naa = getenv("NI_AA");
        gfx_set_aa(dc, ((!naa) || strcmp(naa, "0")));
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font\n"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, (int32_t)(getenv("NI_H") ? atoi(getenv("NI_H")) : 24), GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "日", (uint32_t)strlen("日"));
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_ttc_face")) {        // TTC の face 1（メモリとページ読み）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *f1 = d ? gfx_ttf_new_face(d, n, 1) : NULL;
        fontfile_t r;
        memset(&r, 0, sizeof r);
        gfx_ttf_t *p1 = arg_file ? open_paged_face(arg_file, &r, 1) : NULL;
        if ((!f1) || (!p1)) {
            fprintf(stderr, "cannot load TTC face 1\n");
            exit(3);
        }
        static gfx_font_t a, b;
        gfx_ttf_init(&a, f1, 32, GFX_FW_NORMAL, 0, 0);
        gfx_ttf_init(&b, p1, 32, GFX_FW_NORMAL, 0, 0);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_set_font(dc, &a);
        gfx_text_out(dc, 4, 4, "\xE7\x9B\xB4", 3);
        gfx_set_font(dc, &b);
        gfx_text_out(dc, 4, 60, "\xE7\x9B\xB4", 3);
        uint32_t n1 = 0, n2 = 0;
        for (int y = 0; (y < 60); y++)
            for (int x = 0; (x < 160); x++)
                if (gfx_raw_get((&dc->s), x, y))
                    n1++;
        for (int y = 60; (y < 120); y++)
            for (int x = 0; (x < 160); x++)
                if (gfx_raw_get((&dc->s), x, y))
                    n2++;
        printf("TTCFACE %u %u\n", n1, n2);
        gfx_ttf_free(f1);
        gfx_ttf_free(p1);
        if (r.f) fclose(r.f);
        free(d);
    } else if (!strcmp(name, "ttf_ivs")) {             // 異体字セレクタ（基底字と別字形）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 48, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        static const char base[] = "\xE4\xBE\xAE";                 // U+4FAE 侮
        static const char var[] = "\xE4\xBE\xAE\xEF\xB8\x80";  // U+4FAE U+FE00
        gfx_text_out(dc, 4, 4, base, (uint32_t)(sizeof base - 1u));
        gfx_text_out(dc, 4, 60, var, (uint32_t)(sizeof var - 1u));
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_ivs_paged")) {       // ページ読みのフォントで IVS
        fontfile_t r;
        gfx_ttf_t *t = open_paged(arg_file, &r);
        if (!t) { fprintf(stderr, "cannot load paged font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 48, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        static const char base[] = "\xE4\xBE\xAE";
        static const char var[] = "\xE4\xBE\xAE\xEF\xB8\x80";
        gfx_text_out(dc, 4, 4, base, (uint32_t)(sizeof base - 1u));
        gfx_text_out(dc, 4, 60, var, (uint32_t)(sizeof var - 1u));
        printf("PAGED %llu\n", r.bytes);
        gfx_ttf_free(t);
        fclose(r.f);
    } else if (!strcmp(name, "ttf_ivs_index")) {       // 索引を作って読み、cmap 14 と同じ字
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        uint32_t sz = 0;
        const uint32_t mt = getenv("IVS_MTIME") ? (uint32_t)strtoul(getenv("IVS_MTIME"), NULL, 10) : 0u;
        uint8_t *ix = gfx_ttf_ivs_build(t, n, mt, &sz);
        if (!ix) { fprintf(stderr, "cannot build the index\n"); exit(4); }
        if (!gfx_ttf_ivs_set(t, ix, sz, n, 0)) { fprintf(stderr, "cannot set the index\n"); exit(5); }
        uint32_t nb = 0, nv = 0;
        (void)gfx_ttf_ivs_stats(t, &nb, &nv);
        static const char base[] = "\xE4\xBE\xAE";
        static const char var[] = "\xE4\xBE\xAE\xEF\xB8\x80";
        unsigned cnt = 0;
        (void)gfx_ttf_ivs_list(t, 0x4FAEu, ivs_count_cb, &cnt);
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 48, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, base, (uint32_t)(sizeof base - 1u));
        gfx_text_out(dc, 4, 60, var, (uint32_t)(sizeof var - 1u));
        printf("IVSIDX %u %u %u %u\n", sz, nb, nv, cnt);
        gfx_ttf_free(t); gfx_free(ix); free(d);
    } else if (!strcmp(name, "ttf_ivs_zero")) {        // 異体字が 0 のフォントでも「0 件」の索引
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        uint32_t sz = 0;
        uint8_t *ix = gfx_ttf_ivs_build(t, n, 0, &sz);
        if (!ix) { fprintf(stderr, "cannot build the index\n"); exit(4); }
        if (!gfx_ttf_ivs_set(t, ix, sz, n, 0)) { fprintf(stderr, "cannot set the index\n"); exit(5); }
        uint32_t nb = 0, nv = 0;
        (void)gfx_ttf_ivs_stats(t, &nb, &nv);
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 32, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "Ag", 2);
        printf("IVSZERO %u %u %u\n", sz, nb, nv);
        gfx_ttf_free(t); gfx_free(ix); free(d);
    } else if (!strcmp(name, "ivs_dump")) {            // face の索引をファイルへ（実機の face 試し用）
        const char *out = getenv("IVS_OUT");
        const unsigned face = getenv("IVS_FACE") ? (unsigned)atoi(getenv("IVS_FACE")) : 0u;
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new_face(d, n, face) : NULL;
        if ((!t) || (!out)) { fprintf(stderr, "cannot load the font or no IVS_OUT\n"); exit(3); }
        uint32_t sz = 0;
        const uint32_t mt = getenv("IVS_MTIME") ? (uint32_t)strtoul(getenv("IVS_MTIME"), NULL, 10) : 0u;
        uint8_t *ix = gfx_ttf_ivs_build(t, n, mt, &sz);
        if (!ix) { fprintf(stderr, "cannot build the index\n"); exit(4); }
        FILE *f = fopen(out, "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", out); exit(5); }
        if (fwrite(ix, 1, sz, f) != sz) { fclose(f); exit(5); }
        fclose(f);
        printf("IVSDUMP %u\n", sz);
        gfx_ttf_free(t); gfx_free(ix); free(d);
    } else if (!strcmp(name, "ttf_ivs_crc")) {        // 索引の CRC（壊れた索引を断り、古い索引は通す）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        uint32_t sz = 0;
        uint8_t *ix = gfx_ttf_ivs_build(t, n, 0, &sz);
        if (!ix) { fprintf(stderr, "cannot build the index\n"); exit(4); }
        const int ok1 = gfx_ttf_ivs_set(t, ix, sz, n, 0);
        ix[sz - 1u] ^= 1u;
        const int ok2 = gfx_ttf_ivs_set(t, ix, sz, n, 0);
        ix[sz - 1u] ^= 1u;
        memcpy(ix, "SGNIVS01", 8); // 古い索引（CRC なし）
        ix[36] = 1; ix[37] = ix[38] = ix[39] = 0;
        const int ok3 = gfx_ttf_ivs_set(t, ix, sz, n, 0);
        printf("IVSCRC %d %d %d\n", ok1, ok2, ok3);
        gfx_ttf_free(t); gfx_free(ix); free(d);
    } else if (!strcmp(name, "ttf_ivs_lone")) {        // 孤立したセレクタ（折り返しで止まらない）
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 48, GFX_FW_NORMAL, 0, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 0x7FFF, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        static const char lone[] = "\xEF\xB8\x80";                    // U+FE00 だけ
        static const char tail[] = "A\xEF\xB8\x80\xEF\xB8\x80";     // A + セレクタ + 孤立
        int32_t r1[4] = { 4, 4, 80, 200 }, r2[4] = { 4, 60, 80, 200 };
        gfx_draw_text(dc, lone, (uint32_t)(sizeof lone - 1u), r1, GFX_DT_WORDBREAK);
        gfx_draw_text(dc, tail, (uint32_t)(sizeof tail - 1u), r2, GFX_DT_WORDBREAK);
        printf("LONE ok\n");
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "ttf_bold")) {            // 太字・斜体
        uint32_t n = 0;
        uint8_t *d = read_file(arg_file, &n);
        gfx_ttf_t *t = d ? gfx_ttf_new(d, n) : NULL;
        if (!t) { fprintf(stderr, "cannot load font %s\n", arg_file ? arg_file : "?"); exit(3); }
        static gfx_font_t f;
        gfx_ttf_init(&f, t, 32, GFX_FW_BOLD, GFX_FF_ITALIC, 0);
        gfx_set_font(dc, &f);
        gfx_set_text(dc, 1, GFX_TA_LEFT | GFX_TA_TOP, 0);
        gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        gfx_text_out(dc, 4, 4, "Ag", 2);
        gfx_ttf_free(t); free(d);
    } else if (!strcmp(name, "drawtext")) {            // 幅 64（8 字）で折り返し、中央揃え
        static gfx_font_t f;
        gfx_font_init(&f, &gfx_font_8x8, 8, GFX_FW_NORMAL, GFX_FF_UNDERLINE, 0);
        gfx_set_font(dc, &f); gfx_set_text(dc, 1, 0, 0); gfx_set_bk(dc, GFX_BK_TRANSPARENT, 0);
        const char *s = "one two three four five";
        int32_t r[4] = { 10, 10, 74, 110 };
        int32_t rc[4] = { 10, 10, 74, 110 };
        const int32_t hc = gfx_draw_text(dc, s, (uint32_t)strlen(s), rc, GFX_DT_WORDBREAK | GFX_DT_CENTER | GFX_DT_CALCRECT);
        const int32_t hd = gfx_draw_text(dc, s, (uint32_t)strlen(s), r, GFX_DT_WORDBREAK | GFX_DT_CENTER);
        printf("DRAWTEXT %d %d calc %d %d %d %d\n", hd, hc, rc[0], rc[1], rc[2], rc[3]);
    } else { fprintf(stderr, "unknown scene %s\n", name); exit(2); }
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: gfxhost scene fmt out\n"); return 2; }
    const unsigned fmt = (unsigned)atoi(argv[2]);
    arg_file = argc > 4 ? argv[4] : NULL;
    gfx_surface_t s;
    memset(&s, 0, sizeof s);
    s.w = W; s.h = H; s.fmt = (uint8_t)fmt;
    s.stride = fmt == GFX_FMT_RGB555 ? W * 2 : fmt == GFX_FMT_CLUT8 ? W : W / 2;
    s.base = calloc((size_t)s.stride * H, 1);
    s.r_shift = 0; s.g_shift = 5; s.b_shift = 10;
    for (unsigned i = 0; i < 256u; i++) pal[i] = (uint16_t)((i & 31u) | ((i & 31u) << 5) | ((i & 31u) << 10));
    s.palette = pal; s.palette_n = fmt == GFX_FMT_CLUT4 ? 16 : 256;
    gfx_dc_t dc;
    gfx_dc_init(&dc, &s);
    scene(argv[1], &dc);
    if (!gfx_path_ok(&dc)) fprintf(stderr, "path overflow\n");
    gfx_dc_release(&dc);
    FILE *f = fopen(argv[3], "wb");
    if (!f) return 1;
    fprintf(f, "GFX %d %d %u\n", W, H, fmt);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint16_t v;
            const uint8_t *row = s.base + y * s.stride;
            if (fmt == GFX_FMT_RGB555) v = ((const uint16_t *)(const void *)row)[x];
            else if (fmt == GFX_FMT_CLUT8) v = row[x];
            else v = (x & 1) ? (row[x >> 1] & 15u) : (row[x >> 1] >> 4);
            fwrite(&v, 2, 1, f);
        }
    fclose(f);
    free(s.base);
    return 0;
}
