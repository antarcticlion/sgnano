// x86asm.h — sgas の x86 バックエンドの入口（2026-12-15）
#ifndef SGAS_X86ASM_H
#define SGAS_X86ASM_H

#include <stdbool.h>

typedef enum { XASM_CPU_8086 = 0, XASM_CPU_186 = 1, XASM_CPU_286 = 2 } xasm_cpu_t;
typedef enum { XASM_FPU_NONE = 0, XASM_FPU_8087 = 1, XASM_FPU_287 = 2 } xasm_fpu_t;
typedef void (*x86asm_error_fn)(const char *msg);

// 16 ビット x86 の .s を組み、.COM（既定の起点 0x100）または --raw（起点 0）を
// out_path に書く。obj なら -c の ELF オブジェクト。cpu は XASM_CPU_*、fpu は XASM_FPU_*。エラーは errfn に渡す。
bool x86asm_assemble_file(const char *in_path, const char *out_path,
                          int cpu, int fpu, bool raw, bool obj, x86asm_error_fn errfn);

#endif
