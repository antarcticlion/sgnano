// sgnano の MicroPython の実行（2026-10-30）。ファイラーから REPL / .py を走らせる。
#ifndef SGNANO_PYTHON_PYRUN_H
#define SGNANO_PYTHON_PYRUN_H

#include <stdbool.h>
#include <stdint.h>
#include "ruby/rbterm.h"

bool py_open_repl(const char **why); // REPL を始める
bool py_open_file(const char *path, const char *name, uint32_t size,
                  const char **why); // .py を読んで走らせる
// シェル sgsh の子（2026-11-02）: cwd はシェルのいまのフォルダ。終わったら py_child_active が false になり、
// 画面は呼び手（シェル）が戻す。出力・入力は rbterm の sink を使う
typedef struct {
    const char *path; // 読むファイル（text / repl のときは NULL）
    uint32_t size;    // path の大きさ（stat の値）
    const char *text; // -c などのソース
    uint32_t text_len;
    const char *name; // sys.argv[0] と表示名
    const char *cwd;
    const char *const *argv; // sys.argv（argv[0] はプログラム名。4 つまで）
    int argc;
    bool repl;         // 引数なしの REPL
    bool compile_only; // -X compile-only
    bool repl_after;   // -i
    const rbterm_sink_t *
        sink; // 背景・パイプの段の行き先（py_task が始めに自分に結ぶ）。NULL なら全体の行き先（2026-11-06）
} py_child_opts_t;
// 複数インスタンス対応（2026-11-24）: py_open_child* はスロット番号（0..PY_MAX_INST-1）を返す（失敗は -1）。
// 終了後に py_child_code(id) で終了コードを取ったあと、py_child_release(id) でスロットを返す。
int py_open_child_ex(const py_child_opts_t *o, const char **why);
int py_open_child(const char *path, const char *name, uint32_t size,
                  const char *cwd, const char **why);
bool py_child_active(int id);
bool py_child_mode(
    void); // 直近の実行がシェルの子だった（ファイラー復帰の判定用）
void py_child_stop(int id);
void py_child_force_stop(
    int id);                   // 止まらない子のタスクを SIGKILL（2026-11-24）
bool py_child_suspend(int id); // 子のタスクを一時停止（MB_SIGSTOP。2026-11-24）
bool py_child_resume(
    int id); // 一時停止した子のタスクを再開（MB_SIGCONT。2026-11-24）
bool py_child_suspended(int id);
int py_child_code(int id);
void py_child_release(int id);
bool py_path_abs(const char *path, char *out,
                 unsigned n); // PY.cwd から絶対のパスへ（2026-11-13）
bool py_active(void);         // 走っている（REPL の待ちも含む）
void py_machine_app_time(void);
bool py_app_time(void); // アプリ時間: 端末を描く。true = まだ続く
void py_key(int key);   // ファイラーが届けたキー
void py_child_set_fg(
    int id); // シェルのフォアグラウンド Python 子スロット (-1 = なし)
bool py_has_fg_target(void); // キーを受け取るべき前景 Python がいるか

#endif
