#include "video/vga_pio_gen.h"

#include <stddef.h>

// ---- PIO の命令の組み立て ----
//
// 【方針】SDK の `pio_encode_*` を使わず、ここで明示的に組む。
// **ホストでも同じコードを走らせて検算する**ため（スタブを検算しても意味がない）。
// 符号化は現行の `vga.pio` のアセンブル結果で検算済み:
//   set x,31 side0        = 0xe03f
//   jmp x--,2 side0 [15]  = 0x0f42
//   nop side0 [11]        = 0xab42
//   irq nowait 4 side1    = 0xd004
//
// 命令の上位3bit = 種別、続く5bit = 「遅延 / side-set」。
// side-set を1ビット使う設定なので、bit4 が side の値、bits3..0 が遅延（最大15）。
#define DS(side, delay)                                                        \
    ((uint16_t)((((side) & 1u) << 4 | ((delay) & 0x0Fu)) << 8))
#define I_JMP(cond, addr, side, delay)                                         \
    ((uint16_t)(0x0000u | DS(side, delay) | ((cond) << 5) | (addr)))
#define I_SET(dst, val, side, delay)                                           \
    ((uint16_t)(0xE000u | DS(side, delay) | ((dst) << 5) | (val)))
#define I_IRQ(idx, side, delay) ((uint16_t)(0xC000u | DS(side, delay) | (idx)))
#define I_NOP(side, delay)                                                     \
    ((uint16_t)(0xA000u | DS(side, delay) | (2u << 5) | 2u)) /* mov y,y */

#define COND_XDEC 2u /* jmp x--  */
#define COND_YDEC 4u /* jmp y--  */
#define DST_X 1u
#define DST_Y 2u

#define DELAY_MAX 15u               /* side-set 1ビットのとき */
#define LOOP16 (DELAY_MAX + 1u)     /* jmp x--,self [15] の1周 = 16 */
#define INNER_MAX (32u * LOOP16)    /* set x,31 の内ループ = 512 */
#define BLOCK (1u + INNER_MAX + 1u) /* set x,31 + 内ループ + jmp y-- = 514 */

// 命令を並べる先。**構造体の中身に依存しない**ように、配列と長さだけを持つ
typedef struct {
    uint16_t *instr;
    unsigned *n;
    unsigned max;
    bool full;
} ctx_t;

static void put(ctx_t *c, uint16_t w) {
    if (((*c->n) >= c->max)) {
        c->full = true;
        return;
    }
    c->instr[((*c->n)++)] = w;
}

// side を保ったまま、ちょうど `n` サイクルぶん進む命令列を出す。
//   大きい塊: set y,m-1 + [set x,31 + jmp x--[15] + jmp y--] -> 1 + 514*m
//   中くらい: set x,k   + jmp x--[15]                        -> 1 + 16*(k+1)
//   端数    : nop [d]                                        -> d+1
static void emit_run(ctx_t *c, uint32_t n, unsigned side) {
    while ((n >= (1u + BLOCK))) { // 515 以上
        uint32_t m = (((n - 1u) / BLOCK));
        if ((m > 32u))
            m = 32u;                            // set y, 31 が上限（= 32周）
        const unsigned head = (((*c->n) + 1u)); // ループの先頭（set x,31）
        put(c, I_SET(DST_Y, (m - 1u), side, 0));
        put(c, I_SET(DST_X, 31u, side, 0));
        put(c, I_JMP(COND_XDEC, (head + 1u), side, DELAY_MAX));
        put(c, I_JMP(COND_YDEC, head, side, 0));
        n -= ((1u + (BLOCK * m)));
        if (c->full)
            return;
    }
    while ((n >= (1u + LOOP16))) {          // 17 以上
        uint32_t k = (((n - 1u) / LOOP16)); // 1 + 16*k <= n となる最大の k
        if ((k > 32u))
            k = 32u;
        const unsigned here = (((*c->n) + 1u));
        put(c, I_SET(DST_X, (k - 1u), side, 0));
        put(c, I_JMP(COND_XDEC, here, side, DELAY_MAX));
        n -= ((1u + (LOOP16 * k)));
        if (c->full)
            return;
    }
    while (n) { // 端数は nop [d]
        const uint32_t d = (((n > LOOP16) ? LOOP16 : n));
        put(c, I_NOP(side, (d - 1u)));
        n -= d;
        if (c->full)
            return;
    }
}

