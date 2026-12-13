// FB のプリミティブ描画（2026-11-13、SPEC_gfx.md）。Windows の GDI に倣った線・曲線・閉じた図形・ビットマップ・文字と、
// PDF / PostScript / TrueType の土台になるパス（2 次・3 次ベジェ・変換行列・塗りの規則・アンチエイリアス）。
// C だけで書き、ホストでも組める（scripts/host_gfx/）。面の画素へ直に書く（表示の都合は呼び手が見る）。
//
// 座標: 内部は連続した座標で、画素 (i, j) は [i, i+1) x [j, j+1) を占める（中心は i + 0.5）。
//   GDI の形の関数（gfx_line・gfx_rectangle など）は整数の画素の番号を受け、画素の中心を通る形に直す。
//   パスの関数（gfx_path_*）は 24.8 の固定小数点で、変換行列を通してから面へ（PostScript と同じ）。
#ifndef SGNANO_GFX_H
#define SGNANO_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- 面 ----
enum { GFX_FMT_RGB555 = 0, GFX_FMT_CLUT8 = 1, GFX_FMT_CLUT4 = 2 };

typedef struct {
    uint8_t *base;
    int32_t w, h, stride; // stride = 1 行のバイト数
    uint8_t fmt;          // GFX_FMT_*
    const uint16_t *
        palette; // CLUT の面の色（ネイティブの 16 ビット。NULL なら近い色を探せない）
    uint16_t palette_n; // 256（CLUT8）/ 16（CLUT4）
    // RGB555 の画素の並び（ネイティブ）: 各色 5 ビットの位置。sgnano の基板は R = 0・G = 5・B = 10
    uint8_t r_shift, g_shift, b_shift;
    const uint8_t *
        alpha; // 画素ごとの不透明度（0..255、1 行 w バイト。NULL = 不透明）。画像の元に使う
} gfx_surface_t;

// ---- 描画の状態 ----
enum {
    GFX_PS_SOLID = 0,
    GFX_PS_DASH,
    GFX_PS_DOT,
    GFX_PS_DASHDOT,
    GFX_PS_DASHDOTDOT,
    GFX_PS_NULL
};
enum { GFX_CAP_ROUND = 0, GFX_CAP_SQUARE, GFX_CAP_FLAT };
enum { GFX_JOIN_ROUND = 0, GFX_JOIN_BEVEL, GFX_JOIN_MITER };
enum {
    GFX_BS_SOLID = 0,
    GFX_BS_NULL,
    GFX_BS_HORIZONTAL,
    GFX_BS_VERTICAL,
    GFX_BS_FDIAGONAL,
    GFX_BS_BDIAGONAL,
    GFX_BS_CROSS,
    GFX_BS_DIAGCROSS
};
enum { GFX_BK_TRANSPARENT = 0, GFX_BK_OPAQUE = 1 };
enum {
    GFX_ROP2_COPY = 0,
    GFX_ROP2_XOR,
    GFX_ROP2_OR,
    GFX_ROP2_AND,
    GFX_ROP2_NOT,
    GFX_ROP2_NOTCOPY
};
enum { GFX_FILL_NONZERO = 0, GFX_FILL_EVENODD = 1 };
// 文字の揃え（SetTextAlign）: 横と縦を OR する
enum {
    GFX_TA_LEFT = 0,
    GFX_TA_CENTER = 1,
    GFX_TA_RIGHT = 2,
    GFX_TA_TOP = 0,
    GFX_TA_BASELINE = 4,
    GFX_TA_BOTTOM = 8
};

typedef struct {
    int32_t x, y;
} gfx_point_t;

struct gfx_font;
typedef struct gfx_path gfx_path_t;

