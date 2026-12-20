// 外部実行ファイル（SGX）を読み込んで走らせる（2026-10-24、docs/sgx_abi.md）。実行の段取り（画面・キー・端末）は Ruby と共通（src/ruby/rbrun.c）。
// 像は再配置できる（PSRAM のアリーナのどこにでも置く）。ファイラーから走らせたもの（番号 0）が spawn でほかのプログラムを、task_create でタスクを足せる
#ifndef SGNANO_SGX_SGX_H
#define SGNANO_SGX_SGX_H

#include <stdbool.h>
#include <stdint.h>

// 最後に cpu_guess で決まった「CPU と形式」の名前（例 "x86 DOS"）。無ければ NULL
void sgx_cpu_format_clear(void);
const char *sgx_cpu_format(void);
bool sgx_is_image(const uint8_t *p, uint32_t n); // SGX の像か（見出しの印）
// 走らせる（アプリのタスク）: 像（img、PSRAM の読み込み先でよい。写すので返してよい）を置いて番地を直し、入口のタスクを作る。NULL = できた
const char *sgx_session_start(const uint8_t *img, uint32_t n, const char *path,
                              const char *dir, int argc,
                              const char *const *argv, char *name,
                              unsigned name_n);
// ファイルの .sgx を、丸ごと読まずに置き場へ直に読んで走らせる（2026-11-06。abs は絶対パス、dir はプログラムのフォルダ）
const char *sgx_session_start_file(const char *abs, const char *dir, int argc,
                                   const char *const *argv, char *name,
                                   unsigned name_n);
bool sgx_session_alive(
    void); // 入口のプログラムが走っている（終わったタスクを片づける）
void sgx_force_stop(
    void); // 止める頼みに答えないとき、タスクに SIGKILL（2026-10-31）
// ファームに組み込んだプログラム（sgbasic）を SGX と同じ段取りで（2026-10-31）。entry は sgx_entry_t の形
const char *
sgx_session_start_builtin(int (*entry)(const void *api, int argc, char **argv),
                          const char *title, uint32_t stack, uint32_t flags,
                          const char *path, const char *dir, int argc,
                          const char *const *argv);
// シェル sgsh の子（2026-11-02）: いまの session に組み込みプログラムを足す。終わったら sgx_prog_release で項番を返す
// sink: 背景・パイプの段の行き先（入口のタスクが始めに自分に結ぶ。NULL なら全体の行き先。2026-11-06）
struct rbterm_sink;
int sgx_spawn_image(const uint8_t *img, uint32_t n, const char *title,
                    const char *dir, int argc, const char *const *argv,
                    const struct rbterm_sink *sink);
int sgx_spawn_builtin(int (*entry)(const void *api, int argc, char **argv),
                      const char *title, uint32_t stack, uint32_t flags,
                      const char *path, const char *dir, int argc,
                      const char *const *argv, const struct rbterm_sink *sink);
int sgx_spawn_program(const char *path, const char *dir, int argc,
                      const char *const *argv,
                      const struct rbterm_sink *sink); // .sgx の子（段 4）
bool sgx_prog_alive(int id);
int sgx_prog_code(int id);
void sgx_prog_stop(int id);
void sgx_prog_force_stop(
    int id); // 止める頼みに答えない子のタスクだけを SIGKILL（シェルは残す）
bool sgx_prog_suspend(int id); // 子のタスクを一時停止（MB_SIGSTOP。2026-11-24）
bool sgx_prog_resume(
    int id); // 一時停止した子のタスクを再開（MB_SIGCONT。2026-11-24）
bool sgx_prog_suspended(int id);
void sgx_prog_release(int id);
int sgx_session_code(void); // 入口のプログラムの終わりの値
void sgx_session_end(
    void); // 後片づけ: ほかのプログラム・タスクも止めて、取ったものを全部返す
bool sgx_app_time(
    void); // 走っている間のアプリ時間（2 枚の面を写す・PCM を混ぜる）
bool sgx_active(
    void); // 走っている（遠隔コマンド・LAN・USB の作り直しを控える）
int sgx_current_program_id(void); // いまのタスクのプログラム番号（無ければ -1）
uint32_t sgx_flags(void);         // 入口のプログラムの SGX_F_*
bool sgx_full_text(void); // 入口のプログラムが SGX_F_FULL_TEXT を使う（30 行）
bool sgx_net_active(
    void); // Socket / TLS を使っている（この間だけ LAN のタスクを動かす。2026-10-30）
// シェルからの頼み（ABI 3.4）: シェルが終わったら、このファイラーで tracker を開く。true = 頼みがあった
bool sgx_take_tracker_request(char *out, unsigned n);
void sgx_stop_point(
    void); // 止める頼みが来ていれば、呼んだ SGX のタスクを止める（rbrun の待つ所から）

// ファームの中の行の読み手の IME（2026-11-15、sgx.c）: キーを先に渡す（1 = IME が使った）、下を控えて端末のカーソルに描く・戻す
int sgx_ime_key(int key, char *commit, unsigned n);
bool sgx_fb_borrowed(
    void); // プログラムが fb_borrow / fb_lend_spare で FB のページを借りている（2026-11-17）
bool sgx_ime_on(void);
bool sgx_ime_composing(void);
void sgx_ime_draw_saved(uint32_t attr);
void sgx_ime_undraw(void);

#endif
