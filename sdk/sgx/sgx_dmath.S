// 倍精度の計算をファームの DCP（倍精度のコプロセッサ）の版へ向け直す（2026-10-25、ABI 1.1、docs/sgx_abi.md）。
// コンパイラが出す __aeabi_dadd などと、sqrt・sin などを --wrap でここへ（sgx.cmake）。表（__sgx_dtab、sgx_libc.c が API の double_funcs から入れる）
// の関数へそのまま飛ぶ（r0-r3・スタックの引数も戻り値・比べの印も、そのまま渡る）。壊すのは ip（r12）だけ。
// 【2026-12-18】表が無いとき（ABI 1.1 より前のファーム）の素の版（__real_*）への逃げ道を外した。逃げ道が
// libm・libgcc の倍精度をまるごと（約 30KB）すべての SGX に引き込んでいた。いまのファームは 4.0 より前の
// プログラムを読まず（SGX_ABI_COMPAT_MAJOR）、表はいつもある（無ければ sgx_libc_init が止める）
    .syntax unified
    .cpu cortex-m33
    .thumb

    .macro sgx_df name, idx
    .section .text.__wrap_\name, "ax"
    .global __wrap_\name
    .type __wrap_\name, %function
    .thumb_func
__wrap_\name:
    ldr     ip, 2f
    ldr     ip, [ip]
    ldr     ip, [ip, #(\idx * 4)]
    bx      ip
    .p2align 2
2:  .word   __sgx_dtab
    .endm

#define SGX_DF(n) sgx_df n, SGX_DF_IDX ; .set SGX_DF_IDX, SGX_DF_IDX + 1 ;
    .set SGX_DF_IDX, 0
#include "sgx_dfuncs.inc"
// C の関数（文字列・64 ビットの割り算・単精度の三角関数・ヒープ）も同じ形で（ABI 5.49、2026-12-19）
#define SGX_DFR(n) SGX_DF(n)
#include "sgx_cfuncs.inc"