typedef struct {
    gfx_surface_t s;
    int32_t clip_x0, clip_y0, clip_x1, clip_y1; // [x0, x1) x [y0, y1)
    // ペン
    uint32_t pen_color;
    uint8_t pen_style, pen_cap, pen_join;
    uint16_t pen_width;
    // ブラシ
    uint32_t brush_color;
    uint8_t brush_style;
    // 背景
    uint8_t bk_mode;
    uint32_t bk_color;
    uint8_t rop2;
    uint8_t fill_rule;
    bool aa;
    // 今の位置（連続した座標）
    float cur_x, cur_y;
    // 変換行列（パスだけに効く）
    float m[6]; // a b c d e f
    // 文字
    const struct gfx_font *font;
    uint32_t text_color;
    uint8_t text_alpha;    // 文字本体の不透明度（0..255）
    uint8_t text_aa_alpha; // AA の縁の強さ（0..255。部分的な覆いだけに掛ける）
    uint32_t text_outline_color; // 縁取りの色
    uint8_t text_outline_width;  // 縁取りの太さ（画素、0 = なし）
    uint32_t text_shadow_color;  // 影の色
    int16_t text_shadow_dx;      // 影の向き（x。画素）
    int16_t text_shadow_dy;      // 影の向き（y。画素）
    uint8_t text_shadow_alpha;   // 影の強さ（0..255、0 = なし）
    // テクスチャ（RGB555 の面だけ。文字の本体に貼る）
    const gfx_surface_t *text_tex;
    float text_tex_scale; // 1.0 = 100%
    float text_tex_cos, text_tex_sin;
    bool tex_on; // 本体を塗っている間だけ
    int32_t tex_x0, tex_y0, tex_h;
    // 文字の回転（8 ビット。0..239、240..255 は 0。1 ステップ 1.5 度）
    uint8_t text_rotate;
    float text_rot_cos, text_rot_sin;
    uint8_t fill_alpha;    // いま塗っている図形の不透明度（文字が一時的に使う）
    uint8_t fill_aa_alpha; // いま塗っている図形の AA の強さ
    uint8_t text_align;
    int16_t char_extra; // 文字間（画素）
    // パス（BeginPath の間は図形をここへ足す）
    gfx_path_t *path;
    gfx_path_t *tmp, *tmp2; // 図形の関数の作業用（塗りの形・線の形）
    bool in_path;
} gfx_dc_t;

// 確保の口（ファームは PSRAM・ホストは malloc）。NULL なら malloc / free
void gfx_set_alloc(void *(*alloc)(uint32_t bytes), void (*free_fn)(void *p));
void *gfx_alloc(uint32_t bytes);
void gfx_free(void *p);

// DC を作る（状態を既定に）。面を差し替える（状態は残す）。DC が持つパスを返す
void gfx_dc_init(gfx_dc_t *dc, const gfx_surface_t *s);
void gfx_dc_set_surface(gfx_dc_t *dc, const gfx_surface_t *s);
void gfx_dc_release(gfx_dc_t *dc);

// 状態
void gfx_set_pen(gfx_dc_t *dc, uint32_t color, unsigned width, unsigned style);
void gfx_set_pen_ext(gfx_dc_t *dc, unsigned cap, unsigned join);
void gfx_set_brush(gfx_dc_t *dc, uint32_t color, unsigned style);
void gfx_set_bk(gfx_dc_t *dc, unsigned mode, uint32_t color);
void gfx_set_rop2(gfx_dc_t *dc, unsigned rop2);
void gfx_set_fill_rule(gfx_dc_t *dc, unsigned rule);
void gfx_set_aa(gfx_dc_t *dc, bool on);
void gfx_set_clip(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r,
                  int32_t b); // r < l なら全体
void gfx_set_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                    int32_t e, int32_t f); // a〜d は 16.16、e f は 24.8
void gfx_concat_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                       int32_t e, int32_t f);
void gfx_get_matrix(const gfx_dc_t *dc, int32_t out[6]);

// 色（RGB555 の面の値を各色 0..31 から作る・分ける）。CLUT の面では一番近い色の番号
uint32_t gfx_rgb(const gfx_surface_t *s, unsigned r, unsigned g, unsigned b);
uint32_t gfx_fmt_mask(
    const gfx_surface_t *
        s); // 画素の値の全ビット（RGB555 は 0x7FFF、CLUT8 は 0xFF、CLUT4 は 0xF）

// ---- 点 ----
void gfx_pset(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t c);
int32_t gfx_pget(const gfx_dc_t *dc, int32_t x, int32_t y); // 外は -1

