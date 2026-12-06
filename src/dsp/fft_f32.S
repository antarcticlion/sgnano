// 単精度の複素 FFT の段（2026-10-31）。説明は fft_f32.h。Cortex-M33（FPv5 単精度 + DSP）。SRAM に置く（.time_critical）。
//
// 作業場 x は複素数を (実部, 虚部) の順に並べた float の列。入力はビット反転の順（fft_cf32_load_bitrev）。
//
// 段: radix-2²。半分の幅 h の段と 2h の段を 1 回の読み書きでまとめる（読み書きが radix-2 の半分）。p0 = 組の頭 + j:
//   w1 = W(2h)^j、w2 = W(4h)^j（W(m) = e^(∓2πi/m)、順変換は -）
//   x1' = w1·x[p1]、A0 = x[p0] + x1'、A1 = x[p0] - x1'
//   x3' = w1·x[p3]、A2 = x[p2] + x3'、A3 = x[p2] - x3'
//   t2 = w2·A2 -> y[p0] = A0 + t2、y[p2] = A0 - t2
//   t3 = w2·A3 -> 順変換: y[p1] = A1 + (-i)t3、y[p3] = A1 - (-i)t3（逆変換は +i なので、y[p1] と y[p3] を入れ替えた式になる）
// W(4h)^(j+h) = W(4h)^j·(∓i) なので、これは radix-2 の DIT を 2 段ぶん行うのとまったく同じ計算（丸めは FMA のぶんだけ違う）。
// ループは j を外、組を内にして、回転子は j ごとに 1 回だけ表から読む。表はその点の数の 1/4 周期（n/4+1 個）を呼び手が作業場の後ろに
// 写したもの（SRAM。フラッシュの表を直に読むとキャッシュの外れで段が 1.6 倍遅く、SRAM に常駐させるとローレゾ面の SRAM が足りなかった）。
// log2n が奇数なら初めに幅 1 の radix-2 の段を、偶数なら回転子の要らない radix-4 の段を 1 つ（h = 1 の組）。
//
// 【2026-10-31】複素数の掛け算を 3 回に（t2 = w2·x2 + w2³·x3、t3 = w2·x2 - w2³·x3）、点の読み書きを 64 ビットに（実機で段が 2.2 -> 下の値）。
// 単精度のレジスタ: s0-s15 は計算、s16-s21 は回転子（w1, w2, w3 の実部・虚部。虚部は順変換で -sin、逆変換で +sin）。
// s16-s31 は呼ばれた側が守る（vpush）。
    .syntax unified
    .cpu cortex-m33
    .fpu fpv5-sp-d16
    .thumb


// ============================================================================
// void fft_cf32_load_bitrev(float *x, const float *re, const float *im, uint32_t log2n)
// ============================================================================
    .section .time_critical.fft_cf32_load_bitrev, "ax", %progbits
    .global fft_cf32_load_bitrev
    .type   fft_cf32_load_bitrev, %function
    .thumb_func
fft_cf32_load_bitrev:
    push    {r4-r7, lr}
    movs    r4, #1
    lsl     r4, r4, r3                  // n
    rsb     r5, r3, #32                 // rbit の結果を右へずらす量
    movs    r6, #0                      // i
    cbz     r2, 2f
