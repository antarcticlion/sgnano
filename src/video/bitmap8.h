// ビットマップ面（2026-10-23、画面モード 7）: 320 x 高さ、1 画素 1 バイト（256 色のパレットの番号）。VGA のモード 13h と同じ形。
// 高さは開いたときに決まる: 既定は 200（640x400 の 31kHz は
// 上下 40 ラインずつ空ける）、SGX_MODE_BM240 なら 240（全画面）。
// Doom / Doom2 を移す下ごしらえ（ユーザー指示）。VRAM は SRAM（アリーナ）に取り、ローレゾ面と同じに開く・閉じる。
// 表示は 640 幅のタイミングで縦横 2 倍。テキスト面も同じ表示ラインに 16 ラインずつ重ねる（ビットマップは不透明、テキストの透過の所から見える）
#ifndef SGNANO_VIDEO_BITMAP8_H
#define SGNANO_VIDEO_BITMAP8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BM8_W 320u
#define BM8_H 200u     // 既定の高さ（320x200）
#define BM8_H_MAX 240u // SGX_MODE_BM240 の高さ（320x240）
#define BM8_LINES                                                              \
    (BM8_H * 2u) // 既定（320x200）の表示ライン数。実行時は bm8_display_lines()
#define BM8_TEXT_ROWS (BM8_LINES / 16u) // 既定のテキストの行数（25 行）

const char *
bm8_open(void); // 成功なら NULL。開いたときの中身は 0、パレットは既定
// 高さを選んで開く（w はいまは 320 だけ、h は 1〜BM8_H_MAX）。
// pages = 2 なら 2 枚目も一緒に取り、取れなければ 1 枚で成功する
// （240 のちらつきなし表示用）。開いたあとの高さは bm8_height()。
const char *bm8_open_wh(unsigned w, unsigned h, unsigned pages);
const char *bm8_close(void); // 表示中は断る
void bm8_set_prefer_psram(
    bool
        on); // 次の bm8_open で SRAM を試さず PSRAM に取る（CD の音声の受け場を残す。2026-10-30）
// 次の bm8_open で、PSRAM に取るときだけ CPU キャッシュ経由の窓にする（2026-11-10、mplay の OGG 用）。
// 描画はキャッシュに書き、bm8_flush で PSRAM へ書き戻す。表示（bm8_line）は非キャッシュの窓を読む。
void bm8_set_cached_psram(bool on);
// キャッシュ経由の面を、x,y,w,h の範囲だけ PSRAM へ書き戻す（キャッシュでなければ何もしない）
void bm8_flush(unsigned x, unsigned y, unsigned w, unsigned h);
// 2 枚目の面（裏ページ）がキャッシュ経由なら全体を PSRAM へ書き戻す（bm8_page_flip の直前用）
void bm8_flush_back(void);
// src（320 x 高さ）を表示面へ写す（キャッシュ経由の表示面なら非キャッシュ窓へ直接書く）
void bm8_present_from(const uint8_t *src);
bool bm8_is_open(void);
// 開いているビットマップの大きさ。開いていなければ既定（320x200）。
// 表示ライン数は高さの 2 倍
unsigned bm8_width(void);
unsigned bm8_height(void);
unsigned bm8_display_lines(void);
// テキストの行数（16 表示ラインで 1 行。320x200 は 25、320x240 は 30）
unsigned bm8_text_rows(void);
unsigned bm8_page_count(void); // 1 = 1 枚だけ、2 = 裏ページもある
// 1 枚分・pages 枚分の確保に要るバイト数
// （screen.c のコンパクションの必要量に使う）
size_t bm8_alloc_bytes(unsigned h);
size_t bm8_total_bytes(unsigned h, unsigned pages);
uint8_t *bm8_vram(
    void); // 320 x 高さバイト（行の順）。いつ書いてもよい（SRAM。描画の途中なら、その時の中身がそのフレームに出る）
void bm8_set_palette(
    unsigned i,
    uint16_t
        native); // 色の番号 i（0〜255）の画素の値（RGB(r,g,b) の形）。すぐ効く
uint16_t bm8_get_palette(unsigned i);
void bm8_palette_default(
    void); // 0〜15 = テキストと同じ PC-98 の 16 色、16〜231 = 6x6x6、232〜255 = 灰色 24 段
void bm8_enable(bool on); // 開いていなければ断る
bool bm8_enabled(void);

// 横方向の循環（音楽 CD のスペクトログラム用、2026-10-30）。x から w 画素を、off だけ
// ずらして読む（off は w で割った余り）。2 か所まで。0 に戻すと普通の行。
void bm8_wrap_clear(void);
void bm8_wrap_set(unsigned x, unsigned w, unsigned off);

// 2 枚目の面（2026-11-10、mplay のスペクトログラム用）。表示していない面を返す。
// 初めて呼んだときに 320 x 高さ（64,000 / 76,800 B）を確保し、
// 表示面の中身を写す。取れなければ NULL。
uint8_t *bm8_back_page(void);
// 表裏を入れ替える（フレームの境目に呼ぶ）。false = 2 枚目の面が無い。
bool bm8_page_flip(void);

// 描画から（SRAM）。y = ビットマップの行の表示ライン（0〜bm8_display_lines()-1）。slot は 640 画素
void bm8_line(uint16_t *slot, unsigned y);
extern volatile bool bm8_on; // 合成で見る（bm8_enable が立てる）

#endif
