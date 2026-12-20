// sgas_pp.h — sgas の x86・6502・Z80・68000 の前処理（.include と .macro）。2026-12-18
#ifndef SGAS_PP_H
#define SGAS_PP_H

#include <stdbool.h>

typedef void (*sgas_pp_error_fn)(const char *msg);

// path を読み、.include を差し込み .macro を展開した文字列を返す（呼び手が free）。
// どちらも無ければ読んだまま。開けなければ NULL（*reported = false）、前処理の誤りは
// err で知らせて NULL（*reported = true）
char *sgas_pp_load(const char *path, sgas_pp_error_fn err, bool *reported);
// .include だけを差し込む（M33。.macro は sgas.c が扱う）
char *sgas_pp_load_include(const char *path, sgas_pp_error_fn err, bool *reported);

#endif
