// m68kasm.h — sgas の 68000 バックエンドの入口（2026-12-15）
#ifndef SGAS_M68KASM_H
#define SGAS_M68KASM_H

#include <stdbool.h>

typedef void (*m68kasm_error_fn)(const char *msg);

// 68000 の .s を組み、フラットバイナリ（起点 0、.org で最初の起点を変更）を
// out_path に書く。--raw と同じ形。
// obj: 0 = しない、1〜4 = -c の ELF オブジェクト（フラット・Human68k・CP/M-68K・OS-9）
bool m68kasm_assemble_file(const char *in_path, const char *out_path,
                           bool raw, int obj, m68kasm_error_fn errfn);

#endif
