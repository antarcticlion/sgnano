// m6502asm.h — sgas の 6502 / 65C02 バックエンドの入口（2026-12-15）
#ifndef SGAS_M6502ASM_H
#define SGAS_M6502ASM_H

#include <stdbool.h>

typedef enum { M6502_CPU_6502 = 0, M6502_CPU_65C02 = 1 } m6502_cpu_t;
typedef void (*m6502asm_error_fn)(const char *msg);

// 6502/65C02 の .s を組み、CP/M-65 再配置可能 .COM（既定）または --raw の
// フラットバイナリ（起点 0、.org で変更可）を out_path に書く。
bool m6502asm_assemble_file(const char *in_path, const char *out_path,
                            int cpu, bool raw, bool obj, m6502asm_error_fn errfn);

#endif