// ---- 線と曲線（ペン） ----
void gfx_move_to(gfx_dc_t *dc, int32_t x, int32_t y);
void gfx_line_to(gfx_dc_t *dc, int32_t x, int32_t y);
void gfx_line(gfx_dc_t *dc, int32_t x0, int32_t y0, int32_t x1, int32_t y1);
void gfx_polyline(gfx_dc_t *dc, const gfx_point_t *p, unsigned n);
void gfx_polyline_to(gfx_dc_t *dc, const gfx_point_t *p, unsigned n);
void gfx_poly_bezier(gfx_dc_t *dc, const gfx_point_t *p,
                     unsigned n); // n = 1 + 3k
void gfx_poly_bezier_to(gfx_dc_t *dc, const gfx_point_t *p,
                        unsigned n); // n = 3k（始点は今の位置）
void gfx_arc(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye);
void gfx_arc_to(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                int32_t xs, int32_t ys, int32_t xe, int32_t ye);
void gfx_angle_arc(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t r,
                   int32_t start16, int32_t sweep16); // 角度は 1/16 度

// ---- 閉じた図形（輪郭はペン、中はブラシ） ----
void gfx_rectangle(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b);
void gfx_round_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                    int32_t ew, int32_t eh);
void gfx_ellipse(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b);
void gfx_polygon(gfx_dc_t *dc, const gfx_point_t *p, unsigned n);
void gfx_poly_polygon(gfx_dc_t *dc, const gfx_point_t *p,
                      const uint32_t *counts, unsigned ncontours);
void gfx_pie(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye);
void gfx_chord(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
               int32_t xs, int32_t ys, int32_t xe, int32_t ye);
void gfx_fill_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                   uint32_t color); // ブラシを使わず色で（ROP は効く）

// ---- パス（24.8 の固定小数点、変換行列を通す） ----
void gfx_path_begin(gfx_dc_t *dc); // 以後の線・図形はパスへ（描かない）
void gfx_path_end(gfx_dc_t *dc);
void gfx_path_clear(gfx_dc_t *dc);
void gfx_path_move_to(gfx_dc_t *dc, int32_t x, int32_t y);
void gfx_path_line_to(gfx_dc_t *dc, int32_t x, int32_t y);
void gfx_path_quad_to(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t x,
                      int32_t y);
void gfx_path_cubic_to(gfx_dc_t *dc, int32_t c1x, int32_t c1y, int32_t c2x,
                       int32_t c2y, int32_t x, int32_t y);
void gfx_path_arc(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t r,
                  int32_t a0_16, int32_t a1_16); // 反時計回り（数学の向き）
void gfx_path_close(gfx_dc_t *dc);
void gfx_path_fill(gfx_dc_t *dc);
void gfx_path_stroke(gfx_dc_t *dc);
void gfx_path_fill_stroke(gfx_dc_t *dc);
bool gfx_path_ok(const gfx_dc_t *dc); // false = 置き場が足りずに点を落とした

// ---- ビットマップ ----
enum {
    GFX_SRCCOPY = 0,
    GFX_SRCPAINT,
    GFX_SRCAND,
    GFX_SRCINVERT,
    GFX_NOTSRCCOPY,
    GFX_DSTINVERT,
    GFX_BLACKNESS,
    GFX_WHITENESS
};
// DIB の形式
enum {
    GFX_DIB_RGB888 = 0,
    GFX_DIB_RGBA8888,
    GFX_DIB_RGB565,
    GFX_DIB_RGB555,
    GFX_DIB_GRAY8,
    GFX_DIB_INDEX8,
    GFX_DIB_INDEX4,
    GFX_DIB_INDEX1,
    GFX_DIB_NATIVE
}; // NATIVE = 先の面と同じ形式の画素
void gfx_bitblt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t w, int32_t h,
                const gfx_surface_t *src, int32_t sx, int32_t sy, unsigned rop,
                int32_t key); // key < 0 なら透明色なし
