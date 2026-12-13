// 画面モード（申し送り 2.2・T5・2026-09-27）
//
// 従来はフレームバッファ形式（`vga_mode_t`）とテキスト面・ローレゾ面の有効/無効が
// 別々のスイッチだった。実際に使う組み合わせは決まっているので、**番号で選べる**ようにする。
//
// | モード | 内容 | 水平同期 |
// |---|---|---|
// | 0 | 表示なし。**同期は出し続ける** | 直前のモードの周波数を引き継ぐ |
// | 1 | テキストのみ | 31kHz（640x480、80x30）/ 24kHz（640x400、80x25） |
// | 2 | テキスト + RGB555 フレームバッファ | 31kHz |
// | 3 | テキスト + ローレゾ + CLUT8 | 31kHz |
// | 4 | テキスト + ローレゾ + CLUT4 | 31kHz |
// | 5 | テキスト + ローレゾ | 31kHz |
// | 6 | ローレゾのみ | 31kHz/24kHz/15kHz の 320幅・256幅ネイティブ（T6、`D` で解像度を選ぶ） |
// | 7 | テキスト（25 行。320x240 は 30 行）+ 320x200x8 のビットマップ（2026-10-23、video/bitmap8.h。VGA のモード 13h、VRAM は SRAM）。SGX_MODE_BM240 で 320x240x8（2026-12-07） | 31kHz（320x200 は上下 40 ライン空ける。320x240 は全画面）/ 24kHz（320x200 のみ） |
// | 8 | テキスト + ローレゾ + M7（BG0 をアフィン面。2026-11-29、SPEC_lowres_m7.md） | 31kHz / 24kHz |
// | 9 | ローレゾ + M7（テキストなし。15kHz の 320x240 ネイティブも） | 31kHz / 24kHz / 15kHz ネイティブ |
#ifndef SGNANO_VIDEO_SCREEN_H
#define SGNANO_VIDEO_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "video/vga.h"
#include "video/timing.h"

typedef enum {
    SCREEN_OFF = 0,    // 0: 表示なし（同期は出す）
    SCREEN_TEXT,       // 1: テキストのみ
    SCREEN_TEXT_FB,    // 2: テキスト + RGB555
    SCREEN_TEXT_LR_C8, // 3: テキスト + ローレゾ + CLUT8
    SCREEN_TEXT_LR_C4, // 4: テキスト + ローレゾ + CLUT4
    SCREEN_TEXT_LR,    // 5: テキスト + ローレゾ
    SCREEN_LR,         // 6: ローレゾのみ
    SCREEN_TEXT_BM8, // 7: テキスト（25 行）+ 320x200x8 のビットマップ（2026-10-23）。SGX_MODE_BM240 で 320x240x8（2026-12-07）
    SCREEN_TEXT_LR_M7, // 8: テキスト + ローレゾ + M7（BG0 をアフィン面。2026-11-29）
    SCREEN_LR_M7,      // 9: ローレゾ + M7（テキストなし。15kHz ネイティブも）
    SCREEN_MODE_COUNT
} screen_mode_t;

// モードを選ぶ。成功なら NULL、駄目なら理由を返す。
// **タイミングもフレームバッファ形式も変わらない組み合わせでは表示経路を作り直さない**ので、
// モニタの同期が途切れない（0 <-> 1 <-> 5、0 <-> 6 は作り直しなし）。
// 5 <-> 6 は T6 からタイミング（PIO プログラム）が変わるので作り直す。31kHz では水平タイミングは同じ。
const char *screen_set_mode(screen_mode_t m);
// 画面をモード 0 にして VRAM を返し、SRAM をコンパクションする（2026-11-03）。
// target は目的のモード。need は呼び手が、目的のモードがテキスト面を使うならその分
// （約 53KB、余裕を見て 56KB）も足して渡す。表示は一瞬消える（ユーザー了承済み）。戻ったら呼び手が目的の面を開き直す
// （モードは戻さない）。
bool screen_compact_rebuild(screen_mode_t target, size_t need);
extern bool
    screen_no_text; // 立っている間、screen_set_mode はテキスト面を開かず出さない（Doom が SRAM を空けるため。2026-10-24）
extern bool
    screen_no_lowres; // 立っている間、ローレゾのあるモード（3〜5）でもローレゾ面を開かず出さない（SGCALC。2026-11-15）
extern bool
    screen_text_small; // 立っている間、テキスト面を 25 行・グリフ 20 行の小さい面にする（mplay のモード 7。2026-11-10。320x240 では使わない）
extern bool
    screen_bm240; // 次の screen_set_mode のモード 7 を 320x240x8 にする
                  // （2026-12-07、SGX_MODE_BM240）
extern bool
    screen_lowres_allow_small; // 立っている間、ローレゾ面を借りずに 16KB でも開く（2026-11-13、lowres_small / SGX_MODE_LR_SMALL）
extern uint8_t
    screen_lowres_planes; // 0 = 既定（2 面）。1〜4 = 次にプログラムがローレゾ面を開くときの BG の面の数（2026-11-29、α3。3 言語の lowres_planes）
extern bool
    screen_lr_256; // 立っている間、モード 6 のローレゾ面を 256x224 にする（2026-11-29、ABI 5.22）
bool screen_is_lr_256(void);
extern bool
    screen_lowres_small; // 立っている間、ローレゾ面を 32KB のパターン・16 パレットで開く（MicroPython の SRAM 節約。2026-10-30）
screen_mode_t screen_get_mode(void);
const char *screen_mode_name(screen_mode_t m);
// いまのモードの次へ（`v` キー）。使えないモードは飛ばす
const char *screen_next_mode(void);
// タイミングを選び、画面モードをそれに合わせる（`D` キー。T6）。
// ローレゾ専用のタイミングならモード6 に移る（モード0 のときはそのまま。モード9 はモード9 のまま）
const char *screen_set_timing(const vga_timing_t *t);
void screen_print(void);

// フレームバッファ形式を切り替えるとき、**表示を止めている間に**呼ばれる差し込み口。
// テストパターンを描くのに使う。表示中に PSRAM へ 150〜600KB 書くと取得 DMA と
// QMI を奪い合い、underrun / fifo_stall が大量に出るため（docs/notes/video.md 参照）。
void screen_set_fb_prepare(void (*fn)(vga_mode_t));

#endif
