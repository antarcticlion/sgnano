// PSRAM（APS6404L 系 8MB、QSPI、CS=GP0）の初期化。QMI のメモリウィンドウ M1 に割り当てる。
//
// アクセス窓（RP2350 のアドレスマップ。CS1 は +0x01000000）:
//   PSRAM_CACHED_BASE   0x11000000  XIP キャッシュ経由（CPU の通常アクセス）
//   PSRAM_NOCACHE_BASE  0x15000000  キャッシュ非経由（DMA 読み出し用・帯域測定用）
#ifndef SGNANO_PSRAM_PSRAM_H
#define SGNANO_PSRAM_PSRAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef SGNANO_SGCORE // 起動の設定で選ぶ（sgcore/psram_probe.c）
extern uint8_t sgcore_psram_cs;
#define PSRAM_CS_PIN ((unsigned)sgcore_psram_cs)
#endif
#ifndef PSRAM_CS_PIN
#define PSRAM_CS_PIN 0u // QMI の CS1 にできるのは GP0・8・19・47 だけ
#endif
#define PSRAM_SIZE_BYTES (8u * 1024u * 1024u)
#define PSRAM_MAX_HZ 133000000u
// 通常起動時の分周・RXDELAY。既定は 分周2（clk_sys=302.4MHz で 151.2MHz）/ RXDELAY 4。
// 分周2 は PSRAM の定格(133MHz)超だが、実測で RXDELAY 3〜5 が OK、4 が中央（docs/notes/video.md の PSRAM の節を参照）。
// 定格内（分周3=100.8MHz）に戻すには  cmake -DSGNANO_PSRAM_CLKDIV=3 -DSGNANO_PSRAM_RXDELAY=4
// 0 を指定すると自動計算（定格133MHz以内の最小クロック）。
#ifndef SGNANO_PSRAM_CLKDIV
#define SGNANO_PSRAM_CLKDIV 2u
#endif
#ifndef SGNANO_PSRAM_RXDELAY
#define SGNANO_PSRAM_RXDELAY 4u
#endif
#define PSRAM_CACHED_BASE 0x11000000u
#define PSRAM_NOCACHE_BASE 0x15000000u

// clk_sys 設定後に呼ぶ。QMI M1 のタイミングは clk_sys から算出する。成功で true。
bool psram_init(void);

// 分周・RXDELAY を指定して初期化する（0 を渡した項目は自動計算）。検証用。何度でも呼べる。
// 分周を小さくして PSRAM の定格(133MHz)を超える場合は自己責任の試験扱い。
bool psram_init_ex(uint32_t clkdiv, uint32_t rxdelay);

// 設定値（診断ログ用）
uint32_t psram_clkdiv(void);
uint32_t psram_rxdelay(void);

// 自己検証: アドレス依存パターンを全域に書いて読み戻す。不一致数を返す。
uint32_t psram_selftest(void);

// DMA での読み出し帯域を測定して出力する（ラインバッファへのコピーを想定）。
void psram_bench(void);

// 非キャッシュ窓から 480 ライン(1280B x 480)を DMA コピーした所要時間(us)を返す。
uint32_t psram_bench_frame_us(void);

#endif