void gfx_stretch_blt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw,
                     int32_t dh, const gfx_surface_t *src, int32_t sx,
                     int32_t sy, int32_t sw, int32_t sh, unsigned rop,
                     int32_t key);
// palette は INDEX 形式の色（0x00RRGGBB、n 個）
void gfx_draw_dib(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                  const void *bits, unsigned fmt, int32_t w, int32_t h,
                  int32_t stride, const uint32_t *palette, unsigned npal,
                  int32_t sx, int32_t sy, int32_t sw, int32_t sh, unsigned rop);

// 画像（PSRAM の面）。fmt は GFX_FMT_*。CLUT の画像は自分のパレットを持つ
typedef struct {
    gfx_surface_t s;
    uint16_t pal[256];
    void *mem;
    uint8_t *alpha; // 不透明度（PNG の α・GIF の透明色。無ければ NULL）
} gfx_image_t;
gfx_image_t *gfx_image_new(int32_t w, int32_t h, unsigned fmt);
// 文字の本体を画像で塗る（scale は %、angle は度。RGB555 の面だけ。画像は呼び手が生かしておく）
void gfx_set_text_texture(gfx_dc_t *dc, const gfx_image_t *im,
                          unsigned scale_pct, int32_t angle_deg);
// 文字の回転（8 ビット。0..239、240..255 は 0。1 ステップ 1.5 度）
void gfx_set_text_rotate(gfx_dc_t *dc, unsigned angle8);
void gfx_image_free(gfx_image_t *im);
// ファイルの中身（PNG / JPEG / GIF / TIFF / WebP）から。失敗なら NULL と理由。as = 作る形式（RGB555 か、CLUT8 なら pal の近い色へ）
gfx_image_t *gfx_image_decode(const uint8_t *data, uint32_t size, unsigned as,
                              const gfx_surface_t *like, const char **why);
const char *gfx_image_kind(const uint8_t *data,
                           uint32_t size); // "png" "jpeg" "gif" "tiff" "webp" か NULL
// 読み込みの印（gfx_image_decode の as に OR する。2026-12-05）
#define GFX_LOAD_NO_ORIENT 0x100u // EXIF の向き（Orientation）で直さない

// ---- EXIF（2026-12-05、gfx_exif.c）----
// JPEG の APP1・TIFF・WebP の EXIF の塊・PNG の eXIf から読む。無い値は 0 か空
typedef struct {
    bool present;          // EXIF があった
    uint16_t orientation;  // 1〜8（0 = 無い）
    uint16_t flash;        // Flash の値
    char make[32], model[48], software[48];
    char datetime[20], datetime_original[20]; // "YYYY:MM:DD HH:MM:SS"
    uint32_t exposure_num, exposure_den;      // 露出時間（秒 = num / den）
    uint32_t fnumber_num, fnumber_den;        // F 値
    uint32_t focal_num, focal_den;            // 焦点距離（mm）
    uint32_t iso;
    int32_t width, height;                    // PixelXDimension / YDimension
    bool has_gps;
    int32_t latitude_e7, longitude_e7;        // 1e-7 度（南・西は負）
    int32_t altitude_cm;
} gfx_exif_t;
bool gfx_exif_parse(const uint8_t *data, uint32_t size, gfx_exif_t *out);
// RGBA8888 を向き o（1〜8）に直す。新しい置き場を返し、元は返す（直せなければ元のまま）
uint8_t *gfx_rgba_orient(uint8_t *rgba, int32_t *w, int32_t *h, unsigned o);

// ---- 書き出し（2026-12-05、gfx_save.c）----
enum { GFX_SAVE_PNG = 0, GFX_SAVE_JPEG = 1, GFX_SAVE_GIF = 2, GFX_SAVE_TIFF = 3, GFX_SAVE_WEBP = 4,
       GFX_SAVE_BMP = 5 };
// 面 s の (x, y, w, h)（w・h が 0 以下なら全体）を alpha（s と同じ並び、NULL 可）と一緒に書き出す。
// quality: JPEG・WebP は 1〜100（0 は既定 90）。WebP で 101 は可逆。戻り値は gfx_alloc の置き場（呼び手が gfx_free）
uint8_t *gfx_surface_encode(const gfx_surface_t *s, const uint8_t *alpha, int32_t x, int32_t y,
                            int32_t w, int32_t h, unsigned kind, int quality, uint32_t *len,
                            const char **why);
