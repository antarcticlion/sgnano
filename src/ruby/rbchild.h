// シェル sgsh から mruby の子を走らせるための軽い口（2026-11-02、PLAN_shell_lang.md 段 4）。
// rbrun.h は video/screen.h（pico のヘッダ）を読むので、シェルからはこのヘッダだけを使う。
#ifndef SGNANO_RUBY_RBCHILD_H
#define SGNANO_RUBY_RBCHILD_H

#include <stdbool.h>
#include <stdint.h>
#include "ruby/rbterm.h"

typedef struct {
    const char *path; // 読むファイル（text / repl のときは NULL）
    uint32_t size;    // path の大きさ（stat の値）
    const char *text; // -e などのソース（path の代わり）
    uint32_t text_len;
    const char *name; // 表示名（NULL なら path の名前）
    const char *cwd;  // 子のいまのフォルダ
    const char
        *out_path; // compile_only の書き出し先（NULL なら path から .mrb）
    const char *const *argv; // ARGV（argv[0] はプログラム名。4 つまで）
    int argc;
    bool repl;         // REPL（mirb）
    bool check_only;   // コンパイルだけして Syntax OK（-c）
    bool compile_only; // バイトコードを out_path へ（mrbc）
    const rbterm_sink_t *
        sink; // 背景・パイプの段の行き先（子のタスクが始めに自分に結ぶ）。NULL なら全体の行き先（2026-11-06）
} rb_child_opts_t;

// 複数インスタンス対応（2026-11-24）: rb_child_open_ex はスロット番号（0..RB_CHILD_MAX-1）を返す（失敗は -1）。
// 終了後に rb_child_code(id) / rb_child_take_output(id, ...) で結果を取ったあと、rb_child_release(id) でスロットを返す。
int rb_child_open_ex(const rb_child_opts_t *o, const char **why);
bool rb_child_active(int id);
void rb_child_stop(int id);
void rb_child_force_stop(
    int id);                   // 止まらない子のタスクを SIGKILL（2026-11-24）
bool rb_child_suspend(int id); // 子のタスクを一時停止（MB_SIGSTOP。2026-11-24）
bool rb_child_resume(
    int id); // 一時停止した子のタスクを再開（MB_SIGCONT。2026-11-24）
bool rb_child_suspended(int id);
int rb_child_code(int id);
void rb_child_release(int id);
void rb_shell_child_busy(bool on);
bool rb_take_shell_child_stop(void);
bool rb_take_shell_child_susp(void);
void rb_shell_post_stop(void);
void rb_shell_post_susp(void);
void rb_child_set_fg(int id); // Ctrl-Z（0x1A）を 1 度だけ取る（2026-11-24）
void rb_child_reset_stop(void);
bool rb_child_take_output(int id, const char **path, uint8_t **buf,
                          uint32_t *len); // mrbc の結果
void rb_child_output_done(int id);

#endif
