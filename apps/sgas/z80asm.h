// z80asm.h — sgas の Z80 バックエンドの入口（2026-12-15）
#ifndef SGAS_Z80ASM_H
#define SGAS_Z80ASM_H

#include <stdbool.h>

typedef void (*z80asm_error_fn)(const char *msg);

// Z80 の .s を組み、CP/M-80 .COM（既定の起点 0x100）または --raw の
// フラットバイナリ（起点 0、.org で変更可）を out_path に書く。obj なら -c の ELF オブジェクト。
bool z80asm_assemble_file(const char *in_path, const char *out_path, bool raw, bool obj,
                          z80asm_error_fn errfn);

#endif
