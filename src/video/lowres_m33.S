// ローレゾ面の合成の部品（2026-10-31）。Cortex-M33 の DSP 命令（SADD8 / SADD16 / SEL / UXTB16 / PKHBT / REV）で。
// 呼び手は lowres.c（LR_ASM）。意味は lowres.c の C の版と同じ（scripts/test_dsp_asm.py が QEMU で 1 バイトずつ比べる）。
// 画素は CLUT7（bit7 = 未確定・透過）、パレット番号は別の列。重ねる規則は「確定している画素はそのまま、未確定の画素には src」。
// GE の印は別々の asm 文の間で保たれないので、SADD8 / SADD16 と SEL は必ず同じ関数の中で続けて使う。
// 境界外れの読み書きは LDR / STR だけ（LDRD・LDM は 4 バイト境界の所だけ）。SRAM に置く（.time_critical）
    .syntax unified
    .cpu cortex-m33
    .thumb

#define TRANS4   0x80808080
#define TRANS2   0x80008000

    .macro  func name
    .section .time_critical.\name, "ax", %progbits
    .global \name
    .type   \name, %function
    .thumb_func
\name:
    .endm

// ============================================================================
// void lrk_fill(uint32_t *p, uint32_t nwords, uint32_t v)   nwords は 8 の倍数
// ============================================================================
    func    lrk_fill
    push    {r4-r9, lr}
    mov     r3, r2
    mov     r4, r2
    mov     r5, r2
    mov     r6, r2
    mov     r7, r2
    mov     r8, r2
    mov     r9, r2
    mov     r12, r2
1:  stmia   r0!, {r2-r9}
    subs    r1, #8
    bhi     1b
    pop     {r4-r9, pc}
    .size   lrk_fill, . - lrk_fill

// ============================================================================
// void lrk_bg_fetch(const lrk_bgf_t *a)
// 41 枚のタイルの 1 行ぶんを帯に並べる: tp に画素 8 バイトずつ、tq にパレット番号 8 バイトずつ（同じ値を 8 つ）。
// a = { tp, tq, mrow, pattern, tx, row8, units, pmax, pal_add }。範囲外のタイルは全画素透過（0x80）
// ============================================================================
    func    lrk_bg_fetch
    push    {r4-r11, lr}
    ldm     r0, {r1-r9}                 // r1 tp, r2 tq, r3 mrow, r4 pattern, r5 tx, r6 row8, r7 units, r8 pmax, r9 pal_add
    movs    r10, #41
