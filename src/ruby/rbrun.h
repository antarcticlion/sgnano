// Ruby のプログラムを走らせる（2026-10-11、SPEC_mruby.md）。ファイラーの Enter（.rb / .mrb）から。
// 開く・キー・描画はアプリ時間（filer.c から）、実行は開始後の長い仕事（filer_work から rb_work）
#ifndef SGNANO_RUBY_RBRUN_H
#define SGNANO_RUBY_RBRUN_H

#include <stdbool.h>
#include <stdint.h>
#include "video/screen.h"

// 書き出しの口（ファイラーのエディタと同じ形: path へ size バイトを pull から取って書く。終わったら done）
typedef bool (*rb_writer_t)(const char *path, uint32_t size,
                            uint32_t (*pull)(uint8_t *dst, uint32_t max),
                            void (*done)(bool ok, const char *why));

typedef struct {
    screen_mode_t
        mode; // 走らせる間の画面モード（初期値 SCREEN_TEXT = モード1。いまはモード1 だけ）
    const char *
        mrb_out; // NULL でなければ、走らせずにコンパイルだけして、このパスへバイトコードを書き出す（ファイラーの M）
    rb_writer_t writer; // 書き出しに使う口（mrb_out のとき）
    int argc; // 外部実行ファイル（SGX、2026-10-24）に渡す引数（argv[0] はファイルのパスで、その後ろに足す。4 つまで）
    const char *argv[4];
    bool
        popup; // ファイラーの画面を残し、その上の窓で走らせる（SGX だけ。コンテキストメニューの !。2026-11-16）
} rb_run_opts_t;

// ファイルを PSRAM へ読み込み、読み終わったら走らせる。false = 開けない（why に理由）
bool rb_open(const char *path, const char *name, uint32_t size,
             const rb_run_opts_t *opts, const char **why);
bool rb_popup(
    void); // いまのプログラムはファイラーの上の窓で走っている（SGX の run_context）
bool rb_open_sgcalc(
    const char *file,
    const char **why); // ファームに埋め込んだ SGCALC（2026-11-04）
bool rb_open_tracker(
    const char *file,
    const char **why); // ファームに埋め込んだ SGNO TRACKER（2026-11-04）
// 実行の状態（Machine の下回りが使う）を取る。初めての 1 回だけ取って返さない
bool rb_state_ensure(void);
bool rb_open_repl(const rb_run_opts_t *opts, const char **why);
bool rb_open_shell(
    const char **
        why); // シェル sgsh（2026-11-01、src/shell/）   // 対話（ファイルを読まない。2026-10-30）
bool rb_open_shell_script(
    const char *abs, const char *name,
    const char **
        why); // .CSH のスクリプトを sgsh で走らせる（2026-12-17）
// シェル sgsh の子（2026-11-24: 複数インスタンス対応。詳細は rbchild.h）
bool rb_active(void);
bool rb_app_time(
    void); // アプリ時間に毎フレーム。走らせている間（画面を持っている間）は true
void rb_key(
    int key); // 走らせている間のキー（ESC で止める・終わったら何かキーで戻る）
const char *rb_last_timing(void);
const char *rb_set_timing(
    bool compiled, uint32_t compile_us, bool ran,
    uint32_t
        run_us); // MicroPython の終わり: RSTAT の形と表示の言語の文を作り、表示の文を返す（2026-11-21）
bool rb_take_timing_note(
    char *out,
    unsigned
        n); // .sgx がふつうに終わってそのままファイラーへ戻ったとき、名前つきの時間を 1 度だけ渡す           // 最後に走らせたものの時間（"コンパイル 0.012 秒  実行 1.234 秒" など、無ければ ""。2026-10-25）
void rb_work(
    void); // 開始後（filer_work）: 読み込み終わっていれば走らせる（終わるまで戻らない。中で app_yield）

// 外部実行ファイル（SGX、2026-10-24）から: 走っているプログラムを止める・止める頼みを見る
bool rb_stop_requested(void);
void rb_request_stop(void); // 遠隔の RSTOP: ESC を受けるプログラムも止める
void rb_stop_point(void); // 止める頼みが来ていれば、ここで止める（戻らない）
unsigned rb_stdin_read(unsigned char *buf,
                       unsigned max); // 端末で 1 行打ってもらう

// rbtick.c
void rb_tick_start(void);
void rb_tick_stop(void);
extern volatile uint32_t rb_tick_feed_wd; // VM の枠ごとのビット（rbtick.c）
void rb_tick_feed_set(unsigned bit, bool on);
extern volatile uint32_t rb_tick_count;
extern volatile bool rb_want_run;

bool rb_shell_running(
    void); // シェル sgsh が走っている（子の Ruby に R を貸している間も。2026-11-06）
bool rb_shell_child_fg(void); // シェルが前景の子の言語を待っている

// 常駐モジュールをフラッシュへ下ろす使い手を数える（SGX・Ruby・Python。2026-12-05）
void rb_dynhold_begin(const char *who);
void rb_dynhold_end(void);
#endif
