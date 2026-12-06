// 音の標本周期の割り込み（snd_tick_isr）のアセンブラ版（2026-11-19、fix/audioasm）。
//
// C 版は sndmgr.c の snd_tick_isr()。GCC は snd_apply をまるごと展開し、1292 バイトに
// なっていた。ここでは
//   - タイマーの再装填・snd_ticks++・audio_poll_fifo()（asm）・snd_tick_drain()（C、cold）
//   - 4 声ぶんのエンベロープ（snd_env_step を展開）
//   - レベル→Q8 の表引きと audio_gain_q15()（C）          … ゲイン
//   - 波形・パン・音量段の切り替えの判定と audio_set_*()（C）
// を受け持つ。波形の生成そのもの（32 標本）は audio.c の C のまま呼ぶ。
//
// DSP 命令: ゲインの「レベル + ベロシティ + マスター」を PKHBT で 2 つの halfword に
// まとめ、SMLAD で 1 命令で足す（C の 3 回の 32bit 加算と同じ値になる）。
//
// レジスタ（r4-r11 は保存する）:
//   r4 = i、r5 = &snd_ch[i]、r6 = n_ch、r7 = wave、r8 = ゲイン、
//   r9 = lvl_steps_q8、r10 = &snd_switches、r11 = 0x00010001（SMLAD の +1）
//   [sp] = audio_set_voice_lr_gain の第 5 引数、[sp+4] = master_q8
//
// 割り込みの入口・出口は AAPCS に合わせる。スタックは 8 バイト境界に保つ。
    .syntax unified
    .cpu cortex-m33
    .thumb

#include "audio/sndmgr_layout.h"

    .section .time_critical.snd_tick_isr, "ax", %progbits
    .global snd_tick_isr
    .type   snd_tick_isr, %function
    .thumb_func
