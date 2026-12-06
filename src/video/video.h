// フレームの進め方（描画終了 -> アプリ時間 -> 開始）
//
// 描画中にアプリが表示資源を書き換えず、アプリが書き換えている間は描画しない。この2つを時間で分ける。
//
//   [描画中]     両コアがフレーム N のラインバッファを先行生成する
//                -> 最終ペア（ライン478/479）の生成が終わると「描画終了」（表示ライン450前後の見込み）
//   [アプリ時間] アプリが表示資源を直接書き換える -> video_start_frame() が「開始」
//   [描画中]     両コアがフレーム N+1 の生成を始める
//
// 表示資源 = ローレゾのパターン/マップ/パレット/OAM/制御値、FB の CLUT、テキスト VRAM、FB（PSRAM）。
// 反映用の写し（影レジスタ）は持たない。書き換えは即座に次フレームへ反映される。
//
// アプリの書き方:
//     while (true) {
//         video_wait_render_done();
//         ... 表示資源の書き換え ...
//         video_start_frame();
//         ... 次フレーム用の計算（アプリ自身の変数だけを触る処理）...
//     }
#ifndef SGNANO_VIDEO_VIDEO_H
#define SGNANO_VIDEO_VIDEO_H

#include <stdbool.h>
#include <stdint.h>
#include "video/vga.h"

// ---- API ----
void video_wait_render_done(void); // 描画終了まで待つ。描画中でなければすぐ戻る
// 上の待ちの間に繰り返し呼ぶ処理を登録する（USB ホストの tuh_task() を止めないため）。
// 表示資源には触れないこと。NULL で解除。
void video_set_idle_hook(void (*fn)(void));
void video_start_frame(
    void); // text_refresh() の後、次フレームの描画を開始させる
// 【2026-11-27】フレームの開始の直前に呼ぶ: video_start_frame（Core 1）と、アプリが間に合わず Core 0 のライン割り込みが
// 強制で開始するとき（割り込みの中）。呼んだあと lr_frame_prepare で OAM の要約を作る。SRAM の関数（__not_in_flash_func）で、
// SRAM だけを触り、すぐ戻ること。
// 起動バナーの星が使う（Core 1 のアプリのループが詰まっても星を止めない）。NULL で外す
extern void (*volatile video_forced_start_hook)(void);
bool video_render_active(void); // 開始〜描画終了の間 true（強制開始を含む）
uint32_t video_frame_count(void);

// ---- フレームの tick（T4・2026-09-27）----
//
// 【なぜ要るか】フレームレートは周波数ごとに違う:
//   31kHz = 59.93 Hz / 24kHz = 56.43 Hz / 15kHz = 60.11 Hz。
// 「1フレームに1つ進める」書き方をすると、**周波数を変えた瞬間に速さが変わる**。
// アプリは下の API を通して「毎秒いくつ進めたいか」で書くこと。
//
// 例（毎秒 120 画素スクロールしたい）:
//     static uint32_t phase_q16;
//     phase_q16 += video_per_second_q16(120);
//     sx = phase_q16 >> 16;
uint32_t video_frame_period_us(void); // 1フレームの長さ（µs）
uint32_t video_frame_hz_q16(void);    // フレームレート（16.16 固定小数）
uint32_t video_per_second_q16(
    uint32_t per_sec); // 「毎秒 per_sec」の1フレームあたりの進み（16.16）
// アプリ時間の残り（強制開始の期限まで、µs）。表示期間中・期限を過ぎていれば 0
uint32_t video_app_us_left(void);

// 表示経路を作り直すとき（display_start）に開始状態を初期化する
void video_reset(void);
// ライン割り込みから毎ライン呼ぶ。期限の判定と、期限を過ぎたあとの自動開始を行う
void video_line_tick(uint32_t line);

void video_print_state(void);

// ---- 開始の期限 ----
// この表示ラインまでに「開始」が出ていなければ、描画が終わっていれば強制的に開始する。
// モードごとに持つ（初期値は全モード 500）。
extern uint16_t video_start_deadline_line[VGA_MODE_COUNT];

// ---- 描画側と共有する状態（render.c が参照・更新する）----
// 開始を出したフレーム数。フレーム f のペアに着手してよいのは f < video_start_seq のとき
extern volatile uint32_t video_start_seq;
// 描き終えたかは render.h の render_frame_done(f)（2026-10-16 にコアごとの video_core_frame_done[] から変えた）

// ---- 計測 ----
extern volatile uint32_t video_late_start; // 期限で強制開始した回数
extern volatile bool
    video_app_overrun; // 強制開始のあと、アプリがまだアプリ時間の仕事の中（描画は取得の間アプリのコアを待たせる。2026-10-17）
extern volatile uint32_t
    video_late_render; // 期限の時点で描画が終わっていなかった回数
extern volatile uint32_t
    video_carried_start; // そのうち、ライン 0 を越えてから開始した回数（ログでは late_render=全体/これ/下）
extern volatile uint32_t
    video_skipped_frames; // 開始のとき、表示し終えたフレームを飛ばした数
extern volatile uint32_t video_late_snap[3];
extern volatile uint32_t
    video_late_frame_starts; // 表示中のフレームの分の開始（遅れた開始）の数（ログでは late_render=全体/持ち越し/飛ばし/これ）
extern volatile uint32_t video_done_line_min;  // 描画終了時の表示ライン（最小）
extern volatile uint32_t video_done_line_max;  // 同（最大）
extern volatile uint32_t video_start_line_max; // 開始を出した表示ライン（最大）
extern volatile uint32_t
    video_wait_timeout; // video_wait_render_done() が上限で諦めた回数
extern volatile uint32_t
    video_refresh_max_us; // 1フレームのグリフ展開に要した最大時間(us)
extern volatile uint32_t video_refresh_cells; // 直近のフレームで展開したセル数

#endif
