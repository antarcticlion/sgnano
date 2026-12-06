// VGA の DDC（2026-10-09、2026-11-02 に新基板の配線へ）: モニタの EDID を読む。
// 新基板は GP30 = SDA、GP31 = SCL（RP2350 の I2C1 と同じ）、GP32 = VGA の 5V 給電（High でオン）。
// ハードの I2C1 を 20kHz で使う（内部の引き上げだけでも立ち上がるように）。読み出しはアプリのループを止めて行う
// （128 バイトに約 60ms）。FB を表示している間は呼ばない（コードはフラッシュ）。
#ifndef SGNANO_VIDEO_DDC_H
#define SGNANO_VIDEO_DDC_H

#include <stdbool.h>
#include <stdint.h>

#define EDID_MAX_BLOCKS 4u // 基本ブロック + 拡張 3 つまで（512 バイト）

bool ddc_init(void); // I2C1 とピン、5V 給電を整える。false = 使えない
void ddc_wiring_test(
    void); // 起動時の配線診断（A: GP30=SDA / B: GP31=SDA を GPIO の I2C で試す）
bool ddc_available(void);
void ddc_park_pins(
    void); // DDC を使わないときのピンの状態（5V は High、SDA / SCL はプルアップ。2026-11-07）
// EDID を読む。buf は EDID_MAX_BLOCKS * 128 バイト。*blocks に読めたブロック数。false = 読めなかった（why に理由）
bool ddc_read_edid(uint8_t *buf, unsigned *blocks, const char **why);
// 読み解いてログに出す
void edid_print(const uint8_t *buf, unsigned blocks);
// 読み解いた行を 1 行ずつ emit へ（ログとファイラーの画面で共用、2026-10-10）
void edid_lines(const uint8_t *buf, unsigned blocks,
                void (*emit)(const char *line, void *user), void *user);
// モニタの名前（記述子 FCh。無ければ「メーカー 製品番号」）
bool edid_name(const uint8_t *buf, char *out, unsigned n);
// 起動時（ddc_report）に読んだ EDID（PSRAM）。読めていなければ NULL と理由
const uint8_t *ddc_edid(unsigned *blocks, const char **why);
// 起動時と Ctrl-S（テスト用アプリ）: 読んでログに出す
void ddc_report(void);

#endif
