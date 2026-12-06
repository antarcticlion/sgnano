// gfx のファームのつなぎ（2026-11-13）: 描く先の番号・番号ごとの DC・画像の置き場・プログラムの終わりの片づけ。
// SGX ABI 5.3（sgx.c の a_gfx_*）と 3 言語（mruby・MicroPython・SG BASIC）が共通で使う。
#ifndef SGNANO_GFX_SYS_H
#define SGNANO_GFX_SYS_H

#include "gfx/gfx.h"

#define GFX_T_FB                                                               \
    0 // FB のいまの書き込みページ（モード 2 = RGB555・3 = CLUT8・4 = CLUT4）
#define GFX_T_BM 1 // モード 7 のビットマップ（表示している面）
#define GFX_T_BM_BACK                                                          \
    2 // モード 7 の後ろのページ（bm_page_flip で入れ替える。無ければ使えない）
#define GFX_T_IMAGE0 16 // 画像の番号はここから
#define GFX_IMAGES 32

void gfx_sys_init(void); // 起動時に 1 回（確保の口を PSRAM のキャッシュの窓へ）
// 描く先の DC（面はその都度いまの状態に合わせる）。使えなければ NULL
gfx_dc_t *gfx_sys_dc(int target);
const gfx_surface_t *gfx_sys_surface(int target); // BitBlt の元に
void gfx_sys_reset(
    int target); // 状態を既定へ（ペン・ブラシ・行列・フォントなど）
// 画像: 番号（GFX_T_IMAGE0 から）か負（-1 = 置き場が無い・-2 = 大きさが悪い・-3 = 読めない）
int gfx_sys_image_new(int32_t w, int32_t h, unsigned fmt);
// abs のファイル（PNG / JPEG / GIF / TIFF）を読む。as = GFX_FMT_RGB555 か GFX_FMT_CLUT8（見本は FB）。why に理由
int gfx_sys_image_load(const char *abs, unsigned as, const char **why);
int gfx_sys_image_decode(const uint8_t *data, uint32_t size, unsigned as,
                         const char **why);
void gfx_sys_image_free(int target);
// 書き出し（kind = GFX_SAVE_*、負なら拡張子から）・EXIF・変形（2026-12-05）。戻り値は上と同じ（0 / 番号か負）
int gfx_sys_image_save(int src, const char *abs, int kind, int quality, int32_t x, int32_t y,
                       int32_t w, int32_t h, const char **why);
int gfx_sys_image_exif(const char *abs, gfx_exif_t *out);
int gfx_sys_image_xform(int src, unsigned op, int32_t a, int32_t b, int32_t c, int32_t d);
bool gfx_sys_image_size(int target, int32_t *w, int32_t *h, unsigned *fmt);
gfx_image_t *gfx_sys_image(int target);
// フォント（描く先ごとに 1 つ）: face = GFX_FONT_ROM / GFX_FONT_8X8
void gfx_sys_font(int target, unsigned face, int32_t height, unsigned weight,
                  unsigned flags, unsigned escapement);
// TrueType / OpenType を abs から読む（大きいフォントはページ読み）。
// 戻り値 0 = できた、-1 = 置き場が無い、-2 = フォントが読めない、-3 = ファイルが読めない。
int gfx_sys_font_file(int target, const char *abs, const char *name,
                      int32_t height, unsigned weight, unsigned flags,
                      unsigned escapement, const char **why);
// Fonts.cfg の最初の dir=（外部ストレージのフォントの置き場）。無ければ A:/Fonts。
bool gfx_sys_font_dir(char *out, unsigned n);
// Fonts.cfg を読み直す（書き換えた側が呼ぶ。2026-12-02）
void gfx_sys_font_cfg_reload(void);
// プログラム（SGX の番号、言語は -2）が終わったら、その画像を返し、DC を既定へ
void gfx_sys_release_owner(int owner);
int gfx_sys_current_owner(void);

#endif
