// Core 0 サブタスクの Cortex-M33 コンテキスト切替（2026-11-24）
// 描画ループ（MSP） <-> サブタスク（PSP）を SVCall / PendSV で切り替える。
// すべて .time_critical.* に配置して SRAM から実行する（描画・QMI 停止中も安全）。
//
// c0task_t の固定オフセット（c0task.c の _Static_assert で検証）:
//   +0  sp
//   +4  splim
//   +8  dcp[0..1] (PXMD)
//   +16 dcp[2..3] (PYMD)
//   +24 dcp[4..5] (REFD)
//   +32 dcp_saved
//   +36 fault_cfsr
//   +40 state (C0T_DEAD = 4)
//   +43 faulted

    .syntax unified
    .cpu cortex-m33
    .fpu fpv5-sp-d16
    .thumb

#define CFSR_ADDR   0xE000ED28
#define FPCCR_ADDR  0xE000EF34
#define C0T_DEAD_V  4

    .extern c0_cur
    .extern c0_dcp_owner
    .extern c0_loop_msp
    .extern c0_in_subtask
    .extern c0_need_preempt
    .extern c0_msp_fault

// ---- SVCall: MSP から = サブタスクへ入る、PSP から = サブタスクから描画ループへ戻る ----
    .section .time_critical.c0_svc, "ax"
    .global c0_svc
    .type c0_svc, %function
    .thumb_func
c0_svc:
    tst     lr, #4
    bne     .Lc0_exit_subtask           // PSP（サブタスク）からの SVC: 保存して描画ループへ戻る

    // 最終チェックと SVC の間に ISR からプリエンプト要求が来ていれば、サブタスクへ入らず即帰る
    ldr     r2, =c0_need_preempt
    ldr     r3, [r2]
    cbz     r3, .Lc0_svc_go
    ldr     r2, =c0_in_subtask
    movs    r3, #0
    str     r3, [r2]
    bx      lr

.Lc0_svc_go:
    // 描画ループ（MSP）の callee-saved レジスタと EXC_RETURN を MSP に退避
    tst     lr, #0x10
    it      eq
    vstmdbeq sp!, {s16-s31}
    stmdb   sp!, {r4-r11, lr}
    ldr     r2, =c0_loop_msp
    str     sp, [r2]

    // 次に走るサブタスク（c0_cur）
    ldr     r3, =c0_cur
    ldr     r1, [r3]

    // 別のサブタスクに切り替わるときだけ RP2350 DCP（CP4）を退避・復元
    ldr     r2, =c0_dcp_owner
    ldr     r3, [r2]
    cmp     r1, r3
    beq     .Ldcp_done
    cbz     r3, .Ldcp_load
    mrrc2   p4, #0, r4, r5, c8          // PXMD
    mrrc2   p4, #0, r6, r7, c9          // PYMD
    mrrc    p4, #0, r8, r9, c10         // REFD
    strd    r4, r5, [r3, #8]
    strd    r6, r7, [r3, #16]
    strd    r8, r9, [r3, #24]
    movs    r4, #1
    str     r4, [r3, #32]
.Ldcp_load:
    ldr     r4, [r1, #32]
    cbz     r4, .Ldcp_clear
    ldrd    r4, r5, [r1, #8]
    mcrr    p4, #0, r4, r5, c0          // WXMD
    ldrd    r4, r5, [r1, #16]
    mcrr    p4, #0, r4, r5, c1          // WYMD
    ldrd    r4, r5, [r1, #24]
    mcrr    p4, #0, r4, r5, c2          // WEFD
    b       .Ldcp_set_owner
.Ldcp_clear:
    // 新規サブタスクへ切り替わるときは前の終了済みタスクの engaged 残骸を REFD で確実にクリア
    mrrc    p4, #0, r4, r5, c10         // REFD
.Ldcp_set_owner:
    str     r1, [r2]
.Ldcp_done:

    // PSP / PSPLIM を復元してサブタスクへ（もしこの間に ISR が来ても PendSV は 0xF0 で保留され、
    // bx lr 直後にサブタスクを 1 命令も実行せずテールチェーンで c0_pendsv へ直行する）
    ldr     r0, [r1, #0]
    ldr     r2, [r1, #4]
    msr     psplim, r2
    ldmia   r0!, {r4-r11, lr}
    tst     lr, #0x10
    it      eq
    vldmiaeq r0!, {s16-s31}
    msr     psp, r0
    isb
    bx      lr
    .size c0_svc, . - c0_svc

// ---- PendSV: 割り込みからサブタスクを退避して描画ループへ戻る ----
    .section .time_critical.c0_pendsv, "ax"
    .global c0_pendsv
    .type c0_pendsv, %function
    .thumb_func
c0_pendsv:
    tst     lr, #4
    beq     .Lc0_pendsv_noop            // 既に MSP（描画ループ）に戻っていれば何もしない（冪等）
.Lc0_exit_subtask:
    mrs     r0, psp
    isb
    tst     lr, #0x10
    it      eq
    vstmdbeq r0!, {s16-s31}
    stmdb   r0!, {r4-r11, lr}
    ldr     r3, =c0_cur
    ldr     r1, [r3]
    str     r0, [r1, #0]

.Lc0_restore_loop:
    movs    r0, #0
    msr     psplim, r0
    ldr     r2, =c0_in_subtask
    str     r0, [r2]
    ldr     r2, =c0_loop_msp
    ldr     r0, [r2]
    ldmia   r0!, {r4-r11, lr}
    tst     lr, #0x10
    it      eq
    vldmiaeq r0!, {s16-s31}
    msr     msp, r0
    isb
    bx      lr
.Lc0_pendsv_noop:
    bx      lr
    .size c0_pendsv, . - c0_pendsv

// ---- UsageFault: サブタスク（PSP）の STKOF / 不正命令を隔離し、描画ループへ安全復帰 ----
    .section .time_critical.c0_usagefault, "ax"
    .global c0_usagefault
    .type c0_usagefault, %function
    .thumb_func
c0_usagefault:
    tst     lr, #4
    beq     .Lc0_uf_msp                 // MSP（描画ループ・ISR）の障害は従来の停止へ
    ldr     r3, =c0_cur
    ldr     r1, [r3]
    cbz     r1, .Lc0_uf_msp

    // CFSR を記録してクリア、遅延 FP 保存（FPCCR.LSPACT）を取り消す
    ldr     r2, =CFSR_ADDR
    ldr     r0, [r2]
    str     r0, [r1, #36]               // t->fault_cfsr
    str     r0, [r2]                    // W1C でクリア
    ldr     r2, =FPCCR_ADDR
    ldr     r0, [r2]
    bic     r0, r0, #1                  // LSPACT = 0
    str     r0, [r2]

    // タスクを faulted + DEAD にし、DCP 所有権を手放して描画ループへ復帰
    movs    r0, #1
    strb    r0, [r1, #43]               // t->faulted = 1
    movs    r0, #C0T_DEAD_V
    strb    r0, [r1, #40]               // t->state = C0T_DEAD
    ldr     r2, =c0_dcp_owner
    ldr     r3, [r2]
    cmp     r3, r1
    bne     .Lc0_uf_done
    movs    r0, #0
    str     r0, [r2]
    mrrc    p4, #0, r4, r5, c10         // REFD: engaged フラグをクリア
.Lc0_uf_done:
    b       .Lc0_restore_loop

.Lc0_uf_msp:
    mov     r0, lr
    mrs     r1, msp
    mrs     r2, psp
    b       c0_msp_fault
    .size c0_usagefault, . - c0_usagefault
