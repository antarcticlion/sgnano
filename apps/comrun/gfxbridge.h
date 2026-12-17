// gfxbridge.h — comrun のグラフィックブリッジの命令番号（2026-12-16）
//
// sgcc の各 CPU ターゲットに置く gfx_* 組み込みが、未使用の BDOS / DOS 機能 /
// TRAP 番号で comrun へ送る操作番号。詳細は docs/notes/comrun.md。
#ifndef SGNANO_APPS_COMRUN_GFXBRIDGE_H
#define SGNANO_APPS_COMRUN_GFXBRIDGE_H

enum {
    COMRUN_GFX_OPEN = 1,      // 0: mode 7 (320x200x8) を開く
    COMRUN_GFX_CLEAR = 2,     // arg0 = color
    COMRUN_GFX_PIXEL = 3,     // arg0 = x, arg1 = y, arg2 = color
    COMRUN_GFX_LINE = 4,      // arg0 = x0, arg1 = y0, arg2 = x1, arg3 = y1, arg4 = color
    COMRUN_GFX_FILL_RECT = 5, // arg0 = x, arg1 = y, arg2 = w, arg3 = h, arg4 = color
    COMRUN_GFX_PALETTE = 6,   // arg0 = index, arg1 = r, arg2 = g, arg3 = b (0..255)
    COMRUN_GFX_PRESENT = 7,   // フラッシュ（表示面へ）
    COMRUN_GFX_MS_LO = 8,     // 起動からの ms の下位 16 ビット（同じ組の HI 用に覚える）
    COMRUN_GFX_MS_HI = 9,     // 直前に覚えた ms の上位 16 ビット
    COMRUN_GFX_KEY = 10,      // 入力を 1 文字待つ（EOF・停止は -1）
    COMRUN_GFX_SUM_LO = 11,   // 画面の FNV-1a 32 ビットの下位 16 ビット（計算して覚える）
    COMRUN_GFX_SUM_HI = 12    // 直前に計算した画面チェックサムの上位 16 ビット
};

#endif
