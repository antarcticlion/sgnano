// 映像タイミングの記述子（申し送り T3・2026-09-27）
//
// 【なぜ表にするか】従来は 640x480@60Hz の値が `#define` とライン番号の直書きで
// 散らばっていた（アプリ時間の窓 453〜500、期限 488、VTOTAL 525、VSYNC 490/492 …）。
// 24kHz / 15kHz と、ローレゾ専用のモード6（320幅・256幅）を足すには、
// **1つの表から引ける形**にしておく必要がある。
//
// 【この段階（T3）でやること】
//   - 記述子の型と表を定義し、**現行の 31kHz が表の1行として表現できる**ようにする
//   - **PIO の分周・DMA のライン表・アプリ時間の窓**をこの表から作る
//   - 表に無い組み合わせを弾く
// 【やらないこと（T6 へ）】
//   - PIO プログラムそのものの作り直し（水平タイミングを変えるには要る）
//   - `render.c` の frame 幾何（`VGA_V_ACTIVE` / `VGA_V_TOTAL` の直接参照）
//     → いまは `vga_timing_check_render()` で「記述子とコンパイル時定数が一致するか」を
//       実行時に確かめるだけにしてある。食い違えば起動時に分かる。
#ifndef SGNANO_VIDEO_TIMING_H
#define SGNANO_VIDEO_TIMING_H

#include <stdbool.h>
#include <stdint.h>

// 水平周波数の系統。モニタ側の対応で決まるので、これを軸に組み合わせを制限する
typedef enum {
    VGA_FREQ_31K = 0, // 31.5kHz（VGA。640x480 / 縦2倍の 320x240 など）
    VGA_FREQ_24K,     // 24.8kHz（PC-98 基準の 640x400）
    VGA_FREQ_15K,     // 15.75kHz（RGB モニタ・SCART 系）
    VGA_FREQ_COUNT
} vga_freq_t;

// 1つの表示タイミング。
//
// 水平は「ドット」単位（1ドット = `clks_per_dot` sysclk）:
//     h_visible = src_w * h_repeat
//     h_active  = h_margin_left + h_visible + h_margin_right
//     h_total   = h_active + h_fp + h_sync + h_bp
// 垂直は「走査線」単位:
//     v_visible = src_h * v_repeat
//     v_active  = v_margin_top + v_visible + v_margin_bottom
//     v_total   = v_active + v_fp + v_sync + v_bp
typedef struct {
    const char *name; // ログに出す名前
    vga_freq_t freq;

    uint16_t clks_per_dot; // ドットクロック = clk_sys / これ（整数分周のみ）
    uint16_t src_w, src_h; // 描画側が作る画素数
    uint8_t h_repeat, v_repeat; // 出力時に何倍に引き伸ばすか
    uint16_t h_margin_left, h_margin_right;
    uint16_t v_margin_top, v_margin_bottom;
    uint16_t h_fp, h_sync, h_bp;
    uint16_t v_fp, v_sync, v_bp;

    bool h_sync_negative; // true = 負論理（同期期間が Low）
    bool v_sync_negative;
    bool csync; // HSYNC ピンへ複合同期を出す（15kHz 系で使う）

    // ラインバッファのリングの幾何。**周波数ごとに違う**（T3 で判明）。
    //   ring_lines … 使う本数。`v_active` を割り切ること（スロットの対応をフレーム間で保つため）
    //   ring_lead  … 表示ラインから何本先まで作っておくか。`ring_lines - 2` 以下
    // 31kHz は 480 が 32 で割り切れるので 32/28 が使えたが、
    // **24kHz は v_active 400、15kHz は 240** なので 32 では割り切れない。
    // さらに 15kHz はブランキングが 22 ラインしかなく、先行 28 では
    // 「次フレームの先頭に着手できるライン」が表示期間に食い込む。
    uint8_t ring_lines, ring_lead;

    // アプリ時間の窓（表示ライン番号）。
    // `app_done_line` は描画が終わる目安（実測値。診断の基準に使うだけ）。
    // `app_deadline_line` は**強制開始の期限**で、ここは効き方が決まっている:
    //   次フレームのペア0に着手できるラインより**前**に置くこと。
    //   さもないと強制開始の瞬間に両コアが同時に着手し、表示用 DMA が
    //   「1ライン分の先行」を失う（docs/notes/video.md の該当項を参照）。
    uint16_t app_done_line;
    uint16_t app_deadline_line;

    bool implemented; // false なら選ぼうとするとエラーにする
} vga_timing_t;

