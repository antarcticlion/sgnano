// ブート自動起動（2026-11-07、ユーザー指示）。S:/SystemSettings/Startup.cfg を読み、
// 指定された .sgx / .rb / .mrb などをファイラーと同じ道（filer_run_ruby_args）で 1 回だけ起動する。
//
// 設定の書き方:
//   path = S:/bin/XSYS35.SGX
//   args = S:/bin -kiosk
//   enabled = 1            （省略時 1。0 で自動起動しない）
//   # 行の頭が # の行は注釈。args は空白区切りで 4 個まで。
//
// 読むのは filer_work（アプリ時間）だけ。起動はファイラータスクの最初のフレームで 1 回だけ。
// 起動中にキーを押した（バナーを飛ばした）ときは fstartup_skip() でキャンセルする。
#ifndef SGNANO_FILER_FSTARTUP_H
#define SGNANO_FILER_FSTARTUP_H

#include <stdbool.h>

void fstartup_start(void); // 起動時（filer_init）。次の filer_work で設定を読む
bool fstartup_want(void);  // filer_work が見る
void fstartup_work(
    void); // S:/SystemSettings/Startup.cfg を読む（rbfs。FB を隠す）
bool fstartup_try(void);  // ファイラータスクの最初のフレームで 1 回だけ起動する
void fstartup_skip(void); // 起動をキャンセルする（バナー中のキー入力など）

#endif