snd_tick_isr:
    push    {r4-r11, lr}
    sub     sp, sp, #12                 // 8 バイト境界。[sp] と [sp+4] を使う

    // timer0_hw->intr = 1 << TICK_ALARM
    ldr     r0, =SND_TIMER0_BASE
    movs    r1, #SND_TICK_ALARM_BIT
    str     r1, [r0, #SND_TIMER_INTR]

    // now = timer0_hw->timerawl
    // tick_next += 500; if ((int32_t)(tick_next - now) < 20) tick_next = now + 500;
    ldr     r2, [r0, #SND_TIMER_TIMERAWL]
    ldr     r3, =snd_tick_next
    ldr     r1, [r3]
    add     r1, r1, #SND_TICK_US
    subs    r12, r1, r2
    cmp     r12, #SND_TICK_LATE_US
    it      lt
    addlt   r1, r2, #SND_TICK_US       // 遅れたら追いかけない
    str     r1, [r3]
    str     r1, [r0, #SND_TIMER_ALARM2]

    // snd_ticks++
    ldr     r3, =snd_ticks
    ldr     r1, [r3]
    adds    r1, r1, #1
    str     r1, [r3]

    // audio_poll_fifo(); snd_tick_drain();
    bl      audio_poll_fifo
    bl      snd_tick_drain

    // if (!enabled || audio_stream_active()) return;
    ldr     r3, =snd_enabled
    ldrb    r1, [r3]
    cmp     r1, #0
    beq     .Ldone
    bl      audio_stream_active
    cmp     r0, #0
    bne     .Ldone

    // r4 = i, r5 = &ch[i], r6 = n_ch, r8 = master（このあと g）、r9 = lvl、r10 = &snd_switches
    ldr     r3, =snd_n_ch
    ldr     r6, [r3]
    cmp     r6, #0
    beq     .Ldone
    ldr     r5, =snd_ch
    ldr     r3, =snd_master_q8
    ldrsh   r3, [r3]
    str     r3, [sp, #4]                // master_q8 は毎声で使うのでスタックに
    ldr     r3, =snd_lvl_steps_q8
    ldr     r9, [r3]
    ldr     r10, =snd_switches
    movw    r11, #0x0001
    movt    r11, #0x0001                // 0x00010001
    movs    r4, #0

.Lvoice_loop:
    // if (audio_stream_active_voice(i)) continue;
    mov     r0, r4
    bl      audio_stream_active_voice
    cmp     r0, #0
    bne     .Lnext_voice

    // if (mode != WT && mode != NOISE && mode != PCM) continue;
    // WT(0) と PCM(1) はそのまま下へ。NOISE(3) は遠くの .Lmode_high で受ける
    // （C の cmp #1; bhi と同じで、いちばん多い WT の道を 2 命令にする）。
    ldrb    r1, [r5, #SND_CH_MODE]
    cmp     r1, #1
    bhi     .Lmode_high

.Lmode_ok:
    // snd_env_step(&s->env)
    ldrb    r1, [r5, #SND_CH_ENV_PHASE]
    cmp     r1, #SND_PH_ATTACK_
    beq     .Lenv_attack
    cmp     r1, #SND_PH_DECAY_
    beq     .Lenv_decay
    cmp     r1, #SND_PH_RELEASE_
    beq     .Lenv_release
    b       .Lenv_done

.Lenv_attack:
    // if (SND_LEVEL_MAX - level <= att_inc) { level = MAX; phase = DECAY; } else level += att_inc;
    ldr     r2, [r5, #SND_CH_ENV_LEVEL]
    ldr     r3, [r5, #SND_CH_ENV_ATT_INC]
    mov.w   r12, #SND_LEVEL_MAX_Q16
    subs    r12, r12, r2
    cmp     r12, r3
    bhi     .Lattack_add
    mov.w   r2, #SND_LEVEL_MAX_Q16
    str     r2, [r5, #SND_CH_ENV_LEVEL]
    movs    r1, #SND_PH_DECAY_
    strb    r1, [r5, #SND_CH_ENV_PHASE]
    b       .Lenv_done
.Lattack_add:
    add     r2, r2, r3
    str     r2, [r5, #SND_CH_ENV_LEVEL]
    b       .Lenv_done

.Lenv_decay:
    // if (level <= sus_level) { level = sus; phase = SUSTAIN; }
    // else { d = dec_unit / decay_div(level >> 16); if (level - sus <= d) { level = sus; phase = SUSTAIN; } else level -= d; }
    ldr     r2, [r5, #SND_CH_ENV_LEVEL]
    ldr     r3, [r5, #SND_CH_ENV_SUS_LEVEL]
    cmp     r2, r3
    bls     .Ldecay_sus
    lsr     r12, r2, #16
    bl      .Ldecay_div                 // r1 = 除数。r3（sus）は保存される
    ldr     r0, [r5, #SND_CH_ENV_DEC_UNIT]
    udiv    r0, r0, r1                  // d
    subs    r1, r2, r3
    cmp     r1, r0
    bls     .Ldecay_sus
    subs    r2, r2, r0
    str     r2, [r5, #SND_CH_ENV_LEVEL]
    b       .Lenv_done
.Ldecay_sus:
    str     r3, [r5, #SND_CH_ENV_LEVEL]
    movs    r1, #SND_PH_SUSTAIN_
    strb    r1, [r5, #SND_CH_ENV_PHASE]
    b       .Lenv_done

.Lenv_release:
    // d = rel_unit / decay_div(level >> 16); if (level <= d) { level = 0; phase = IDLE; } else level -= d;
    ldr     r2, [r5, #SND_CH_ENV_LEVEL]
    lsr     r12, r2, #16
    bl      .Ldecay_div
    ldr     r3, [r5, #SND_CH_ENV_REL_UNIT]
    udiv    r3, r3, r1
    cmp     r2, r3
    bls     .Lrelease_zero
    subs    r2, r2, r3
    str     r2, [r5, #SND_CH_ENV_LEVEL]
    b       .Lenv_done
.Lrelease_zero:
    movs    r2, #0
    str     r2, [r5, #SND_CH_ENV_LEVEL]
    movs    r1, #SND_PH_IDLE_
    strb    r1, [r5, #SND_CH_ENV_PHASE]
    b       .Lenv_done

// snd_decay_div(level8): in r12, out r1 = 1 / 2 / 4 / 8 / 16 / 30
.Ldecay_div:
    movs    r1, #1
    cmp     r12, #93
    bhi     1f
    movs    r1, #2
    cmp     r12, #54
    bhi     1f
    movs    r1, #4
    cmp     r12, #26
    bhi     1f
    movs    r1, #8
    cmp     r12, #14
    bhi     1f
    movs    r1, #16
    cmp     r12, #6
    bhi     1f
    movs    r1, #30
1:  bx      lr

.Lenv_done:
    // gain_now(): l8 = level >> 16
    ldr     r2, [r5, #SND_CH_ENV_LEVEL]
    lsrs    r8, r2, #16
    beq     .Lgain_zero
    cmp     r8, #SND_LVL_MAX                // 表は 256 段。異常値でも外を読まない（2026-11-19）
    it      hi
    movhi   r8, #SND_LVL_MAX
    ldrsh   r2, [r5, #SND_CH_ATTEN_Q8]
    cmn     r2, #32768                  // atten_q8 == -32768?
    beq     .Lgain_zero
    ldrsh   r3, [sp, #4]                // master_q8
    cmn     r3, #32768                  // master_q8 == -32768?
    beq     .Lgain_zero
    pkhbt   r3, r2, r3, lsl #16         // (master << 16) | atten
    ldrsh   r0, [r9, r8, lsl #1]        // lvl_steps_q8[l8]
    smlad   r0, r3, r11, r0              // lvl + atten + master（C の 3 回の加算と同じ）
    bl      audio_gain_q15
    mov     r8, r0                       // g
    b       .Lgain_ready
.Lgain_zero:
    movs    r8, #0
.Lgain_ready:
    ldrb    r1, [r5, #SND_CH_MODE]
    cmp     r1, #SND_MODE_PCM_
    beq     .Lpcm

    // WT / NOISE: wave = (mode == NOISE) ? AUDIO_WAVE_NOISE : s->wave
    ldrb    r7, [r5, #SND_CH_WAVE]
    cmp     r1, #SND_MODE_NOISE_
    it      eq
    moveq   r7, #AUDIO_WAVE_NOISE_

    // if (g != cur_gain || wave != cur_wave || pan != cur_pan) { ... }
    ldr     r3, [r5, #SND_CH_CUR_GAIN]
    cmp     r8, r3
    bne     .Lwt_inner
    ldrb    r1, [r5, #SND_CH_CUR_WAVE]
    cmp     r7, r1
    bne     .Lwt_inner
    ldrb    r1, [r5, #SND_CH_CUR_PAN]
    ldrb    r2, [r5, #SND_CH_PAN]
    cmp     r2, r1
    beq     .Lnext_voice
.Lwt_inner:
    // if (cur_gain < 0 || g == 0 || d >= 16 || d <= -16 || wave != cur_wave || pan != cur_pan)
    ldr     r3, [r5, #SND_CH_CUR_GAIN]
    cmp     r3, #0
    blt     .Lwt_switch
    cmp     r8, #0
    beq     .Lwt_switch
    subs    r1, r8, r3
    cmp     r1, #16
    bge     .Lwt_switch
    cmn     r1, #16
    ble     .Lwt_switch
    ldrb    r1, [r5, #SND_CH_CUR_WAVE]
    cmp     r7, r1
    bne     .Lwt_switch
    ldrb    r1, [r5, #SND_CH_CUR_PAN]
    ldrb    r2, [r5, #SND_CH_PAN]
    cmp     r2, r1
    bne     .Lwt_switch
    b       .Lnext_voice

.Lwt_switch:
    // 中央（pan_l = pan_r = 32767）は速い audio_set_voice_gain、それ以外は左右別
    ldrsh   r1, [r5, #SND_CH_PAN_L]
    ldrsh   r2, [r5, #SND_CH_PAN_R]
    movw    r3, #32767
    cmp     r1, r3
    bne     .Lwt_lr
    cmp     r2, r3
    bne     .Lwt_lr
    mov     r0, r4
    mov     r1, r7
    mov     r2, r8
    bl      audio_set_voice_gain
    b       .Lwt_check_ok
.Lwt_lr:
    mov     r0, r4
    mov     r1, r7
    mov     r2, r8
    ldrsh   r3, [r5, #SND_CH_PAN_L]
    ldrsh   r12, [r5, #SND_CH_PAN_R]
    str     r12, [sp, #0]               // 第 5 引数
    bl      audio_set_voice_lr_gain
.Lwt_check_ok:
    cmp     r0, #0
    beq     .Lnext_voice
    str     r8, [r5, #SND_CH_CUR_GAIN]
    strb    r7, [r5, #SND_CH_CUR_WAVE]
    ldrb    r1, [r5, #SND_CH_PAN]
    strb    r1, [r5, #SND_CH_CUR_PAN]
    ldr     r1, [r10]
    adds    r1, r1, #1
    str     r1, [r10]
    b       .Lnext_voice

.Lpcm:
    // if (g != cur_gain || pan != cur_pan) { ... audio_set_pcm_voice_gain(i, g, pan_l, pan_r) ... }
    ldr     r3, [r5, #SND_CH_CUR_GAIN]
    cmp     r8, r3
    bne     .Lpcm_inner
    ldrb    r1, [r5, #SND_CH_PAN]
    ldrb    r2, [r5, #SND_CH_CUR_PAN]
    cmp     r1, r2
    beq     .Lnext_voice
.Lpcm_inner:
    ldr     r3, [r5, #SND_CH_CUR_GAIN]
    cmp     r3, #0
    blt     .Lpcm_switch
    cmp     r8, #0
    beq     .Lpcm_switch
    subs    r1, r8, r3
    cmp     r1, #16
    bge     .Lpcm_switch
    cmn     r1, #16
    ble     .Lpcm_switch
    ldrb    r1, [r5, #SND_CH_PAN]
    ldrb    r2, [r5, #SND_CH_CUR_PAN]
    cmp     r1, r2
    bne     .Lpcm_switch
    b       .Lnext_voice
.Lpcm_switch:
    mov     r0, r4
    mov     r1, r8
    ldrsh   r2, [r5, #SND_CH_PAN_L]
    ldrsh   r3, [r5, #SND_CH_PAN_R]
    bl      audio_set_pcm_voice_gain
    cmp     r0, #0
    beq     .Lnext_voice
    str     r8, [r5, #SND_CH_CUR_GAIN]
    ldrb    r1, [r5, #SND_CH_PAN]
    strb    r1, [r5, #SND_CH_CUR_PAN]
    ldr     r1, [r10]
    adds    r1, r1, #1
    str     r1, [r10]
    b       .Lnext_voice

.Lmode_high:
    cmp     r1, #SND_MODE_NOISE_
    bne     .Lnext_voice
    b       .Lmode_ok

.Lnext_voice:
    adds    r4, r4, #1
    adds    r5, r5, #SND_CH_SIZE
    cmp     r4, r6
    blo     .Lvoice_loop

.Ldone:
    add     sp, sp, #12
    pop     {r4-r11, pc}
    .size   snd_tick_isr, . - snd_tick_isr