1:  rbit    r7, r6
    lsr     r7, r7, r5                  // j = bitrev(i)
    add     r7, r0, r7, lsl #3
    ldr     r12, [r1, r6, lsl #2]
    ldr     lr, [r2, r6, lsl #2]
    strd    r12, lr, [r7]
    adds    r6, #1
    cmp     r6, r4
    blo     1b
    pop     {r4-r7, pc}
2:  movs    lr, #0                      // 虚部なし
3:  rbit    r7, r6
    lsr     r7, r7, r5
    add     r7, r0, r7, lsl #3
    ldr     r12, [r1, r6, lsl #2]
    strd    r12, lr, [r7]
    adds    r6, #1
    cmp     r6, r4
    blo     3b
    pop     {r4-r7, pc}
    .size   fft_cf32_load_bitrev, . - fft_cf32_load_bitrev

// ============================================================================
// void fft_cf32_store(const float *x, float *re, float *im, uint32_t n)
// ============================================================================
    .section .time_critical.fft_cf32_store, "ax", %progbits
    .global fft_cf32_store
    .type   fft_cf32_store, %function
    .thumb_func
fft_cf32_store:
    push    {r4-r7, lr}
    lsrs    r12, r3, #1                 // 2 点ずつ（n は 2 以上の偶数）
1:  ldmia   r0!, {r4-r7}                // re0 im0 re1 im1
    strd    r4, r6, [r1], #8
    strd    r5, r7, [r2], #8
    subs    r12, #1
    bne     1b
    pop     {r4-r7, pc}
    .size   fft_cf32_store, . - fft_cf32_store

// ============================================================================
// void fft_cf32_mag(const float *x, float *out, uint32_t count)
// ============================================================================
    .section .time_critical.fft_cf32_mag, "ax", %progbits
    .global fft_cf32_mag
    .type   fft_cf32_mag, %function
    .thumb_func
fft_cf32_mag:
    cbz     r2, 2f
1:  vldmia  r0!, {s0-s1}
    vmul.f32 s2, s0, s0
    vfma.f32 s2, s1, s1
    vsqrt.f32 s2, s2
    vstmia  r1!, {s2}
    subs    r2, #1
    bne     1b
2:  bx      lr
    .size   fft_cf32_mag, . - fft_cf32_mag

// ---- 回転子を 1/4 周期の表 Q（r3、Q[i] = sin(2πi/n)、i = 0..L、L = n/4）から引く ----
// kb = 4k（k = 0..3L-1）。q = k / L、r = k mod L:
//   q0: sin = Q[r]、cos = Q[L-r]   q1: sin = Q[L-r]、cos = -Q[r]   q2: sin = -Q[r]、cos = -Q[L-r]
// r2・r11・lr を壊す。分岐はせず条件付き実行（IT）で
    .macro  fold kb, sc, ss
    ldr     r2, [sp, #4]                // log2n
    lsr     r11, \kb, r2               // q = 4k / 4L（4L = n）
    ldr     r2, [sp, #8]                // n
    sub     lr, r2, #1
    and     \kb, \kb, lr              // 4r
    rsb     lr, \kb, r2                // 4(L - r)
    cmp     r11, #1
    ittt    eq
    eoreq   \kb, \kb, lr              // q1: sin と cos の添字を入れ替える
    eoreq   lr, lr, \kb
    eoreq   \kb, \kb, lr
    add     r2, r3, \kb
    vldr    \ss, [r2]
    add     r2, r3, lr
    vldr    \sc, [r2]
    it      hs
    vneghs.f32 \sc, \sc               // q >= 1: cos は負
    cmp     r11, #2
    it      eq
    vnegeq.f32 \ss, \ss               // q2: sin も負
    .endm

// ---- 一般の段の j のループ（inv = 0 順変換、1 逆変換）----
// 回転子: w1 = w2² (k1 = 2·k2)、w2 (k2)、w3 = w2³ (k3 = 3·k2)。s16/s17 = w1、s18/s19 = w2、s20/s21 = w3（実部, 虚部）。
// 複素数の掛け算は 3 回: x1' = w1·x1、u = w2·x2、v = w3·x3 -> A0 = x0 + x1'、A1 = x0 - x1'、t2 = u + v（= w2·A2）、t3 = u - v（= w2·A3）。
// 点は 64 ビットで読み書きする（d0 = x0 = s0:s1 …）
    .macro  bfly_j inv
1:  add     r2, r3, r8                  // w2: k2 < L なので第 1 象限（折り返し不要）
    vldr    s19, [r2]                   // sin2 = Q[k2]
    ldr     r2, [sp, #8]                // n = 4L
    sub     r2, r2, r8
    add     r2, r3, r2
    vldr    s18, [r2]                   // cos2 = Q[L - k2]
    lsl     r12, r8, #1                 // w1: k1 = 2·k2（第 1・2 象限）
    fold    r12, s16, s17
    add     r12, r8, r8, lsl #1         // w3: k3 = 3·k2（第 1〜3 象限）
    fold    r12, s20, s21
    .if \inv == 0
    vneg.f32 s17, s17                   // 順変換の w の虚部 = -sin
    vneg.f32 s19, s19
    vneg.f32 s21, s21
    .endif
    mov     r6, r5
2:  add     r11, r6, r4                 // p1
    add     r12, r11, r4                // p2
    add     lr, r12, r4                 // p3
    vldr    d0, [r6]                    // x0
    vldr    d1, [r11]                   // x1
    vldr    d2, [r12]                   // x2
    vldr    d3, [lr]                    // x3
    vmul.f32 s8, s16, s2                // x1' = w1·x1
    vmul.f32 s9, s16, s3
    vmul.f32 s10, s18, s4               // u = w2·x2
    vmul.f32 s11, s18, s5
    vmul.f32 s12, s20, s6               // v = w3·x3
    vmul.f32 s13, s20, s7
    vfms.f32 s8, s17, s3
    vfma.f32 s9, s17, s2
    vfms.f32 s10, s19, s5
    vfma.f32 s11, s19, s4
    vfms.f32 s12, s21, s7
    vfma.f32 s13, s21, s6
    vadd.f32 s14, s0, s8                // A0
    vadd.f32 s15, s1, s9
    vsub.f32 s0, s0, s8                 // A1
    vsub.f32 s1, s1, s9
    vadd.f32 s2, s10, s12               // t2
    vadd.f32 s3, s11, s13
    vsub.f32 s4, s10, s12               // t3
    vsub.f32 s5, s11, s13
    vadd.f32 s6, s14, s2                // y0 = A0 + t2
    vadd.f32 s7, s15, s3
    vsub.f32 s8, s14, s2                // y2 = A0 - t2
    vsub.f32 s9, s15, s3
    vadd.f32 s10, s0, s5                // 順変換の y1 = (A1r + t3i, A1i - t3r)（逆変換では y3）
    vsub.f32 s11, s1, s4
    vsub.f32 s12, s0, s5                // 順変換の y3 = (A1r - t3i, A1i + t3r)（逆変換では y1）
    vadd.f32 s13, s1, s4
    vstr    d3, [r6]
    vstr    d4, [r12]
    .if \inv == 0
    vstr    d5, [r11]
    vstr    d6, [lr]
    .else
    vstr    d5, [lr]
    vstr    d6, [r11]
    .endif
    add     r6, r6, r7
    cmp     r6, r1
    blo     2b
    add     r8, r8, r9
    adds    r5, #8
    cmp     r5, r10
    blo     1b
    .endm

// ============================================================================
// void fft_cf32_stages(float *x, uint32_t log2n, uint32_t inverse, const float *qtab)   qtab[i] = sin(2πi/n)、i = 0..n/4
// ============================================================================
// 整数のレジスタ（一般の段）: r0 x, r1 終わり（x + 8n）, r3 1/4 周期の表（n 点用、n/4+1 個）, r4 hb = 8h, r5 j の点（x + 8j）, r6 p（組の点）,
// r7 組の歩幅（4hb）, r8 k2 のバイト（4·j·L/h）, r9 その歩幅（n/h）, r10 j の終わり（x + hb）, r2・r11・r12・lr は一時。
// スタック: [0] inverse、[4] log2n、[8] n
    .section .time_critical.fft_cf32_stages, "ax", %progbits
    .global fft_cf32_stages
    .type   fft_cf32_stages, %function
    .thumb_func
fft_cf32_stages:
    push    {r4-r11, lr}
    vpush   {s16-s21}
    sub     sp, #16
    str     r2, [sp, #0]                // inverse
    str     r1, [sp, #4]                // log2n
    movs    r4, #1
    lsl     r12, r4, r1                 // n
    str     r12, [sp, #8]               // n（= 4L、表のバイトの境目）
    add     r12, r0, r12, lsl #3
    mov     r11, r1                     // log2n
    mov     r1, r12                     // r1 = 終わり
    tst     r11, #1
    beq     .Lfirst4

    // ---- log2n が奇数: 幅 1 の radix-2（回転子 1）----
    mov     r6, r0
1:  vldmia  r6, {s0-s3}                 // x0r x0i x1r x1i
    vadd.f32 s4, s0, s2
    vadd.f32 s5, s1, s3
    vsub.f32 s6, s0, s2
    vsub.f32 s7, s1, s3
    vstmia  r6!, {s4-s7}
    cmp     r6, r1
    blo     1b
    movs    r4, #16                     // hb = 8·2
    b       .Lgeneral

    // ---- log2n が偶数: h = 1 の radix-4（回転子 1、±i だけ）----
.Lfirst4:
    mov     r6, r0
    cmp     r2, #0
    bne     .Lfirst4_inv
1:  vldmia  r6, {s0-s7}                 // x0 x1 x2 x3
    vadd.f32 s8, s0, s2                 // A0
    vadd.f32 s9, s1, s3
    vsub.f32 s10, s0, s2                // A1
    vsub.f32 s11, s1, s3
    vadd.f32 s12, s4, s6                // A2
    vadd.f32 s13, s5, s7
    vsub.f32 s14, s4, s6                // A3
    vsub.f32 s15, s5, s7
    vadd.f32 s0, s8, s12                // y0 = A0 + A2
    vadd.f32 s1, s9, s13
    vsub.f32 s4, s8, s12                // y2 = A0 - A2
    vsub.f32 s5, s9, s13
    vadd.f32 s2, s10, s15               // y1 = A1 + (-i)A3 = (A1r + A3i, A1i - A3r)
    vsub.f32 s3, s11, s14
    vsub.f32 s6, s10, s15               // y3 = A1 - (-i)A3
    vadd.f32 s7, s11, s14
    vstmia  r6!, {s0-s7}
    cmp     r6, r1
    blo     1b
    movs    r4, #32                     // hb = 8·4
    b       .Lgeneral
.Lfirst4_inv:
1:  vldmia  r6, {s0-s7}
    vadd.f32 s8, s0, s2
    vadd.f32 s9, s1, s3
    vsub.f32 s10, s0, s2
    vsub.f32 s11, s1, s3
    vadd.f32 s12, s4, s6
    vadd.f32 s13, s5, s7
    vsub.f32 s14, s4, s6
    vsub.f32 s15, s5, s7
    vadd.f32 s0, s8, s12
    vadd.f32 s1, s9, s13
    vsub.f32 s4, s8, s12
    vsub.f32 s5, s9, s13
    vsub.f32 s2, s10, s15               // y1 = A1 + (+i)A3 = (A1r - A3i, A1i + A3r)
    vadd.f32 s3, s11, s14
    vadd.f32 s6, s10, s15
    vsub.f32 s7, s11, s14
    vstmia  r6!, {s0-s7}
    cmp     r6, r1
    blo     1b
    movs    r4, #32

    // ---- 一般の段（h = hb/8、組の大きさ 4h）----
.Lgeneral:
    sub     r12, r1, r0                 // 8n
    cmp     r4, r12
    bhs     .Ldone                      // h >= n: 終わり
    lsl     r7, r4, #2                  // 組の歩幅 = 4hb
    lsr     r12, r4, #3                 // h
    ldr     r9, [sp, #8]
    udiv    r9, r9, r12                 // k2 の歩幅（バイト）= 4L/h = n/h
    movs    r8, #0
    mov     r5, r0
    add     r10, r0, r4                 // j の終わり
    ldr     r2, [sp, #0]
    cmp     r2, #0
    bne     .Lj_inv
    bfly_j  0
    lsl     r4, r4, #2                  // h ×= 4
    b       .Lgeneral
.Lj_inv:
    bfly_j  1
    lsl     r4, r4, #2
    b       .Lgeneral

.Ldone:
    add     sp, #16
    vpop    {s16-s21}
    pop     {r4-r11, pc}
    .size   fft_cf32_stages, . - fft_cf32_stages