void vga_pio_build_hsync(const vga_timing_t *t, unsigned max_instr,
                         vga_pio_hsync_t *out) {
    out->n = 0;
    out->err = NULL;
    if ((max_instr > 32u))
        max_instr = 32u;

    const uint32_t cpd = t->clks_per_dot;
    const uint32_t total = vga_timing_line_clks(t);
    const uint32_t sync = (((uint32_t)t->h_sync * cpd)); // side 0 の長さ
    const uint32_t first =
        (((uint32_t)(t->h_sync + t->h_bp) * cpd)); // 最初の画素の位置
    if ((((first < 2u) || (first <= sync)) || (total <= first))) {
        out->err = "timing is inconsistent";
        return;
    }

    const uint32_t irq4 =
        ((first - 2u)); // wait が +1、次の out が +2 で最初の画素
    const uint32_t bp1 = ((irq4 - sync)); // 同期解除から発報まで（side 1）
    const uint32_t rest =
        (((total - irq4) - 1u)); // 発報のあと（表示 + フロントポーチ）

    ctx_t c = {
        .instr = out->instr, .n = (&out->n), .max = max_instr, .full = false};
    // --- 同期期間（side 0）。先頭でライン割り込みを発報する ---
    put((&c), I_IRQ(0u, 0u, 0));
    emit_run((&c), (sync - 1u), 0u);
    // --- 同期解除からフラグ4まで（side 1）---
    emit_run((&c), bp1, 1u);
    // --- RGB 用 SM への合図 ---
    put((&c), I_IRQ(4u, 1u, 0));
    // --- 残り（表示 + フロントポーチ、side 1）---
    emit_run((&c), rest, 1u);

    if (c.full) {
        out->n = 0;
        out->err = "does not fit in the PIO instruction memory";
        return;
    }
    out->cycles_total = total;
    out->cycles_sync = sync;
    out->irq4_at = irq4;
}

// ---- RGB 用 SM ----
//
// 形は2通り。どちらも先頭は「x を作り直す -> 取り残したフラグを捨てる -> 合図を待つ」で、
// 最後に `mov pins, null`（1ライン出し終わったら黒にする）。
//   (A) 2画素ループ … `out [a]` `out [b]` `jmp x--`。2*cpp = a+b+3。a,b <= 31 なので cpp <= 32
//   (B) 1画素ループ … `out [d1]` `nop [d2]` `jmp x--`。cpp = 3+d1+d2 -> 3..65
// **(A) は現行の `vga.pio` とまったく同じ命令列になる**（31kHz: a=11, b=10）。
#define OP_MOV_X_Y ((uint16_t)(0xA000u | (1u << 5) | 2u)) /* mov x, y   */
#define OP_MOV_PINS_NULL                                                       \
    ((uint16_t)(0xA000u | (0u << 5) | 3u)) /* mov pins, null */
// 【重要】RGB 用 SM は **side-set を使わない**ので、遅延は 5 ビット（最大31）。
// HSYNC 用の `DS()` は side-set 1ビットぶんを取るので遅延が 4 ビット（最大15）しかない。
// ここを取り違えると遅延が黙って切り詰められ、1周が短くなる（実際これで 48clk が 16clk になった）。
#define D5(delay) ((uint16_t)(((delay) & 0x1Fu) << 8))
#define I_OUT_PINS16(delay) ((uint16_t)(0x6000u | D5(delay) | (0u << 5) | 16u))
#define I_NOP5(delay) ((uint16_t)(0xA000u | D5(delay) | (2u << 5) | 2u))
#define I_IRQ_CLR(idx)                                                         \
    ((uint16_t)(0xC000u | (1u << 6) | (idx))) /* irq clear  */
#define I_WAIT_IRQ(idx)                                                        \
    ((uint16_t)(0x2000u | (1u << 7) | (2u << 5) | (idx))) /* wait 1 irq */

void vga_pio_build_rgb(const vga_timing_t *t, unsigned max_instr,
                       vga_pio_rgb_t *out) {
    out->n = 0;
    out->err = NULL;
    const uint32_t hact = vga_timing_h_active(t);
    if ((hact % t->h_repeat)) {
        out->err = "h_active is not a multiple of h_repeat";
        return;
    }
    const uint32_t npix = ((hact / t->h_repeat));
    const uint32_t cpp = (((uint32_t)t->h_repeat * t->clks_per_dot));
    if (((cpp < 3u) || (cpp > 65u))) {
        out->err = "cycles per pixel is out of range (3..65)";
        return;
    }

    ctx_t c = {
        .instr = out->instr, .n = (&out->n), .max = max_instr, .full = false};

    put((&c), OP_MOV_X_Y);
    put((&c), I_IRQ_CLR(4u));
    put((&c), I_WAIT_IRQ(4u));
    out->loop_at = out->n;

    if (((cpp <= 32u) && ((npix % 2u) == 0u))) { // (A) 2画素ループ
        const uint32_t ab = (((2u * cpp) - 3u)); // a + b
        const uint32_t a = (((ab + 1u) / 2u)), b = ((ab - a));
        put((&c), I_OUT_PINS16(a));
        put((&c), I_OUT_PINS16(b));
        out->px_per_loop = 2u;
        out->y_init = (((npix / 2u) - 1u));
    } else { // (B) 1画素ループ
        const uint32_t d1 = ((((cpp - 2u) > 31u) ? 31u : (cpp - 2u)));
        const uint32_t rest = (((cpp - 2u) - d1)); // nop [rest-1] が要るぶん
        put((&c), I_OUT_PINS16(d1));
        if (rest)
            put((&c), I_NOP5((rest - 1u)));
        out->px_per_loop = 1u;
        out->y_init = ((npix - 1u));
    }
    put((&c), I_JMP(COND_XDEC, out->loop_at, 0, 0));
    put((&c), OP_MOV_PINS_NULL);

    if (c.full) {
        out->n = 0;
        out->err = "does not fit in the PIO instruction memory";
        return;
    }
    out->pixels = npix;
    out->cycles_per_px = cpp;
}
