// mruby/c とコンパイラ（mruby-compiler2 + Prism）の中核（2026-10-11、SPEC_mruby.md）。
// 本体（src/ruby/rbrun.c）とホスト試験（scripts/host_ruby）の両方で使う。メモリは呼び手が渡す（本体では PSRAM）
#ifndef SGNANO_RUBY_RBCORE_H
#define SGNANO_RUBY_RBCORE_H

#include <stdbool.h>
#include <stdint.h>

// 記号の表の大きさ（バイト）。rb_core_init に渡す場所の大きさ
unsigned rb_core_symtab_bytes(void);

// mruby/c を初期化する。heap はヒープ（VM とコンパイラが使う）、symtab は記号の表（rb_core_symtab_bytes() バイト）。
// 実行のたびに呼ぶ（前のプログラムの名残を消す）
void rb_core_init(void *heap, uint32_t heap_bytes, void *symtab);

// RITE のバイトコードか（先頭 8 バイトが "RITE0400"）
bool rb_is_mrb(const uint8_t *p, uint32_t len);

// ソースをコンパイルする。成功ならバイトコード（ヒープの中。rb_free で返す）と長さ。失敗なら NULL で、err に理由（1 行目の誤り）
uint8_t *rb_compile(const char *src, uint32_t len, uint32_t *mrb_len, char *err,
                    unsigned errn);

// バイトコードからタスクを作る。false = 読めない（err に理由）。実行は mrbc_run()（呼び手が回す）
bool rb_load(const uint8_t *mrb, char *err, unsigned errn);

void rb_free(void *p);

// バイトコードをスケジューラを通さずにその場で走らせる（前置きのため）。false = 読めない・例外（err に理由）
bool rb_run_now(const uint8_t *mrb, char *err, unsigned errn);

#if SGNANO_RUBY_MRUBY
// mruby 版（試作、2026-10-16、mrb/rbcore_mrb.c）: タスクが終わるまで回す（mruby/c の mrbc_run の代わり）・消す・tick
bool rb_vm_run(void); // false = 捕まえられなかった例外で終わった（2026-11-15）
void rb_core_cleanup(void);
void rb_core_abandon(void); // 壊れたヒープを mrb_close せずに返す（2026-11-05）
void rb_core_abandon_slot(
    int slot); // 指定スロットの VM を外部から回収（SIGKILL 後。2026-11-24）
bool rb_core_heap_corrupt(void); // 直前の rb_heap_stat が壊れたブロックを見た
void rb_vm_tick(void);
bool rb_core_files_init(const char *cwd, char *err,
                        unsigned errn); // ファイル操作の始め（いまのフォルダ）
void rb_core_set_argv(int argc,
                      const char *const *argv); // ARGV（mruby 版、2026-11-02）
// REPL（2026-10-30）: 1 行（または続きを溜めた複数行）をコンパイルして走らせる。false = 構文の誤り（err に理由、
// *more が true なら「まだ終わっていない」ので次の行を足す）。走らせた結果と例外は端末へ出す
bool rb_repl_eval(const char *src, uint32_t len, bool *more, char *err,
                  unsigned errn);
// ヒープの最小値をスクリプトから上げる（2026-11-03）。戻り値は確保できた合計
uint32_t rb_core_heap_reserve(uint32_t bytes);
uint32_t rb_core_heap_total(void);
uint32_t rb_core_heap_free(void);
uint32_t rb_core_heap_min(void);
#endif

// ヒープの使い方（合計・使用中・空き・断片の数）
void rb_heap_stat(uint32_t *total, uint32_t *used, uint32_t *free_,
                  uint32_t *frags);

#endif
