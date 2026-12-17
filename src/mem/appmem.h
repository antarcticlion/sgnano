// アプリの作業領域（SPEC_vram_alloc.md の項目7、2026-10-04）。
//
// 表示用メモリのアリーナから、**面と同じ寿命**（取ったら返すまで持つ）でアプリに配る。
//   app_alloc / app_free             … SRAM のアリーナ（vmem_*。速い。表示中も CPU が自由に読み書きできる）
//   app_alloc_psram / app_free_psram … PSRAM のアリーナ（pmem_*。大きい。FB を表示中は CPU の書き込みは
//                                      アプリ時間だけ、という決まりがある。CLAUDE.md の「PSRAM への書き込み」）
// アプリが取ったものは一覧で覚えておき、app_free_all() でまとめて返せる（アプリを切り替えるとき・返し忘れの掃除）。
//
// 【決まりごと】
//   - 呼ぶのは core0 の冷たい経路だけ（描画・割り込みから呼ばない。check_sram_funcs.py が見張る）
//   - 失敗は NULL（黙って小さくしない）。理由は [mem] / [pmem] のログに出る
//   - 返したポインタをそのあと使わない（中身はほかの面やアプリに渡る）
#ifndef SGNANO_MEM_APPMEM_H
#define SGNANO_MEM_APPMEM_H

#include <stdbool.h>
#include <stddef.h>

void *app_alloc(size_t bytes, size_t align, const char *name);
bool app_free(void *p);
// SRAM の空きの上の端から（2026-10-31）。長く持つ小さいもの（LAN の受け場）を固定の領域の側へ寄せ、下側の空きを 1 つながりに残す
// （LAN の受け場が真ん中にあると、ローレゾ面のマップ・パターン（各 32KB）が置けなかった。app_free で返す）
void *app_alloc_high(size_t bytes, size_t align, const char *name);
// SRAM が足りないとき、持ち主に返せるものを返してもらう（2026-10-31）。返したら true（呼び手は取り直す）。アプリのタスクのアプリ時間から。
// 既定は弱い定義で何も返さない。ファイラーが一覧の置き場を返す（読み直しは後で）。exFAT・NTFS の書き込みの作業場（NTFS は 43KB）のため
bool app_sram_reclaim(void);
// SRAM のアリーナの最大の連続した空き（2026-11-05）。アプリの作業場を SRAM に取るか、PSRAM へ逃がすかの判断に使う
// （フル構成では SRAM の最大空きが 19KB を切ることがある。usbfat・fscore・exfat・ntfs の作業場）。
size_t app_sram_largest(void);
void *app_alloc_psram(size_t bytes, size_t align, const char *name);
// 固定サイズの作業領域を高位（固定領域の直下）から。拡大はできない（縮小だけ）
void *app_alloc_psram_high(size_t bytes, size_t align, const char *name);
// 高位から取り、取れなければ低位から（FS キャッシュなど、高位が断片化していても
// あきらめない固定長の作業場。2026-11-04）
void *app_alloc_psram_any(size_t bytes, size_t align, const char *name);
bool app_free_psram(void *p);

bool app_move(
    const void *old_p,
    void *new_p); // コンパクションで動いたブロックの記録を直す（2026-11-03）
unsigned app_free_all(void);      // アプリが取ったものを全部返す。返した数
unsigned app_mem_count(void);     // いま持っている数
size_t app_mem_bytes(bool psram); // いま持っている大きさの合計
void app_mem_print(void);         // [app] 一覧
#include "mem/vmem.h"
uint32_t app_mem_walk(vmem_walk_entry_t *out, uint32_t max);

#endif
