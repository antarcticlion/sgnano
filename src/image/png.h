// PNG の解読（2026-10-04）。inflate（zlib の伸長）も中に持つ。
//
// メモリ上の PNG（PSRAM に読み込んだファイル）を1行ずつ解読し、RGB888 の行をコールバックで返す。
// 対応: 色の種類 0（グレー）/ 2（RGB）/ 3（パレット）/ 4（グレー＋α）/ 6（RGBA）、深さ 1/2/4/8/16、
// パレットの透明度（tRNS）。αは黒の上に重ねる。**インターレース（Adam7）は未対応**（エラーを返す）。
// 作業用のメモリ（窓 32KB・2行ぶん・入力の控え）は呼び出し側が渡す（png_work_bytes で大きさを求める）。
// 冷たい経路のコード（フラッシュに置く: CMakeLists.txt の src/image/）。
#ifndef SGNANO_IMAGE_PNG_H
#define SGNANO_IMAGE_PNG_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t width, height;
    uint8_t depth, color, interlace;
} png_info_t;

// ヘッダ（IHDR）を読む。失敗なら理由の文字列
const char *png_info(const uint8_t *data, uint32_t size, png_info_t *info);

// 作業用のメモリの大きさ（バイト）
uint32_t png_work_bytes(const png_info_t *info);

// 解読する。row(y, rgb, user) は y = 0..height-1 の順に呼ばれる（rgb は width*3 バイト）。
// data は読み出しが遅い場所（PSRAM）でもよい（内部で SRAM へ少しずつ写して読む）。失敗なら理由の文字列
typedef void (*png_row_fn)(uint32_t y, const uint8_t *rgb, void *user);
const char *png_decode(const uint8_t *data, uint32_t size, uint8_t *work,
                       uint32_t work_bytes, png_row_fn row, void *user);

// ストリームから解読する（2026-10-05、ファイラー）。rd(ruser, dst, max) はファイルの続きを最大 max バイト dst へ写し、
// 写したバイト数を返す（0 = 終わり。待つ必要があれば rd の中で待つ）。ファイルの頭（署名）から順に読む。
// info は先頭 33 バイトを png_info で読んだもの（作業用メモリの大きさを決めるため、呼び出し側が先に見る）
typedef uint32_t (*png_read_fn)(void *ruser, uint8_t *dst, uint32_t max);
const char *png_decode_stream(png_read_fn rd, void *ruser,
                              const png_info_t *info, uint8_t *work,
                              uint32_t work_bytes, png_row_fn row, void *user);

#endif