// 拡張子（"png" "jpg" "jpeg" "gif" "tif" "tiff" "webp" "bmp"）から GFX_SAVE_*。分からなければ -1
int gfx_save_kind_of(const char *path);
// 面を RGBA8888 にする（gfx_alloc の置き場）
uint8_t *gfx_surface_to_rgba(const gfx_surface_t *s, const uint8_t *alpha, int32_t x, int32_t y,
                             int32_t w, int32_t h);

// ---- 変形（2026-12-05、gfx_xform.c）: 新しい画像を作る（元はそのまま）----
enum {
    GFX_XF_ROT90 = 0,  // 時計回りに 90 度
    GFX_XF_ROT180 = 1,
    GFX_XF_ROT270 = 2, // 時計回りに 270 度（= 反時計回りに 90 度）
    GFX_XF_FLIP_H = 3, // 左右反転
    GFX_XF_FLIP_V = 4, // 上下反転
    GFX_XF_CROP = 5,   // a, b, c, d = x, y, w, h
    GFX_XF_RESIZE = 6, // a, b = 新しい幅・高さ（RGB555 は面積平均と双線形、CLUT は最近傍）
    GFX_XF_ORIENT = 7  // a = EXIF の向き 1〜8
};
gfx_image_t *gfx_image_xform(const gfx_surface_t *src, const uint8_t *alpha, unsigned op,
                             int32_t a, int32_t b, int32_t c, int32_t d);

// ---- 文字 ----
enum { GFX_FONT_ROM = 0, GFX_FONT_8X8 = 1 };
enum { GFX_FW_NORMAL = 400, GFX_FW_BOLD = 700 };
enum { GFX_FF_ITALIC = 1, GFX_FF_UNDERLINE = 2, GFX_FF_STRIKEOUT = 4 };
// 字の形の出し方（種類ごと）。
// - glyph / advance: 1 ビットの字（既存の ROM・8x8）。glyph は 1 字の形を rows（1 行 32 ビット、
//   bit31 が左端）へ書き、送り（画素）を返す。
// - draw: 輪郭を持つ字（TrueType など）。ベースラインの画面座標 (x, y) と向きを受け取り、
//   自分で DC へ描く。draw があるときは glyph は使わない。
typedef struct gfx_font_ops {
    unsigned cell_h; // 字の高さ（ROM は 16、8x8 は 8）
    unsigned ascent; // ベースラインまで
    unsigned (*glyph)(
        const struct gfx_font *f, uint32_t cp, uint32_t vs,
        uint32_t *rows); // rows は cell_h 個。戻り値は幅（0 = 無い字）
    unsigned (*advance)(const struct gfx_font *f, uint32_t cp,
                        uint32_t vs); // 送りだけ（形を読まない）
    void (*draw)(gfx_dc_t *dc, const struct gfx_font *f, uint32_t cp, uint32_t vs,
                 int32_t x, int32_t y,
                 unsigned escapement); // 輪郭の字（省略可）
} gfx_font_ops_t;
typedef struct gfx_font {
    const gfx_font_ops_t *ops;
    int32_t height; // 画素（cell_h の倍率で拡大・縮小）
    uint16_t weight;
    uint8_t flags;       // GFX_FF_*
    uint16_t escapement; // 0 / 900 / 1800 / 2700（0.1 度）
    // 種類ごとの上書き（0 なら ops の値）。TrueType は font ごとに cell_h が違う
    unsigned cell_h;
    unsigned ascent;
    void *ctx; // 種類ごとの状態（TrueType のフォント）
} gfx_font_t;
void gfx_font_init(gfx_font_t *f, const gfx_font_ops_t *ops, int32_t height,
                   unsigned weight, unsigned flags, unsigned escapement);
extern const gfx_font_ops_t gfx_font_8x8; // 8x8（ASCII。font128_set_normal）
extern const gfx_font_ops_t
    gfx_font_rom; // フォント ROM（ファームだけ。ホストは 8x8 で代わる）

