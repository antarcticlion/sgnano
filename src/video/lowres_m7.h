// ローレゾ面の SNES Mode 7 風アフィン面（画面モード 8・9）。仕様は SPEC_lowres_m7.md。
//
// BG0 のタイルマップを、1 ローレゾラインごとの (u0, v0, du, dv) でアフィン変換して読む。
// 表は 2 枚（front / back）を持ち、アプリは back に書いて lr_m7_commit()。
// lr_frame_prepare()（フレームの開始の直前）で front と back を入れ替える。
#ifndef SGNANO_VIDEO_LOWRES_M7_H
#define SGNANO_VIDEO_LOWRES_M7_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LR_M7_LINES 240u
#define LR_M7_WRAP 0u
#define LR_M7_TRANSPARENT 1u

// 24.8 固定小数点（1.0 = 256）。u/v はローレゾ画素。
typedef struct {
    int32_t u0, v0; // 画面 x=0 のテクスチャ座標
    int32_t du, dv; // 1 画素進むごとの増分
} lr_m7_line_t;

// 開閉（アプリ時間。表示を止めているときに閉じる）。成功なら NULL、駄目なら理由。
const char *lr_m7_open(void);
const char *lr_m7_close(void);
bool lr_m7_is_open(void);
size_t lr_m7_need_bytes(void);

// back へ書く。a..d は 24.8。set_affine は u = a*x + b*y + tx, v = c*x + d*y + ty の全行。
// set_matrix は SNES 式の cx/cy/shx/svy（画素）から tx/ty を作る。set_line は 1 行だけ。
void lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d, int32_t tx,
                      int32_t ty);
void lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d, int32_t cx,
                      int32_t cy, int32_t shx, int32_t svy);
void lr_m7_set_line(unsigned L, int32_t u0, int32_t v0, int32_t du, int32_t dv);
void lr_m7_clear_lines(void);
void lr_m7_begin(void);
void lr_m7_commit(void);
void lr_m7_set_over(unsigned mode);
unsigned lr_m7_get_over(void);

// M7 がアフィン変換する BG 面（0〜3）。既定は 0（BG0）。set_over と同じく commit で次の
// フレームの頭に切り替わる（2026-12-03）。範囲外は 0 に倒す。
void lr_m7_set_plane(unsigned plane);
unsigned lr_m7_get_plane(void);

// 描画（lowres.c から呼ぶ。再入可能。戻り値 true = まだ透過が残る、false = 表示範囲が全部確定）
// plane は変換する BG 面（0〜3）。lr_planes より大きい面は全画素透過。
bool lr_m7_draw_line(uint8_t *pix, uint8_t *pal, unsigned plane, unsigned L,
                     unsigned clut, bool first);

// フレームの開始の直前（lowres.c の lr_frame_prepare から）
void lr_m7_frame_prepare(void);

// 素朴版・自己検証用。いまの front の行を返す（L >= 240 は NULL）。
const lr_m7_line_t *lr_m7_line_at(unsigned L);
unsigned lr_m7_active_over(void);

#endif
