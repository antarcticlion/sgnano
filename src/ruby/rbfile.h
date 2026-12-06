// Ruby のファイル操作のクラス（2026-10-11、SPEC_rubyfile.md）。IO・File・Dir・SystemCallError・Errno::*
#ifndef SGNANO_RUBY_RBFILE_H
#define SGNANO_RUBY_RBFILE_H

#include <stdbool.h>

struct VM;
// クラスとメソッドを定める（mrbc_init のあと、前置きを走らせる前）。cwd は始めのフォルダ（"A:/dir"）
bool rbfile_init(struct VM *vm, const char *cwd);
// 実行の終わり: 閉じていないファイルを書き出し、置き場を返す
void rbfile_finish(void);
// 前置き（Ruby のソース）。rbfile_init のあとでコンパイルして、利用者のプログラムより先に走らせる
extern const char rbfile_prelude[];
// 標準入力（いまは無い。弱いシンボルなので、ファイラーに行の入力を足すときに差し替える）
unsigned rb_stdin_read(unsigned char *buf, unsigned max);

#endif
