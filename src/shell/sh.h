// sgsh: ファイラーから呼ぶシェル（2026-11-01）。csh のサブセット。
// ファームに組み込み、SG BASIC と同じく SGX のプログラムの段取り（関数の表・タスク・止め方）で走る（src/sgx/sgx.c の
// sgx_session_start_builtin、入口は sgsh_builtin_main）。メモリはすべて PSRAM（ヒープと 256KB のバックログ）。
// 画面は自前の端末（sh_term.c、VT220 の上位互換）で、テキスト面へ 1 セルずつ置く。
#ifndef SGNANO_SH_H
#define SGNANO_SH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sgx_api.h"

extern const sgx_api_t *SA;

// ---- メモリ（sh_mem.c）: PSRAM の 1 つの塊の中の素朴な先頭から探す確保 ----
bool sh_mem_init(uint32_t bytes);
bool sh_mem_open_pool(
    void *p,
    uint32_t bytes);     // 用意した置き場を使う（Kernel#system の一時的な文脈）
void sh_mem_close(void); // 一時的な文脈のヒープを返す
void *sh_alloc(size_t n); // 取れなければ NULL
void *sh_xalloc(
    size_t n); // 取れなければ「out of memory」でコマンドを打ち切る（sh_oom）
void sh_free(void *p);
void *sh_realloc(void *p, size_t n);
char *sh_strdup(const char *s);
char *sh_strndup(const char *s, size_t n);
uint32_t sh_mem_free_bytes(void);
uint32_t sh_mem_total_bytes(void);
void sh_sort(void *base, size_t n, size_t sz,
             int (*cmp)(const void *, const void *));
void sh_oom(void); // sh_main.c: 打ち切る（longjmp）

// ---- 伸びる文字列 ----
typedef struct {
    char *p;
    uint32_t n, cap;
    uint8_t spill; // `>` の行き先へ少しずつ出す（sh_spill.c。0 = しない）
} sbuf_t;
// 大きな出力をファイルへ逃がす（sh_spill.c）。begin した順の逆に end する
void sh_spill_begin(sbuf_t *b, const char *abs);
void sh_spill_begin_pipe(sbuf_t *b); // パイプの次の段へ渡す出力
void sh_spill(sbuf_t *b);            // sb_add から
void sh_spill_drop(sbuf_t *b);       // 一時のファイルを捨てる（sb_free から）
// 逃がしていたら、つないで行き先に置いて true。false なら呼び手が書く
bool sh_spill_end(sbuf_t *b, bool append, int *err);
unsigned sh_spill_mark(void); // 誤りで戻ったときに、途中のファイルを消す
void sh_spill_unwind(unsigned mark);
void sb_add(sbuf_t *b, const char *s, uint32_t n);
void sb_adds(sbuf_t *b, const char *s);
void sb_addc(sbuf_t *b, char c);
void sb_printf(sbuf_t *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void sb_free(sbuf_t *b);
const char *sb_str(sbuf_t *b); // 0 で終わる形（空でも ""）

// ---- 端末（sh_term.c）: VT220 の上位互換 ----
bool term_init(void);
void term_out(
    const char *s,
    uint32_t n); // バイト列（UTF-8 と VT220 のエスケープ列・C0 / C1 の制御）
void term_outs(const char *s);
void term_out_nolog(const char *s,
                    uint32_t n); // UART のログに写さない（行の編集の描き直し）
void term_outs_nolog(const char *s);
void term_flush(void); // 変わった行だけテキスト面へ
void term_force_redraw(void);
void term_set_ext_out(void (*fn)(void *user, const char *s, uint32_t n,
                                 bool err),
                      void *user);
void term_headless_init(void);
unsigned term_rows(void);
unsigned term_cols(void);
void term_cursor_pos(unsigned *row, unsigned *col);
void term_goto(unsigned row, unsigned col);
void term_erase_below(void); // カーソルから画面の終わりまで消す
void term_scroll_up_bottom(
    void); // カーソルを最下行に置いて 1 行送る（上の行はバックログへ）
void term_clear_to_backlog(
    void); // 画面の中身をバックログへ送ってから消す（clear）
bool term_alt_enter(void); // 代替画面へ入る（現在の画面・カーソルを退避）
void term_alt_leave(void); // 代替画面から戻る（退避した画面・カーソルを復元）
void term_view_scroll(
    int lines); // バックログを見る（正で過去へ）。0 に戻すのは term_view_reset
void term_view_reset(void);
bool term_view_active(void);
unsigned term_backlog_lines(void);
unsigned term_cell_width(uint32_t cp); // 1 か 2（フォント ROM で決まる）
void term_reply(const char *s); // 端末からの答え（DSR・DA）。キーの先読みに積む

// ---- キー（sh_edit.c）----
int sh_key(bool wait); // 次のキー（先読み・端末の答えを先に）。無ければ -1
void sh_unget_keys(const char *s); // 先読みへ積む
bool sh_poll_intr(void);           // Ctrl-C が来たか（ほかのキーは先読みへ）
bool sh_take_susp(void); // Ctrl-Z が来たか（1 度だけ取る。2026-11-24）

// ---- 行の編集と履歴（sh_edit.c）----
bool edit_init(void); // 作業場を PSRAM のヒープから取る（sh_mem_init のあと）
// 戻り値: 長さ、Ctrl-D（空の行）なら -1、Ctrl-C なら -2
int edit_line(const char *prompt, char *buf, unsigned max, bool use_history);
void hist_add(const char *line);
unsigned hist_count(void);
unsigned hist_first_number(void);          // いちばん古い項目の番号（1 から）
const char *hist_get_number(unsigned num); // 番号の項目（無ければ NULL）
void hist_clear(void);
void hist_load(const char *path);
void hist_save(const char *path, unsigned keep);

// ---- 補完のための口（sh_main.c が持つ）----
typedef void (*sh_name_fn)(const char *name, bool is_dir, void *user);
void sh_complete_commands(const char *prefix, sh_name_fn fn, void *user);
bool sh_resolve(const char *path, char *out,
                unsigned max); // 絶対パスへ（"S:/dir/x"）
bool sh_find_path(
    const char *name, char *abs,
    unsigned max); // $path / PATH からコマンドを探す（2026-11-02）
bool sh_list_dir(const char *abs_dir, sh_name_fn fn, void *user);

#endif
