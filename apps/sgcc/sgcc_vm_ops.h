/* sgcc_vm_ops.h — Z80/6502 向け小型実行時のスタック型バイトコード命令
 * 2026-12-16 (MIT License)
 * 命令は 1 バイトの命令番号＋即値。値は 4 バイト（リトルエンディアン）。
 * sgcc_soft_vm.c（コンパイラ側）と sgcc_soft_vm.c に埋め込む解釈器の両方が使う。
 */
#ifndef SGCC_VM_OPS_H
#define SGCC_VM_OPS_H
#define VM_OP_PUSH0      0
#define VM_OP_PUSH1      1
#define VM_OP_IMM8U      2
#define VM_OP_IMM8S      3
#define VM_OP_IMM16U     4
#define VM_OP_IMM16S     5
#define VM_OP_IMM32      6
#define VM_OP_DUP        7
#define VM_OP_DROP       8
#define VM_OP_LOAD8U     9
#define VM_OP_LOAD8S     10
#define VM_OP_LOAD16U    11
#define VM_OP_LOAD16S    12
#define VM_OP_LOAD32     13
#define VM_OP_STORE8     14
#define VM_OP_STORE16    15
#define VM_OP_STORE32    16
#define VM_OP_LADDR8     17
#define VM_OP_LADDR16    18
#define VM_OP_LLOAD8U    19
#define VM_OP_LLOAD8S    20
#define VM_OP_LLOAD16U   21
#define VM_OP_LLOAD16S   22
#define VM_OP_LLOAD32    23
#define VM_OP_LSTORE8    24
#define VM_OP_LSTORE16   25
#define VM_OP_LSTORE32   26
#define VM_OP_GADDR      27
#define VM_OP_ADD32      28
#define VM_OP_SUB32      29
#define VM_OP_MUL32      30
#define VM_OP_DIV32S     31
#define VM_OP_DIV32U     32
#define VM_OP_MOD32S     33
#define VM_OP_MOD32U     34
#define VM_OP_AND32      35
#define VM_OP_OR32       36
#define VM_OP_XOR32      37
#define VM_OP_SHL32      38
#define VM_OP_SHR32U     39
#define VM_OP_SAR32S     40
#define VM_OP_NEG32      41
#define VM_OP_NOT32      42
#define VM_OP_EQ32       43
#define VM_OP_NE32       44
#define VM_OP_LT32S      45
#define VM_OP_LT32U      46
#define VM_OP_LE32S      47
#define VM_OP_LE32U      48
#define VM_OP_ZEXT8      49
#define VM_OP_SEXT8      50
#define VM_OP_ZEXT16     51
#define VM_OP_SEXT16     52
#define VM_OP_BOOL       53
#define VM_OP_LNOT       54
#define VM_OP_JMP        55
#define VM_OP_JZ         56
#define VM_OP_JNZ        57
#define VM_OP_CALL       58
#define VM_OP_PUTCHAR    59
#define VM_OP_VASTART    60
#define VM_OP_RET        61
#define VM_OP_MEMCOPY    62
#endif
