// Ruby の出力の端末（2026-10-11、SPEC_mruby.md）。テキスト面の上 RBTERM_ROWS 行を、下から上へ流れる端末にする。
// 書くのは Ruby の実行の中（アプリ時間の外）で、行の環（PSRAM）に溜めるだけ。テキスト面へ写すのはアプリ時間（rbterm_draw）
#ifndef SGNANO_RUBY_RBTERM_H
#define SGNANO_RUBY_RBTERM_H

#include <stdbool.h>
#include <stdint.h>

#define RBTERM_ROWS                                                            \
    28u // 端末の既定の行数（0〜27。28 行目は空き、29 行目は状態）
#define RBTERM_RING                                                            \
    30u // 環の大きさ。SGX_F_FULL_TEXT のアプリは 30 行すべてを使う
#define RBTERM_DEFAULT_ATTR 0x0Fu // 初めの属性: 明るい白・黒地（TATTR(15, 0)）

// 出力・入力の行き先（2026-11-02、シェル sgsh から言語を走らせるための口）。
// out が立っている間は、rbterm_write / rbterm_write_err は画面へ描かず out を呼ぶ。
// in が立っている間は、rb_stdin_read / sgnano_py_key_read は in から読む（0 = 終わり）。
typedef void (*rbterm_out_fn)(const char *s, unsigned n, bool is_err,
                              void *user);
typedef int (*rbterm_in_fn)(unsigned char *buf, unsigned max,
                            void *user); // 読んだバイト数、0 = 終わり
void rbterm_set_sink(rbterm_out_fn out, rbterm_in_fn in, void *user);
bool rbterm_sink_active(void); // out が立っている
bool rbterm_sink_has_in(void); // in が立っている
int rbterm_sink_read(unsigned char *buf,
                     unsigned max); // -1 = in が無い、0 = 終わり

// タスクごとの行き先（パイプラインの段・背景の仕事ごとに出力を分ける。2026-11-03）。
// 【2026-11-06】子を始める口（rb_child_opts_t・py_child_opts_t・sgx_spawn_*）に行き先を渡し、子のタスクの入口
// （rb_task / py_task / sgx の task_entry）が自分に結ぶ。以前は予約を先着順で取っていて、言語の違う段が並ぶと
// 子の起動の順しだいで行き先が入れ替わり得た
typedef struct rbterm_sink {
    rbterm_out_fn out;
    rbterm_in_fn in;
    void *user;
} rbterm_sink_t;
struct mb_task;
void rbterm_bind_task(const struct mb_task *task, rbterm_out_fn out,
                      rbterm_in_fn in, void *user);
void rbterm_unbind_task(const struct mb_task *task);
void rbterm_clear_task_sinks(void);

bool rbterm_open(void); // 行の環を PSRAM に取る（false = 取れない）
void rbterm_close(void);
bool rbterm_is_open(
    void); // 開いている（シェルの子は開いている写しを借りる。2026-11-15）
void rbterm_write(
    const char *s,
    unsigned n); // UTF-8。改行・タブ・80 桁での折り返し。UART のログにも出す
void rbterm_write_err(
    const char *s,
    unsigned n); // 誤りの知らせ（sink があれば is_err = true で渡す）
void rbterm_puts(const char *s);
void rbterm_puts_err(const char *s);
void rbterm_echo(
    const char *s,
    unsigned
        n); // 画面だけ（UART のログに出さない。打っている行・カーソルの表示）
void rbterm_back(
    void); // 最後の 1 文字を消す（行の頭なら前の行の最後。2026-10-16、gets の行の入力）
void rbterm_draw(void); // アプリ時間: 変わった行だけテキスト面へ
// 属性と位置（2026-10-16、Machine.text_attr など）。属性は video/text.h の TATTR_*（位置の印は付けない）
uint32_t rbterm_attr(void); // いまの属性（puts・print で書く字に付く）
void rbterm_set_attr(uint32_t a);
void rbterm_locate(unsigned x,
                   unsigned y); // カーソル（0〜79, 0〜rbterm_rows()-1）
void rbterm_cursor(unsigned *x, unsigned *y);
void rbterm_clear(uint32_t a); // 全部を空白（属性 a）にしてカーソルを左上へ
unsigned
rbterm_put_at(unsigned x, unsigned y, const char *s, unsigned n,
              uint32_t a); // カーソルを動かさずに置く（折り返さない）。使った桁
bool rbterm_cell(unsigned x, unsigned y, uint16_t *code,
                 uint32_t *a); // セルの字のコードと属性
bool rbterm_set_cell_attr(
    unsigned x, unsigned y,
    uint32_t a); // 字はそのまま、属性だけ（倍角の印は残す）
void rbterm_redraw_all(void);
void rbterm_capture(void);
// 端末に書いた字を buf に控える（シェルの前景の SGX。2026-11-16）。end は控えた長さ（あふれたら後ろの size バイト）
void rbterm_capture_begin(char *buf, unsigned size);
unsigned rbterm_capture_end(
    bool *
        overflow); // いまのテキスト面を写しへ取り込む（ファイラーの上の窓で走らせるとき。2026-11-16）
bool rbterm_set_cell_raw(
    unsigned x, unsigned y, uint16_t code,
    uint32_t a); // 字と属性をそのまま（IME の窓の下を戻す）
void rbterm_set_cursor_hint(
    int x, int y); // IME を置く位置（シェルの端末のカーソル。x < 0 で取り消し）
void rbterm_ime_cursor(
    unsigned *x,
    unsigned *y); // IME を置く位置（知らせが無ければ端末のカーソル）
void rbterm_set_rows(
    unsigned
        n); // 端末の行数（1〜RBTERM_RING。既定 28、画面モード 7 は 25、2026-10-23）
unsigned rbterm_rows(void);

#endif
