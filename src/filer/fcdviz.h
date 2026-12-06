// 音楽 CD のスペクトログラム（2026-10-30、画面モード 7）。320x200x8 のビットマップに
// 左チャンネル x=16..143、右チャンネル x=176..303、y=48..175 の 128x128 を 2 つ描く。
// 新しい列を右端に足し、全体を左へ 1 画素ずつ送る（右から左へ流れる）。
#ifndef SGNANO_FILER_FCDVIZ_H
#define SGNANO_FILER_FCDVIZ_H

#include <stdbool.h>
#include <stdint.h>

// 周期タスク（core1、fcdviz_task.c）: USB の読み出しでアプリのループが止まっても列を足し続ける
void fcdviz_task_init(void);  // 起動時に 1 回（mb_start の前）
bool fcdviz_task_ready(void); // タスクが作れたか（だめならアプリ時間から足す）
// 列の元になる PCM の取り口（2026-11-10）。NULL = CD の usbufi_play_tap（既定）。
// VGM は music_tap を渡す。fcdviz_start の前に呼ぶ。
typedef unsigned (*fcdviz_tap_fn)(int16_t *out, unsigned frames);
void fcdviz_set_tap(fcdviz_tap_fn fn);
bool fcdviz_start(
    void); // パレットを作り、ビットマップを黒で消して、列を足し始める
void fcdviz_stop(void); // 列を足すのを止める（bm8_close の前に呼ぶ）
void fcdviz_task_stats(
    unsigned *pushes,
    unsigned *max_gap_us); // 切り分け用（足した列の数と、起こされた間隔の最長）

bool fcdviz_begin(void); // start の中身（タスクを使わない試験用）
void fcdviz_end(void);   // FFT の表を返す
void fcdviz_push(const int16_t *pcm,
                 unsigned frames); // L/R 交互の PCM（最新 frames）から 1 列足す
unsigned
fcdviz_cycle_range(void);        // 表示レンジを 1/1..1/max で切替（2026-11-26）
unsigned fcdviz_get_range(void); // 現在の表示レンジ分母 (1, 2, 4, 8)
void fcdviz_set_max_range(
    unsigned max_div); // 表示レンジの上限分母（VGM は 4、CD は 8）

#endif