1:  and     r12, r5, #63
    ldrh    r12, [r3, r12, lsl #1]      // マップのエントリ e（16 ビット、2026-10-31）
    adds    r5, #1
    ubfx    lr, r12, #0, #10            // タイル番号（bit0-9）
    cmp     lr, r7
    bhs     3f                          // 範囲外: 透過
    add     lr, r4, lr, lsl #6          // タイルの頭
    mov     r0, r6
    tst     r12, #0x800                 // 縦反転（bit11）
    it      ne
    rsbne   r0, r6, #56
    add     lr, lr, r0
    ldrd    r0, r11, [lr]               // 8 画素（タイルは 64 バイト・行は 8 バイトの境界）
    tst     r12, #0x400                 // 横反転（bit10）: 8 バイトを逆順に
    beq     2f
    rev     lr, r11
    rev     r11, r0
    mov     r0, lr
2:  str     r0, [r1], #4                // （STRD・先読み・パレットの値を 1 つのレジスタにまとめる形は実機で 8% 遅かった。2026-10-31）
    str     r11, [r1], #4
    ubfx    r0, r12, #12, #4            // パレット番号（bit12-15）+ ラスタの補正、本数 - 1 で頭打ち
    add     r0, r0, r9
    cmp     r0, r8
    it      hi
    movhi   r0, r8
    orr     r0, r0, r0, lsl #8
    orr     r0, r0, r0, lsl #16
    str     r0, [r2], #4
    str     r0, [r2], #4
    subs    r10, #1
    bne     1b
    pop     {r4-r11, pc}
3:  mov     r0, #TRANS4
    str     r0, [r1], #4
    str     r0, [r1], #4
    adds    r2, #8                      // パレット番号は見られない（画素が未確定のまま）
    subs    r10, #1
    bne     1b
    pop     {r4-r11, pc}
    .size   lrk_bg_fetch, . - lrk_bg_fetch

// ============================================================================
// uint32_t lrk_blend(uint32_t *dpix, uint32_t *dpal, const uint8_t *spix, const uint8_t *spal, uint32_t nwords)
// 書き先は 4 バイト境界、読み元は境界外れでよい。書き先が 4 画素とも確定していれば何もしない。
// 戻り値 = 重ねたあとの未確定の印（bit7）の OR（0 なら書いた範囲は全部確定）
// ============================================================================
    func    lrk_blend
    push    {r4-r9, lr}
    ldr     r4, [sp, #28]               // nwords
    movs    r9, #0
    movs    r12, #0
1:  ldr     r5, [r0]                    // d
    ldr     r6, [r2], #4                // s
    ldr     r8, [r3], #4                // パレット番号
    tst     r5, #TRANS4
    beq     2f                          // 4 画素とも確定済み
    mvn     r7, r6
    tst     r7, #TRANS4
    beq     2f                          // s が 4 画素とも透過（未確定のまま。値は C の版と違ってよい）
    ldr     r7, [r1]
    sadd8   lr, r5, r9                  // 確定済み（bit7 = 0）のバイトで GE = 1
    sel     r5, r5, r6                  // GE = 1 -> d を残す、0 -> s
    sel     r7, r7, r8
    str     r5, [r0]
    str     r7, [r1]
2:  orr     r12, r12, r5                // 重ねたあとの語の印
    adds    r0, #4
    adds    r1, #4
    subs    r4, #1
    bne     1b
    and     r0, r12, #TRANS4
    pop     {r4-r9, pc}
    .size   lrk_blend, . - lrk_blend

// ============================================================================
// uint32_t lrk_copy_first(uint32_t *dpix, uint32_t *dpal, const uint8_t *spix, const uint8_t *spal, uint32_t nwords)
// その行で最初に描く層: 書き先はまだ全部未確定なので、重ねずにそのまま写す（受け場を 0x80 で埋める手間も省く）。
// 戻り値は lrk_blend と同じ
// ============================================================================
    func    lrk_copy_first
    push    {r4-r7, lr}
    ldr     r4, [sp, #20]
    movs    r12, #0
1:  ldr     r5, [r2], #4
    ldr     r6, [r3], #4
    ldr     r7, [r2], #4
    ldr     lr, [r3], #4
    str     r5, [r0], #4
    str     r6, [r1], #4
    str     r7, [r0], #4
    str     lr, [r1], #4
    orr     r12, r12, r5
    orr     r12, r12, r7
    subs    r4, #2
    bhi     1b
    and     r0, r12, #TRANS4
    pop     {r4-r7, pc}
    .size   lrk_copy_first, . - lrk_copy_first


// ============================================================================
// 出力の変換。パレットの添字 = 画素 + パレット番号·128（lr_palette は [本数][128] の 1 本の列）
// ============================================================================
// 透過が混ざった 4 画素の組: r5 = 画素 4 つ、r6 = 番号 4 つ、r7 = 透過の印（bit7・15・23・31）、r4 = パレット。
// r9..r12 = 画素 0..3 の色（透過の画素は bit7 を落とした番号の色。パレットの外は読まない）。r5・r6・r8 を壊す
    .macro  mixed4
    bic     r5, r5, #TRANS4
    uxtb16  r8, r5
    uxtb16  r9, r6
    uxtb16  r10, r5, ror #8
    uxtb16  r11, r6, ror #8
    add     r8, r8, r9, lsl #7          // 添字 0・2
    add     r9, r10, r11, lsl #7        // 添字 1・3
    uxth    r5, r8
    uxth    r6, r9
    lsr     r8, r8, #16
    lsr     r9, r9, #16
    ldrh    r12, [r4, r9, lsl #1]       // 添字を先に全部作り、読み込みを続けて出す（番地の待ちを重ねる）
    ldrh    r11, [r4, r8, lsl #1]
    ldrh    r10, [r4, r6, lsl #1]
    ldrh    r9, [r4, r5, lsl #1]
    .endm
// 透過の画素の語を印に差し替える（r7 の印を見る）
    .macro  fix4 tr
    tst     r7, #0x80
    it      ne
    movne   r9, #\tr
    tst     r7, #0x8000
    it      ne
    movne   r10, #\tr
    tst     r7, #0x800000
    it      ne
    movne   r11, #\tr
    tst     r7, #0x80000000
    it      ne
    movne   r12, #\tr
    .endm

// uint32_t lrk_out_dbl(const uint8_t *pix, const uint8_t *pal, uint32_t *out, uint32_t ngroups, const uint16_t *palette)
// 倍幅: 1 画素 = 1 語（色 | 色 << 16）、透過は 0x80008000。戻り値 = 透過の印（bit7）の OR（0 なら全部不透明）
    func    lrk_out_dbl
    push    {r4-r11, lr}
    ldr     r4, [sp, #36]
    movs    lr, #0
    ldr     r5, [r0], #4                // 画素 4 つ（次の組は前の組の終わりに先に読む）
    ldr     r6, [r1], #4                // パレット番号 4 つ
1:  ands    r7, r5, #TRANS4
    orr     lr, lr, r7
    bne     3f
    uxtb16  r7, r5                      // 画素 0・2 を半語へ
    uxtb16  r8, r6
    uxtb16  r9, r5, ror #8              // 画素 1・3
    uxtb16  r10, r6, ror #8
    add     r7, r7, r8, lsl #7          // 添字 0・2（番号 < 64 なので半語から溢れない）
    add     r8, r9, r10, lsl #7         // 添字 1・3
    uxth    r9, r7
    uxth    r10, r8
    lsrs    r11, r7, #16
    lsrs    r12, r8, #16
    ldrh    r9, [r4, r9, lsl #1]        // 4 つの読み込みを続けて出す
    ldrh    r10, [r4, r10, lsl #1]
    ldrh    r11, [r4, r11, lsl #1]
    ldrh    r12, [r4, r12, lsl #1]
    ldr     r5, [r0], #4                // 次の組（最後は受け場の中の 1 語先を読むだけ）
    ldr     r6, [r1], #4
    pkhbt   r9, r9, r9, lsl #16         // 横 2 倍
    pkhbt   r10, r10, r10, lsl #16
    pkhbt   r11, r11, r11, lsl #16
    pkhbt   r12, r12, r12, lsl #16
    stmia   r2!, {r9-r12}
2:  subs    r3, #1
    bne     1b
    mov     r0, lr
    pop     {r4-r11, pc}
3:  cmp     r7, #TRANS4
    bne     4f
    mov     r9, #TRANS2                 // 4 画素とも透過
    mov     r10, r9
    mov     r11, r9
    mov     r12, r9
    ldr     r5, [r0], #4
    ldr     r6, [r1], #4
    stmia   r2!, {r9-r12}
    b       2b
4:  mixed4                              // 透過が混ざった組: 4 画素とも色を引き、透過の画素だけ印に差し替える
    ldr     r5, [r0], #4
    ldr     r6, [r1], #4
    pkhbt   r9, r9, r9, lsl #16
    pkhbt   r10, r10, r10, lsl #16
    pkhbt   r11, r11, r11, lsl #16
    pkhbt   r12, r12, r12, lsl #16
    fix4    TRANS2
    stmia   r2!, {r9-r12}
    b       2b
    .size   lrk_out_dbl, . - lrk_out_dbl

// uint32_t lrk_out_native(const uint8_t *pix, const uint8_t *pal, uint32_t *out, uint32_t ngroups, const uint16_t *palette)
// 等倍: 1 語に 2 画素（左 | 右 << 16）、透過の画素は 0x8000
    func    lrk_out_native
    push    {r4-r11, lr}
    ldr     r4, [sp, #36]
    movs    lr, #0
    ldr     r5, [r0], #4
    ldr     r6, [r1], #4
1:  ands    r7, r5, #TRANS4
    orr     lr, lr, r7
    bne     3f
    uxtb16  r7, r5
    uxtb16  r8, r6
    uxtb16  r9, r5, ror #8
    uxtb16  r10, r6, ror #8
    add     r7, r7, r8, lsl #7
    add     r8, r9, r10, lsl #7
    uxth    r9, r7
    uxth    r10, r8
    lsrs    r11, r7, #16
    lsrs    r12, r8, #16
    ldrh    r9, [r4, r9, lsl #1]        // 画素 0
    ldrh    r10, [r4, r10, lsl #1]      // 画素 1
    ldrh    r11, [r4, r11, lsl #1]      // 画素 2
    ldrh    r12, [r4, r12, lsl #1]      // 画素 3
    ldr     r5, [r0], #4
    ldr     r6, [r1], #4
    pkhbt   r9, r9, r10, lsl #16
    pkhbt   r10, r11, r12, lsl #16
    stmia   r2!, {r9-r10}
2:  subs    r3, #1
    bne     1b
    mov     r0, lr
    pop     {r4-r11, pc}
3:  mixed4
    ldr     r5, [r0], #4
    ldr     r6, [r1], #4
    fix4    0x8000
    pkhbt   r9, r9, r10, lsl #16
    pkhbt   r10, r11, r12, lsl #16
    stmia   r2!, {r9-r10}
    b       2b
    .size   lrk_out_native, . - lrk_out_native

// ============================================================================
// スロットへ重ねる（n は 4 の倍数）。SADD16 で半語ごとに「bit15 = 0（不透明）」の GE を立て、SEL で選ぶ
// ============================================================================
// void lrk_ovl_none(uint32_t *d, const uint32_t *s, uint32_t n, uint32_t bd2)   透過は背景色
    func    lrk_ovl_none
    push    {r4-r7, lr}
    movs    r12, #0
1:  ldmia   r1!, {r4-r7}
    sadd16  lr, r4, r12
    sel     r4, r4, r3
    sadd16  lr, r5, r12
    sel     r5, r5, r3
    sadd16  lr, r6, r12
    sel     r6, r6, r3
    sadd16  lr, r7, r12
    sel     r7, r7, r3
    stmia   r0!, {r4-r7}
    subs    r2, #4
    bhi     1b
    pop     {r4-r7, pc}
    .size   lrk_ovl_none, . - lrk_ovl_none

// void lrk_ovl_fb(uint32_t *d, const uint32_t *s, uint32_t n)   透過は FB（d）を残す
    func    lrk_ovl_fb
    push    {r4-r11, lr}
    movs    r12, #0
1:  ldmia   r1!, {r4-r7}
    ldm     r0, {r8-r11}
    sadd16  lr, r4, r12
    sel     r4, r4, r8
    sadd16  lr, r5, r12
    sel     r5, r5, r9
    sadd16  lr, r6, r12
    sel     r6, r6, r10
    sadd16  lr, r7, r12
    sel     r7, r7, r11
    stmia   r0!, {r4-r7}
    subs    r2, #4
    bhi     1b
    pop     {r4-r11, pc}
    .size   lrk_ovl_fb, . - lrk_ovl_fb

// void lrk_copy32(uint32_t *d, const uint32_t *s, uint32_t n)   n は 8 の倍数（全部不透明の行）
    func    lrk_copy32
    push    {r4-r10, lr}
1:  ldmia   r1!, {r3-r10}
    stmia   r0!, {r3-r10}
    subs    r2, #8
    bhi     1b
    pop     {r4-r10, pc}
    .size   lrk_copy32, . - lrk_copy32