// ---- TrueType / OpenType（2026-12-01）----
// data はフォントのファイル全体。呼び手が持ち、gfx_ttf_free まで生かしておく。
// CFF（Noto CJK など）も stb_truetype が読む。大きいフォントは gfx_ttf_new_paged で
// 小さい表と字だけをページで読む。
typedef struct gfx_ttf gfx_ttf_t;
// ファイルを読む口（paged）。off から len を dst へ読み、読めたら true。
typedef bool (*gfx_ttf_read_fn)(void *ctx, uint32_t off, void *dst,
                                uint32_t len);
gfx_ttf_t *gfx_ttf_new(const void *data, uint32_t size);
gfx_ttf_t *gfx_ttf_new_face(const void *data, uint32_t size, unsigned face);
// ファイル全体をメモリに持たず、小さい表と字だけを読む。read は gfx_ttf_free まで使う。
gfx_ttf_t *gfx_ttf_new_paged(gfx_ttf_read_fn read, void *ctx, uint32_t size);
gfx_ttf_t *gfx_ttf_new_paged_face(gfx_ttf_read_fn read, void *ctx, uint32_t size,
                                  unsigned face);
void gfx_ttf_free(gfx_ttf_t *t);
void gfx_ttf_init(gfx_font_t *f, gfx_ttf_t *t, int32_t height, unsigned weight,
                  unsigned flags, unsigned escapement);
// 予備のフォント（主に無い字をここから描く）。fb は t より長く生かす。
void gfx_ttf_set_fallback(gfx_ttf_t *t, gfx_ttf_t *fb);
// 予備のフォントを「主に無い字を描くとき」に読み込む口（2026-12-02）
void gfx_ttf_set_fallback_source(gfx_ttf_t *t,
                                 void (*ensure)(gfx_ttf_t *self, void *ctx),
                                 void *ctx);
extern const gfx_font_ops_t gfx_font_ttf;

// ---- PDF のベクタ文字（2026-12-04、ABI 5.33）----
// 文字列のグリフ番号（t のフォント）。max 個まで。戻り値は文字数（max を超えたら max）。
// 異体字セレクタ（VS）は飛ばす（基底字だけ。IVS には未対応）。
uint32_t gfx_ttf_gids(gfx_ttf_t *t, const char *utf8, uint32_t len,
                      uint16_t *gids, uint32_t max);
// フォントの寸法（font units）。成功で true。
bool gfx_ttf_metrics(gfx_ttf_t *t, int32_t *upem, int32_t *ascent,
                     int32_t *descent, int32_t *xmin, int32_t *ymin,
                     int32_t *xmax, int32_t *ymax);
// グリフの送り幅（font units）。
uint16_t gfx_ttf_advance(gfx_ttf_t *t, uint16_t gid);
// サブセット TTF を作る（グリフ番号は元のまま）。合成グリフが参照する字も足す。
// dst に書き、大きさを返す（0 = 失敗）。
uint32_t gfx_ttf_subset(gfx_ttf_t *t, const uint16_t *gids, uint32_t ngids,
                        uint8_t *dst, uint32_t cap);

// ---- 異体字の索引（2026-12-01。フォントのインストールで作る）----
// cmap 形式 14 の (基底字, セレクタ) → glyph を、基底字ごとの並びに直したもの。
// ファイルはフォントの隣の <フォント名>.ivs。数はすべて下位バイトから。
//   ヘッダ 40 B: "SGNIVS01", ヘッダの大きさ 40, 基底字の数, 異体字の数,
//     基底字の並びの位置 40, 異体字の並びの位置, フォントの大きさ, フォントの日時, 印
//   基底字 12 B: 基底字, 最初の異体字, 異体字の数(u16), 0
//   異体字 8 B: セレクタ, glyph(u16), 0
// 異体字が 0 でも 40 B のファイルを作る（「調べたが 0 件」と「まだ調べていない」を分ける）。
#define GFX_IVS_HEADER 40u
#define GFX_IVS_BASE 12u
#define GFX_IVS_VAR 8u
typedef void (*gfx_ttf_ivs_fn)(void *ctx, uint32_t base, uint32_t vs,
                               unsigned glyph);
