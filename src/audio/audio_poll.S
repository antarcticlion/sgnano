// PIO の TX FIFO 枯渇（FDEBUG の TXSTALL）を数える（2026-11-19、fix/audioasm）。
//
// C 版は audio.c の audio_poll_fifo()。C のままだと、voice_count が実行時の値で
// pio が volatile なため GCC がループを 6 回ぶん展開し、508 バイトになっていた。
// ここでは voice 0..3（PIO1）と 4..5（PIO2）を展開し、枯渇していない common case を
// 「ldr / tst / beq」の 3 命令にする。数えるのは TX FIFO が空で SM が止まった回数
// （FDEBUG の TXSTALL は書くと消える）。500µs ごとに 1 回だけ呼ばれる。
// 実装は SRAM（.time_critical）。r0-r3 だけを使う葉関数。
    .syntax unified
    .cpu cortex-m33
    .thumb

#include "audio/sndmgr_layout.h"

// r0 = pio、r1 = &audio_fifo_stalls[0]、r2 = 一時、r3 = voice_count
    .macro  poll_one bit, off
    ldr     r2, [r0, #SND_PIO_FDEBUG]
    tst     r2, #\bit
    beq     9f
    ldr     r2, [r1, #\off]
    adds    r2, r2, #1
    str     r2, [r1, #\off]
    movs    r2, #\bit
    str     r2, [r0, #SND_PIO_FDEBUG]  // TXSTALL は書くと消える
9:
    .endm

    .section .time_critical.audio_poll_fifo, "ax", %progbits
    .global audio_poll_fifo
    .type   audio_poll_fifo, %function
    .thumb_func
audio_poll_fifo:
    ldr     r3, =audio_voice_count_value
    ldr     r3, [r3]
    cmp     r3, #0
    beq     2f
    ldr     r1, =audio_fifo_stalls
    ldr     r0, =SND_PIO1_BASE

    poll_one 0x01000000, 0
    cmp     r3, #1
    bls     2f
    poll_one 0x02000000, 4
    cmp     r3, #2
    bls     2f
    poll_one 0x04000000, 8
    cmp     r3, #3
    bls     2f
    poll_one 0x08000000, 12
    cmp     r3, #4
    bls     2f

    ldr     r0, =SND_PIO2_BASE
    poll_one 0x01000000, 16
    cmp     r3, #5
    bls     2f
    poll_one 0x02000000, 20
2:  bx      lr
    .size   audio_poll_fifo, . - audio_poll_fifo
