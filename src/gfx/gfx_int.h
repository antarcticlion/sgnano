// gfx の内部（2026-11-13）。gfx.h の説明を先に。
#ifndef SGNANO_GFX_INT_H
#define SGNANO_GFX_INT_H

#include "gfx/gfx.h"

#define GFX_TOL 0.2f        // 曲線を折れ線にするときの誤差（画素）
#define GFX_PATH_MAX 65536u // パスの点の上限
#define GFX_SPAN_MAX 2048   // 1 行の幅の上限（面の幅はこれ以下）

// パス: 点（面の上の連続した座標）と輪の区切り
typedef struct {
    float x, y;
} gfx_pt_t;
struct gfx_path {
    gfx_pt_t *pt;
    uint32_t n, cap;
    uint32_t *start; // 輪ごとの最初の点の番号
    uint8_t *closed; // 輪ごとの閉じた印
    uint32_t nc, ccap;
    bool overflow;     // 置き場が足りずに点を落とした
    bool open_contour; // いま輪を作っている途中
};

gfx_path_t *gfx_path_new(void);
void gfx_path_free(gfx_path_t *p);
void gfx_path_reset(gfx_path_t *p);
void gfx_path_move(gfx_path_t *p, float x, float y);
void gfx_path_line(gfx_path_t *p, float x, float y);
void gfx_path_quad(gfx_path_t *p, float cx, float cy, float x, float y);
void gfx_path_cubic(gfx_path_t *p, float c1x, float c1y, float c2x, float c2y,
                    float x, float y);
// 楕円の弧: 中心 (cx, cy)・半径 (rx, ry)、角度 t0 から t1（ラジアン、数学の向き = 画面では反時計回り。y は下向きなので
// 点は (cx + rx cos t, cy - ry sin t)）。move = true なら弧の始点から新しい輪、false なら今の輪へ線でつなぐ
void gfx_path_ellarc(gfx_path_t *p, float cx, float cy, float rx, float ry,
                     float t0, float t1, bool move);
void gfx_path_close_contour(gfx_path_t *p);
bool gfx_path_last(const gfx_path_t *p, float *x, float *y);

// 塗り（パスの全部の輪を閉じたものとして）。color_mode: 0 = ブラシ、1 = 色 c を ROP で、2 = 色 c を ROP なしで上書き
void gfx_fill_path(gfx_dc_t *dc, const gfx_path_t *p, unsigned rule,
                   unsigned color_mode, uint32_t c);
// 線（ペン）
void gfx_stroke_path(gfx_dc_t *dc, const gfx_path_t *p);

// 画素を書く（切り抜き・ROP つき）
void gfx_px(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t c);
void gfx_span(gfx_dc_t *dc, int32_t x0, int32_t x1, int32_t y,
              uint32_t c); // [x0, x1)
void gfx_brush_span(gfx_dc_t *dc, int32_t x0, int32_t x1,
                    int32_t y); // ブラシで
// アンチエイリアス: cov[i] は x0 + i の画素の覆い（0..GFX_AA_FULL）
#define GFX_AA_SUB 4 // 縦・横とも 4 分割（1 画素 16 標本）
#define GFX_AA_FULL (GFX_AA_SUB * GFX_AA_SUB)
// 1 画素未満の細い線を 1 画素ぶんに持ち上げて塗る（AA の配分はそのまま）
void gfx_fill_path_minwidth(gfx_dc_t *dc, const gfx_path_t *p, unsigned rule,
                            unsigned color_mode, uint32_t c);
void gfx_aa_span(gfx_dc_t *dc, int32_t x0, int32_t x1, int32_t y,
                 const uint8_t *cov, uint32_t full, unsigned color_mode,
                 uint32_t c);
uint32_t gfx_raw_get(const gfx_surface_t *s, int32_t x, int32_t y);
void gfx_raw_set(const gfx_surface_t *s, int32_t x, int32_t y, uint32_t v);
uint32_t gfx_rop2(unsigned rop, uint32_t dst, uint32_t src, uint32_t mask);
// 色の変換: 面の値 <-> 0x00RRGGBB（8 ビット）
uint32_t gfx_to_rgb888(const gfx_surface_t *s, uint32_t v);
uint32_t gfx_from_rgb888(const gfx_surface_t *s,
                         uint32_t rgb); // CLUT は近い色の番号
// 変換行列で点を写す（パスの関数の座標 = 24.8 の固定小数点）
void gfx_xform(const gfx_dc_t *dc, int32_t x, int32_t y, float *ox, float *oy);
gfx_path_t *gfx_dc_path(gfx_dc_t *dc); // DC のパス（無ければ作る）

#endif