// 索引を作る（PSRAM。gfx_free で返す）。作れなければ NULL。
uint8_t *gfx_ttf_ivs_build(const gfx_ttf_t *t, uint32_t font_size,
                           uint32_t font_mtime, uint32_t *size);
// 索引をこのフォントに結び付ける（t は data を借りる）。形・大きさ・日時を確かめる。
bool gfx_ttf_ivs_set(gfx_ttf_t *t, const uint8_t *data, uint32_t size,
                     uint32_t font_size, uint32_t font_mtime);
// 索引の数（異体字が 0 でも true）。索引が無ければ false。
bool gfx_ttf_ivs_stats(const gfx_ttf_t *t, uint32_t *bases, uint32_t *vars);
// 索引の基底字 base の異体字を並べる。戻り値は件数。
unsigned gfx_ttf_ivs_list(const gfx_ttf_t *t, uint32_t base,
                          gfx_ttf_ivs_fn fn, void *ctx);
// 予備のフォント（無ければ読む）と、cmap にある字の一覧（形式 12、lo..hi）
gfx_ttf_t *gfx_ttf_fallback(gfx_ttf_t *t);
uint32_t gfx_ttf_cmap_list(const gfx_ttf_t *t, uint32_t lo, uint32_t hi,
                           uint32_t *out, uint32_t max);
// cmap 形式 14 にある異体字の数（索引を作る前の見当）。
uint32_t gfx_ttf_ivs_count(const gfx_ttf_t *t);
void gfx_set_font(gfx_dc_t *dc, const gfx_font_t *f);
// いま読み込んでいる TrueType のフォント（PDF のグリフ番号・サブセット用）
gfx_ttf_t *gfx_sys_ttf(int target);
// 文字の不透明度（0..255）。body は本体、aa は AA の縁の強さ。
// AA の縁は部分的な覆いだけに掛け、芯（覆い 100%）は body で決める（RGB555 のみ）。
void gfx_set_text_alpha(gfx_dc_t *dc, unsigned body, unsigned aa);
// 文字の縁取り（色と太さ。0 = なし）
void gfx_set_text_outline(gfx_dc_t *dc, uint32_t color, unsigned width);
// 文字の影（色・dx, dy の向きと距離・強さ 0..255。強さ 0 = なし）
void gfx_set_text_shadow(gfx_dc_t *dc, uint32_t color, int32_t dx, int32_t dy,
                         unsigned strength);
void gfx_set_text(gfx_dc_t *dc, uint32_t color, unsigned align,
                  int32_t char_extra);
enum { GFX_ETO_OPAQUE = 2, GFX_ETO_CLIPPED = 4 };
enum {
    GFX_DT_LEFT = 0,
    GFX_DT_CENTER = 1,
    GFX_DT_RIGHT = 2,
    GFX_DT_TOP = 0,
    GFX_DT_VCENTER = 4,
    GFX_DT_BOTTOM = 8,
    GFX_DT_WORDBREAK = 0x10,
    GFX_DT_SINGLELINE = 0x20,
    GFX_DT_NOCLIP = 0x100,
    GFX_DT_CALCRECT = 0x400
};
void gfx_text_out(gfx_dc_t *dc, int32_t x, int32_t y, const char *utf8,
                  uint32_t len);
void gfx_ext_text_out(gfx_dc_t *dc, int32_t x, int32_t y, unsigned opt,
                      const int32_t *rect /* l t r b or NULL */,
                      const char *utf8, uint32_t len,
                      const int32_t *dx /* 字ごとの送り or NULL */);
int32_t gfx_draw_text(gfx_dc_t *dc, const char *utf8, uint32_t len,
                      int32_t rect[4], unsigned flags); // 書いた高さ
void gfx_text_extent(const gfx_dc_t *dc, const char *utf8, uint32_t len,
                     int32_t *w, int32_t *h);

#ifdef __cplusplus
}
#endif
#endif