// 表の引き方
unsigned vga_timing_count(void);
const vga_timing_t *vga_timing_get(unsigned index);
const vga_timing_t *vga_timing_find(vga_freq_t freq, uint16_t src_w,
                                    uint16_t src_h);
const vga_timing_t *vga_timing_current(void);
void vga_timing_set_current(const vga_timing_t *t);

// ---- 「いまの周波数」の状態（T4）----
// **タイミング層が1つだけ持つ状態**。起動時は 31kHz。
// モード0（表示なし）は PIO にも同期にも触らないので、**この値を読むだけで書き換えない**。
// 他のモードは選ばれたときに書き換える。
vga_freq_t vga_timing_freq(void);
const char *vga_timing_freq_name(vga_freq_t f);
// 解像度を選ぶ。表に無い / PIO プログラムが無い / 検査に落ちる場合は理由を返す（NULL なら成功）。
// **成功したときだけ「いまの周波数」が変わる。**
const char *vga_timing_select(vga_freq_t freq, uint16_t src_w, uint16_t src_h);
// 実装済みの行を表の順に巡回して、次のものを返す（`D` キー）。無ければ NULL
const vga_timing_t *vga_timing_next_implemented(const vga_timing_t *from);
// 表示タイミングを差し替える（PIO プログラムごと作り直す）。成功なら NULL、
// 駄目なら理由を返して**元のまま**にする。定義は vga.c（表示経路を止める必要があるため）
const char *vga_set_timing(const vga_timing_t *t);

// 導出値（表には持たず、必要なときに計算する）
static inline uint16_t vga_timing_h_visible(const vga_timing_t *t) {
    return (uint16_t)(t->src_w * t->h_repeat);
}
static inline uint16_t vga_timing_v_visible(const vga_timing_t *t) {
    return (uint16_t)(t->src_h * t->v_repeat);
}
static inline uint16_t vga_timing_h_active(const vga_timing_t *t) {
    return (uint16_t)((t->h_margin_left + vga_timing_h_visible(t)) +
                      t->h_margin_right);
}
static inline uint16_t vga_timing_v_active(const vga_timing_t *t) {
    return (uint16_t)((t->v_margin_top + vga_timing_v_visible(t)) +
                      t->v_margin_bottom);
}
static inline uint16_t vga_timing_h_total(const vga_timing_t *t) {
    return (uint16_t)(((vga_timing_h_active(t) + t->h_fp) + t->h_sync) +
                      t->h_bp);
}
static inline uint16_t vga_timing_v_total(const vga_timing_t *t) {
    return (uint16_t)(((vga_timing_v_active(t) + t->v_fp) + t->v_sync) +
                      t->v_bp);
}
static inline uint16_t vga_timing_v_sync_start(const vga_timing_t *t) {
    return (uint16_t)(vga_timing_v_active(t) + t->v_fp);
}
static inline uint16_t vga_timing_v_sync_end(const vga_timing_t *t) {
    return (uint16_t)(vga_timing_v_sync_start(t) + t->v_sync);
}
// 1ラインの sysclk 数。PIO のプログラムはこれに合わせて作る
static inline uint32_t vga_timing_line_clks(const vga_timing_t *t) {
    return (((uint32_t)vga_timing_h_total(t) * t->clks_per_dot));
}

// ローレゾ専用のタイミング（モード6）か。スロット（PIO が1ラインに取る画素数）が
// 640 に満たないもの。**この間はテキスト面とフレームバッファを出せない**（どちらも 640 幅で作る）
static inline bool vga_timing_is_native_lowres(const vga_timing_t *t) {
    return (((uint16_t)(vga_timing_h_active(t) / t->h_repeat) < 640u));
}

// 妥当性の検査。問題があれば理由を返す（NULL なら OK）
const char *vga_timing_validate(const vga_timing_t *t);
// いま載っている PIO プログラムと記述子が噛み合うか（T3 の段階では 31kHz 固定）
const char *vga_timing_check_pio(const vga_timing_t *t);
// render.c が前提にしているコンパイル時定数と記述子が一致するか
const char *vga_timing_check_render(const vga_timing_t *t);
// 次フレームの先頭ペアに着手できる表示ライン（= v_total - ring_lead + 1）。
// **アプリ時間の期限はこれより前に置くこと**（同時着手を避けるため。docs/notes/video.md 参照）
static inline uint16_t vga_timing_first_start_line(const vga_timing_t *t) {
    return (uint16_t)((vga_timing_v_total(t) - t->ring_lead) + 1);
}

void vga_timing_print(const vga_timing_t *t);
void vga_timing_print_table(void);

#endif
