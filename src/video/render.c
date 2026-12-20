// ペア単位の2コア描画パイプライン（第5段階 S1。2026-10-16 に取り合いの形へ。2026-10-17 に core1 を M33BEATOS にした形へ）
//
// 【2026-10-17】ワーカー 0 = core0（ベアメタル。スレッドモードの描画のループ。割り込みはライン割り込みだけなので予約もする）、
// ワーカー 1 = core1 の「描画の手伝い」のタスク（M33BEATOS のいちばん高い優先度）。手伝いは表示の余裕が RENDER_HELP_ON ラインを切ったら
// core0 のライン割り込みが doorbell で起こし、RENDER_HELP_OFF ライン以上に戻るか、取れるペアが無くなったら眠る。core1 では USB などの割り込みが
// 手伝いを止めることがあるので予約はしない。決め方の模擬は scripts/test_pairs_rtos.py（モード 5 で core1 が描く時間 約 27%）
//
// ペア k は表示ライン 2k / 2k+1。**描くペアは決め打ちしない**: 共有の「次のペア」をスピンロックを取ったワーカー（いまは core0 と core1）が
// 1 つずつ取っていく（以前は core0 = 偶数ペア、core1 = 奇数ペアの決め打ちで、片方が遅れるとその分のペアが表示に間に合わず歯抜けになった。
// 取り合いにすれば、もう片方が代わりに描く。ワーカーを増やす（複数の MCU でラインを作る）ための布石でもある）。
//   - 取る（claim_locked）: ロックの中で、表示に間に合わないペアは飛ばし、ring_lead より先は取らない。取ったワーカーは、持っているペアの
//     いちばん前を render_busy_f / render_busy_abs に公開してから、共有の次のペアを進める（読み手は「次のペア」を先に、「持っているペア」を後に読む）
//   - フレーム f が描き終わった = 共有の次のペアが f より後のフレームで、どのワーカーも f 以前のペアを持っていない（render_frame_done）
//   - 先読み: 手順5 で次のペアを先に取って（予約）その先頭ラインの取得を起動する。**予約するのは割り込みで止められないワーカーだけ**（core1）。
//     core0 は予備IRQ（0xC0）で描くので USB（0x80）に止められることがあり、予約したペアを抱えたまま止まると歯抜けになる
// 1ペアの手順（SPEC §4.3）:
//   1. y0 の取得を起動（前のペアの手順5で起動済みなら不要）
//   2. （S4以降）ローレゾライン k の描画。手順1の転送時間を隠す
//   3. y0 の完了待ち -> y1 の取得を起動
//   4. y0: CLUT展開 -> テキスト合成 -> 完了を公開
//   5. y1 の完了待ち -> （予約できるワーカーなら）次のペアを予約し、その先頭ラインの取得を先行起動
//   6. y1: CLUT展開 -> テキスト合成 -> 完了を公開
//
// スロットはペアを取ったワーカーだけが書く（同じペアを 2 つのワーカーが取ることは無い。ring_lead より先を取らないので、表示中のスロットも書かない）。
// 待ちにはすべて上限を設ける（超えたら render_timeout[] を増やして打ち切る）。

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/structs/timer.h"
#include "video/render.h"
#include "video/video.h"
#include "video/vga_internal.h"
#include "video/timing.h"
#include "video/text.h"
#include "video/mcursor.h"
#include "video/lowres.h"
#include "video/bitmap8.h"
#include "m33beatos.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/mpu.h"
#include "video/vtrace.h"
#include "core0/c0task.h"
#if SGNANO_VTRACE
volatile uint32_t vtrace_buf[VTRACE_N][2];
volatile uint32_t vtrace_n, vtrace_arm, vtrace_frozen, vtrace_left;
#endif

// 取得DMAの完了待ちの上限。1回の取得は最長でも 50us 程度（RGB555 で2本同時のとき）なので、
// 約0.4ms で打ち切る（ライン周期 31.7us の十数倍）
#define COPY_WAIT_GUARD 20000u
// 【2026-12-04】取得の完了・待たせの解除を待つ所は、空回りせず WFE で眠る（ユーザー指示: ワーカーの熱い道の
// 空回りをやめる）。起こすのは取得の完了の割り込み・待たせの解除・返事（どれも __sev）と、ライン割り込みの
// 毎ラインの __sev（vga.c の心拍。どの待ちも 1 ライン以内に上限の時間を見直せる）。上限は時間で見る
#define FETCH_WAIT_US 400u
// core1 が待機状態に入るのを待つ上限（約2ms。1ペア + 取得待ちの打ち切りより十分長い）
#define HALT_WAIT_GUARD 500000u

volatile uint32_t render_slot_ready[VGA_RING_LINES];
volatile uint32_t render_next_f, render_next_abs;
volatile uint32_t render_busy_f[RENDER_WORKERS],
    render_busy_abs[RENDER_WORKERS];
volatile uint32_t render_core_beat[RENDER_WORKERS],
    render_core_pairs[RENDER_WORKERS];
volatile uint32_t render_late_lines[RENDER_WORKERS];
volatile uint32_t render_rescue_count;
// 画面の写し（2026-10-23、ファイラーの Alt+PrintScreen。2026-10-29 に一本化）: 合成し終えたライン render_cap_y0 .. +render_cap_n-1 を render_cap_buf（SRAM）へ写す。
// 窓を決めるのはアプリ時間だけ（ワーカーが描いていない間）。写したら render_cap_done[k] を立てる（2 つのワーカーが別々のラインを書くのでバイトで持つ）
uint16_t *volatile render_cap_buf;
volatile uint32_t render_cap_y0, render_cap_n;
volatile uint8_t render_cap_done[RENDER_CAP_MAX];
volatile uint32_t render_pair_max_us[2];
// 【2026-12-04】1 ペアの描く時間の最大（ペアの時間から FB の取得の待ちを引いたもの）。
// FB のあるモードでは、フレームの最初のペアが帰線の間に取得を約 8 ライン待つので、
// render_pair_max_us は待ちに埋もれて描画の重さの目安にならない（ファイラーで 287µs）
volatile uint32_t render_draw_max_us[2];
static uint32_t pair_wait_us[2]; // いま描いているペアで取得を待った µs（wait_line が足す）
// 描く時間の合計（ペアの時間 − 取得の待ち。稼働率はこれで数える。2026-12-04）と、
// ペアの中で取得を待った時間の合計
volatile uint32_t render_draw_sum_us[2], render_pair_wait_sum_us[2];
volatile uint32_t render_timeout[2];
volatile bool
    render_helper_active; // 手伝いが起きている（ライン割り込みが立てて doorbell を鳴らし、手伝いが眠るときに下ろす）
static int help_db = -1;  // core0 -> core1 の doorbell（手伝いを起こす）
static mb_sem_t help_sem;
volatile uint32_t render_help_wakes;

// ---- フレームバッファ形式 ----
// CLUT モードでは、DMA でパックドデータをリングスロットの「後ろ側」へ読み込み、
// CPU がそれを同じスロット内で前方へ展開する（別バッファを使わずに済む）。
//   CLUT8: 640B を オフセット640 へ置き、src[i] -> dst[2i..2i+1]
//   CLUT4: 320B を オフセット960 へ置き、src[i] -> dst[4i..4i+3]
static const uint8_t *volatile fb_base; // core1 が FB を差し替え、core0 の描画が読む（監査 M2-13）
#if SGNANO_PSRAM_FB
static vga_mode_t fb_mode = VGA_MODE_RGB555;
#else
static const vga_mode_t fb_mode = VGA_MODE_NONE; // 取得しないので固定
#endif
static uint32_t fb_stride = ((VGA_H_ACTIVE * 2));
static uint32_t copy_words = ((VGA_H_ACTIVE / 2));
static uint32_t copy_dst_off = 0;

static uint32_t backdrop2 =
    0; // VGA_MODE_NONE の背景色（2ピクセル分に複製した値）
// 【2026-10-05】FB を隠す（ファイラーの F2）。表示経路を作り直さずに、FB の取得をやめて背景色で塗る。
// 1ペアの中で変わらないよう、ペアの先頭で1回だけ読む
static volatile bool fb_hidden;
#if SGNANO_PSRAM_FB
static uint16_t palette[VGA_PALETTE_SIZE]; // CLUT8 用（ネイティブ形式）
static uint32_t
    palette4x2[256]; // CLUT4 用: パックド1バイト -> 2ピクセル分の32bit
#endif

#if SGNANO_PSRAM_FB
static uint dma_copy[2]; // 取得ch（コアごとに1本）
#endif

// ---- ペア ----
typedef struct {
    uint32_t f;   // フレーム番号（video_start_seq と比べる）
    uint32_t k;   // ペア番号（フレーム内 0..rg_pairs-1）
    uint32_t y0;  // 先頭の表示ライン（0..rg_v_active-1）
    uint32_t abs; // その絶対ライン番号
} pair_t;
// ---- 共有の次のペア（ロック rg_lock の中でだけ読み書きする。読み手向けの写しは render_next_f / render_next_abs）----
static pair_t sh;
static spin_lock_t *rg_lock;
// ---- ワーカーごと（書き手はそのワーカーのみ）----
static bool may_reserve
    [RENDER_WORKERS]; // 予約してよい（割り込みで止められない）ワーカー
static uint32_t
    prefetch_y[RENDER_WORKERS]; // 先行起動済みの取得ライン（0xFFFFFFFF = なし）
static volatile pair_t
    helper_pair; // core1 が現在描いているペアの写し（core0 の救済用）
static volatile bool helper_pair_valid; // helper_pair が有効

// ---- フレームの幾何（T6）----
// **記述子から `render_start()` で1回だけ写す。** 描画の熱い経路から構造体をたどらないため。
// マスクで索引するので `ring_lines` は2のべき乗であること（`timing.c` の検査が保証する）。
static uint16_t rg_v_active = VGA_V_ACTIVE;
// ビットマップ面（モード 7）の表示ライン数（高さの 2 倍。200 か 240）
static uint16_t rg_bm8_lines = BM8_LINES;
static uint16_t rg_bm8_top = ((
    (VGA_V_ACTIVE - BM8_LINES) /
    2u)); // ビットマップ面（モード 7）とその間のテキストの先頭ライン（2026-10-23）
static uint16_t rg_v_total = VGA_V_TOTAL;
static uint16_t rg_pairs = ((VGA_V_ACTIVE / 2));  // 1フレームのペア数
static uint16_t rg_mask = ((VGA_RING_LINES - 1)); // スロット索引のマスク
static uint16_t rg_lead = VGA_RING_LEAD; // 表示ラインから何本先まで作るか
static uint16_t rg_prime = ((VGA_RING_LEAD / 2)); // 先詰めするペア数（偶数）
static uint16_t rg_words =
    ((VGA_H_ACTIVE / 2)); // 1ラインの語数（320幅なら160）
// ローレゾ面の縦倍率。**記述子の `v_repeat` ではない。**
// `v_repeat` は「元の解像度を走査線に何倍で出すか」で、640x480 は等倍なので 1。
// 一方ローレゾ面は**常に 240 行**で、表示の高さいっぱいに広げる。したがって
//     ローレゾの縦倍率 = 表示の有効ライン数 / 240
// 640x480 なら 2（ペアで同じ行）、15kHz の 240 ライン なら 1（1ラインごとに別の行）。
// **ここを `v_repeat` にしていたため、31kHz で 480 行ぶん描いてしまい pair_max が
// 56/59us -> 91/93us に跳ね上がった**（2026-09-27 実測）。
static uint8_t rg_lr_vscale = 2;
// ---- 320幅・256幅ネイティブのための幾何（T6 の仕上げ）----
// 映像のある範囲（上下の余白はライン表が黒ラインを指すので、ここでは何も作らない）
static uint16_t rg_vis_top = 0, rg_vis_bottom = VGA_V_ACTIVE;
static uint16_t rg_lr_rows = LR_H; // ローレゾの行数（ネイティブなら src_h）
// テキスト面は 640 幅のスロットにしか重ねない（320幅で重ねると左半分が2倍で出るだけ）
static bool rg_text_ok = true;
// 左右の余白（ワード）。31kHz の 256幅は 320幅のスロットの両端 32 画素が余白になる。
// 余白は**背景色**で塗る（ローレゾ面はその内側にしか書かないので、塗らないと前の中身が残る）
static uint16_t rg_ml_words = 0, rg_mr_words = 0;
static bool rg_lr_256 =
    false; // 640 幅タイミングのままローレゾ面を 256x224 中央表示（2026-11-29、ABI 5.22）

volatile bool render_halt =
    true; // true: 描画を止める（core0 のループも手伝いも描かない）

// ============================ CLUT 展開 ============================
#if SGNANO_PSRAM_FB

// CLUT8: 1バイト=1ピクセル。4バイトずつ読み、2ワードずつ書く
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(expand_clut8)(uint16_t *slot) {
    const uint32_t *s = (const uint32_t *)((uint8_t *)slot +
                                           ((VGA_H_ACTIVE * 2) - VGA_H_ACTIVE));
    uint32_t *d = (uint32_t *)slot;
    for (unsigned i = 0; (i < (VGA_H_ACTIVE / 4)); (i++)) {
        const uint32_t w = s[i]; // 先に読む（書き込みが追い越さないため）
        const uint32_t p0 = palette[(w & 0xffu)],
                       p1 = palette[((w >> 8) & 0xffu)];
        const uint32_t p2 = palette[((w >> 16) & 0xffu)],
                       p3 = palette[(w >> 24)];
        d[(i * 2)] = ((p0 | (p1 << 16))); // 低位ハーフワードが左のピクセル
        d[((i * 2) + 1)] = ((p2 | (p3 << 16)));
    }
}

// CLUT4: 1バイト=2ピクセル（上位ニブルが左）。4バイト(=8ピクセル)ずつ読み、4ワード書く
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(expand_clut4)(uint16_t *slot) {
    const uint32_t *s =
        (const uint32_t *)((uint8_t *)slot +
                           ((VGA_H_ACTIVE * 2) - (VGA_H_ACTIVE / 2)));
    uint32_t *d = (uint32_t *)slot;
    for (unsigned i = 0; (i < (VGA_H_ACTIVE / 8)); (i++)) {
        const uint32_t w = s[i]; // 先に読む
        d[(i * 4)] = palette4x2[(w & 0xffu)];
        d[((i * 4) + 1)] = palette4x2[((w >> 8) & 0xffu)];
        d[((i * 4) + 2)] = palette4x2[((w >> 16) & 0xffu)];
        d[((i * 4) + 3)] = palette4x2[(w >> 24)];
    }
}

#endif // SGNANO_PSRAM_FB

// VGA_MODE_NONE: スロットを背景色1色で埋める（PSRAM から取得しない）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(fill_backdrop)(uint16_t *slot,
                                               uint32_t color2) {
    uint32_t *d = (uint32_t *)slot;
    for (unsigned i = 0; (i < rg_words); (i++))
        d[i] = color2;
}

// ============================ 取得（PSRAM -> リング）============================
#if SGNANO_PSRAM_FB

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

// 【2026-10-17】取得の DMA は同時に 1 本だけ走らせる。PSRAM（QMI）は続いた番地をまとめて速く読むが、2 本が別々の番地を交互に読むと
// 1 語ごとにコマンドを出し直すことになり、1 ラインの取得が 25µs -> 120µs になった。core1 の手伝いとアプリ時間のはみ出し（取得の間
// アプリのコアを待たせる形）が重なると、2 つのワーカーのペアの始まりがそろい、両方の取得が毎回重なって表示に追いつけなくなった
// （C の窓を開くたびに作り直し）。始める前に、もう片方の取得が走っていれば終わるのを待つ（DMA なので CPU なしで終わる）。
// 確かめと開始を取り合わないよう、ハードウェアのスピンロックの中で
static spin_lock_t *fetch_lock;
volatile uint32_t render_fetch_waits; // もう片方の取得を待った回数
volatile uint8_t render_fetch_serial =
    1; // 切り分け用（SWD から 0 を書くと 1 本ずつにしない）
static __attribute__((noinline)) void __not_in_flash_func(copy_start)(
    unsigned c, uint32_t y,
    uint16_t *slot) { // 呼ぶ所が多いので展開しない（SRAM）
    const uint ch = dma_copy[c], other = dma_copy[(c ^ 1u)];
    const uint32_t save = spin_lock_blocking(fetch_lock);
    if ((render_fetch_serial &&
         (dma_hw->ch[other].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS))) {
        render_fetch_waits++;
        for (uint32_t g = COPY_WAIT_GUARD;
             ((dma_hw->ch[other].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) && g);
             (g--))
            tight_loop_contents();
    }
    dma_hw->ch[ch].read_addr = (uint32_t)(fb_base + (y * fb_stride));
    dma_hw->ch[ch].write_addr = (((uint32_t)slot + copy_dst_off));
    dma_channel_set_trans_count(ch, copy_words, true);
    spin_unlock(fetch_lock, save);
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

volatile uint32_t render_copy_wait_max_us
    [2]; // 取得の完了待ちの最長（切り分け用、2026-10-17）
volatile uint32_t render_core0_idle_us;
// 待ち時間の合計（2026-10-18、パイプライン化の前の測り）: ワーカーごとに、取得の完了を待った µs・ペアにかけた µs・ペアの数（SWD で読む）
volatile uint32_t render_wait_sum_us[2], render_pair_sum_us[2],
    render_pair_cnt[2];
// 取得の待ちが 50µs を超えたときの様子（切り分け用の環、2026-10-17）: 時刻 | ワーカー<<28 | 待った µs、印（bit0 はみ出し・bit1 手伝いが描いている・
// bit2 手伝いが起きている・bit3 止めを頼んでいる・bit4 止まった返事・bit5 Ruby の待たせ）、core1 のタスク、DMA の取得の読み出し位置
volatile uint32_t render_slow_log[16][4], render_slow_n;
static volatile bool helper_busy;
static volatile uint32_t park_req, park_ack;
static __attribute__((noinline)) void
__not_in_flash_func(copy_wait)(unsigned c) {
    const uint ch = dma_copy[c];
    uint32_t guard = COPY_WAIT_GUARD;
    const uint32_t t = timer_hw->timerawl;
    while (((dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) && guard))
        guard--;
    const uint32_t us = ((timer_hw->timerawl - t));
    render_wait_sum_us[c] += us;
    if ((us > render_copy_wait_max_us[c]))
        render_copy_wait_max_us[c] = us;
    if ((us > 50u)) {
        volatile uint32_t *e = render_slow_log[((render_slow_n++) & 15u)];
        e[0] = t;
        e[1] = (((c << 28) | us));
        e[2] =
            (((((((uint32_t)video_app_overrun | ((uint32_t)helper_busy << 1)) |
                 ((uint32_t)render_helper_active << 2)) |
                (park_req ? 8u : 0u)) |
               (park_ack ? 16u : 0u)) |
              (render_park_on ? 32u : 0u)));
        e[3] = (uint32_t)(uintptr_t)mb_cur;
    }
    if ((!guard))
        render_timeout[c]++;
}

#else // フレームバッファ無しのビルド: 取得は一切行わない
#define copy_start(c, y, slot) ((void)0)
#define copy_wait(c) ((void)0)
#endif

// 合成し終えたラインを写しの受け場へ（窓の中で、まだ写していなければ）。1 ラインの 640 画素で約 2µs、写す間（1 フレームに数〜十数ライン）だけ
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと */
static __attribute__((noinline)) void
__not_in_flash_func(cap_line)(const uint16_t *slot, uint32_t y) {
    const uint32_t k = ((y - render_cap_y0));
    if (((k >= render_cap_n) || render_cap_done[k]))
        return;
    const uint32_t *s = (const uint32_t *)slot;
    uint32_t *d = (((uint32_t *)render_cap_buf + (k * rg_words)));
    for (unsigned i = 0; (i < rg_words); (i++))
        d[i] = s[i];
    __dmb();
    render_cap_done[k] = 1u;
}

// 1ラインを仕上げて公開する。奥から順に FB -> ローレゾ面 -> テキスト面 -> マウスカーソル の順で重ねる。
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(finish_line)(unsigned c, bool lr_on,
                                                    bool fb_off, uint16_t *slot,
                                                    uint32_t y, uint32_t abs) {
    // ローレゾ面が表示範囲すべて不透明なら、下のレイヤは完全に隠れるので
    // CLUT展開も背景色塗りも省ける（lr_overlay が全ワードを上書きする）
    const bool hidden = ((lr_on && lr_line_opaque(c)));
    const bool bm =
        bm8_on; // ビットマップ面（モード 7、2026-10-23）: FB の代わりにいちばん奥
    // そのラインの背景色（ラスタリストに指定があればそちら。2026-10-28）
    uint32_t bd2 = backdrop2;
    const vga_raster_t *const rr = vga_raster_at(y);
    if ((rr && (rr->flags & VGA_RASTER_BACKDROP)))
        bd2 = (((uint32_t)rr->backdrop | ((uint32_t)rr->backdrop << 16)));
    if (bm) {
        const uint32_t by = ((y - rg_bm8_top));
        if (((by < rg_bm8_lines) && (rg_words == BM8_W)))
            bm8_line(slot, by);
        else
            fill_backdrop(slot, bd2);
    } else if ((!hidden)) {
#if SGNANO_PSRAM_FB
        if (fb_off) {
            if ((!lr_on))
                fill_backdrop(slot, bd2);
            // FB 無し・隠している
        } else if ((fb_mode == VGA_MODE_CLUT8))
            expand_clut8(slot);
        else if ((fb_mode == VGA_MODE_CLUT4))
            expand_clut4(slot);
#else
        (void)fb_off;
        if ((!lr_on))
            fill_backdrop(slot, bd2);
#endif
    }
    if (lr_on) {
        lr_overlay(c, slot, fb_mode, bd2);
        if (rg_ml_words) { // 左右の余白（256幅ネイティブのときだけ）
            uint32_t *d = (uint32_t *)slot;
            for (unsigned i = 0; (i < rg_ml_words); (i++))
                d[i] = bd2;
            d += ((rg_words - rg_mr_words));
            for (unsigned i = 0; (i < rg_mr_words); (i++))
                d[i] = bd2;
        }
    }
    if (rg_text_ok) {
        if ((!bm))
            text_overlay_line(slot, y); // テキスト面を重ねる（SRAM のみ参照）
        else {
            const uint32_t ty = ((y - rg_bm8_top));
            if ((ty < rg_bm8_lines))
                text_overlay_line(slot, ty);
        } // モード 7 はビットマップに合わせて 25 行（320x240 は 30 行）
        mcursor_overlay(
            slot,
            y); // マウスカーソル（いちばん手前、2026-10-10。640 幅のときだけ）
    }
    if (render_cap_buf)
        cap_line(slot, y); // 画面の写し（2026-10-23）
    __dmb();               // 中身を書き終えてから完了を公開する
    render_slot_ready[(y & rg_mask)] = abs;
}

// 表示ライン y に出すローレゾの行。出さないライン（上下の余白・ローレゾの下端より下）は -1
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline int __not_in_flash_func(lr_row_of)(uint32_t y) {
    if (((y < rg_vis_top) || (y >= rg_vis_bottom)))
        return -1;
    const uint32_t r = (((y - rg_vis_top) / rg_lr_vscale)); // 縦倍率は 1 か 2
    return (((r < rg_lr_rows) ? (int)r : -1));
}

// ============================ ペアの進め方 ============================

// 次のペアへ（+1 ペア = +2 ライン。フレームを跨ぐときはブランキング分を足し、フレーム番号を進める）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(pair_next)(pair_t *p) {
    p->k++;
    p->y0 += 2u;
    p->abs += 2u;
    if ((p->k >= rg_pairs)) {
        p->k = 0;
        p->y0 = 0;
        p->abs += ((rg_v_total - rg_v_active));
        p->f++;
    }
}

// 共有の次のペアを 1 つ取る（rg_lock を取ってから呼ぶ）。d = 表示中の絶対ライン。
// held = このワーカーがもうペアを持っている（予約のとき）: 持っているペアのいちばん前は変わらないので公開し直さない。
// 取れなければ false（そのフレームの開始が出ていない・ring_lead より先）。表示に間に合わないペアは飛ばす（underrun は表示側で数える）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
// 1 ペアに 1〜2 回しか呼ばないので、大きさを優先して組む（-O3 の展開で 0.4KB あった。SRAM が少ないため）
static __attribute__((optimize("Os"))) bool
__not_in_flash_func(claim_locked)(unsigned c, pair_t *out, uint32_t d,
                                  bool held);
static bool __not_in_flash_func(pair_fetched)(uint32_t abs0);
static bool
__not_in_flash_func(claim_locked)(unsigned c, pair_t *out, uint32_t d,
                                  bool held) {
    bool got = false;
    for (uint32_t guard = (rg_pairs + 4u);;) {
        // 表示ラインより何フレームも遅れている場合、フレーム単位で一気にジャンプ（guard 枯渇による render_timeout を防止）
        if ((((int32_t)((sh.abs + rg_v_active) - (d + 2u)) < 0) &&
             ((int32_t)((sh.f + 1u) - video_start_seq) < 0))) {
            sh.k = 0;
            sh.y0 = 0;
            sh.abs += rg_v_total;
            sh.f++;
            continue;
        }
        if (((int32_t)(sh.f - video_start_seq) >= 0))
            goto out; // そのフレームの「開始」が出ていない（アプリ時間）
        if (((int32_t)(sh.abs - (d + 2u)) >= 0))
            break; // 間に合う
        if ((!(guard--))) {
            render_timeout[c]++;
            goto out;
        }
        pair_next((&sh)); // 間に合わない: 飛ばす
    }
    if (((int32_t)((sh.abs + 1u) - d) > (int32_t)rg_lead))
        goto out; // 先行しすぎない（表示中のスロットを上書きしないため）
    // 【2026-12-04】FB を取得しているモードでは、2 ラインとも取得が済んだペアだけを取る。以前は
    // 取ってからペアの中（wait_line）で取得の完了を空回りで待ち、ファイラーで Core 0 の 6 割強が
    // その待ちだった。取れなければ描画のループへ戻り、WFE で眠る（取得の完了の割り込みで起きる）
    if ((!pair_fetched(sh.abs)))
        goto out;
    *out = sh;
    if ((c == 1)) {
        helper_pair = sh;
        __dmb();
        helper_pair_valid = true;
    }
    if ((!held)) {
        render_busy_f[c] = sh.f;
        render_busy_abs[c] = sh.abs;
        __dmb();
    } // 持っているペアを先に公開してから進める
    pair_next((&sh));
    got = true;
out:
    render_next_f = sh.f;
    render_next_abs = sh.abs; // 読み手向けの写し（持っているペアの公開のあと）
    return got;
}

// 読み手（ライン割り込み・フレームの進め方）: render_next_* を先に、持っているペアを後に読む（取る側はその逆の順に書く）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
uint32_t __not_in_flash_func(render_earliest_abs)(void) {
    uint32_t a = render_next_abs;
    __dmb();
    for (unsigned c = 0; (c < RENDER_WORKERS); (c++)) {
        const uint32_t b = render_busy_abs[c];
        if (((b != RENDER_NONE) && ((int32_t)(b - a) < 0)))
            a = b;
    }
    return a;
}
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
bool __not_in_flash_func(render_frame_done)(uint32_t f) {
    uint32_t n = render_next_f;
    __dmb();
    for (unsigned c = 0; (c < RENDER_WORKERS); (c++)) {
        const uint32_t b = render_busy_f[c];
        if (((b != RENDER_NONE) && ((int32_t)(b - n) < 0)))
            n = b;
    }
    return (((int32_t)(n - f) > 0));
}

// 持っていたペアを描き終えた（完了は finish_line で公開済み）: 持っているペアを「無し」に
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(release)(unsigned c) {
    if ((c == 1)) {
        helper_pair_valid = false;
        __dmb();
    }
    render_busy_f[c] = RENDER_NONE;
    render_busy_abs[c] = RENDER_NONE;
}

// ---- アプリのコアを待たせる（2026-10-11、測定。2026-10-17 から向きが逆: core0 の描画が core1 を待たせる）----
volatile bool render_park_on;
volatile bool
    render_park_diag_off; // 切り分け用（2026-10-31）: SWD で 1 を書くと render_park_on を見ない（待たせを外したときの速さと乱れを測る）
volatile uint32_t
    render_park_ack_max_us; // core1 が止まったと返すまでの最長（切り分け用、2026-10-17）
volatile uint32_t render_park_count, render_park_timeouts, render_park_us;
static int park_db = -1;

// core1 の doorbell の割り込み（優先度 0x40。USB より高い）: 手伝いを起こす・取得が終わるまで SRAM の中で待つ（上限 0.5ms）。
// 待つのは手伝いがペアを描いていないときだけ（描いているなら core1 のアプリは止まっているので、待たせる必要が無い）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
// 【2026-10-31、ユーザー指示】待たせを割り込みの中の空回りから RTOS の関所（mb_gate_*）に替えた（render_park_yield、SWD で 0 にすると元の形）。
// 閉じている間、core1 は QMI に触らないと印を付けたタスク（アイドル・描画の手伝い・USB・UART の受け取り）だけを走らせ、
// Ruby・Python・SGX・アプリなどは取得が終わるまで選ばれない。待たせている間も USB などが進む。
// 返事（park_ack）は、core1 が QMI に触らなくなってから: いまのタスクに印があり、ほかの割り込みの途中でもなければすぐ。
// そうでなければ PendSV が前のタスクを保存して印のあるタスクを選んだところ（gate_hook）。Ruby の tick（フラッシュの mrb_tick を呼ぶ）は閉じている間止める
// 【MPU の安全装置】印のあるタスクでも QMI に触る道が残っていた（USB のタスクがファイルの中身を PSRAM へ写す。fifo_stall 7,609）。
// 関所が閉じている間は core1 の MPU でフラッシュ・PSRAM（0x10000000〜0x1FFFFFFF）を触れなくし、触ったら MemManage の中で
// 取得が終わるまで空回りで待って（いままでの待たせと同じ、上限 2ms）、MPU を外して触った命令からやり直す。触った PC は数えて残す（render_qg_*）
volatile bool render_park_yield = true;
void rb_tick_gate(bool closed); // rbtick.c
static bool gate_on;
volatile uint32_t render_qg_faults, render_qg_fault_us, render_qg_last_pc,
    render_qg_last_addr, render_qg_waits, render_qg_yields;
#define QG_LOG 16u
volatile uint32_t render_qg_pc[QG_LOG], render_qg_lr[QG_LOG],
    render_qg_ipsr[QG_LOG]; // 触った PC・戻り先・例外の番号（巡回）
static inline void __not_in_flash_func(qg_mpu)(bool on) {
    mpu_hw->ctrl = ((
        on ? M33_MPU_CTRL_ENABLE_BITS
           : 0u)); // PRIVDEFENA = 0: 下の 3 つの区画の外（フラッシュ・PSRAM）は触れない
    __dsb();
    __isb();
}
static void __not_in_flash_func(gate_hook)(
    void) { // PendSV が前のタスクを保存して、印のあるタスクを選んだ
    const uint32_t sq = park_req;
    if ((sq && gate_on)) {
        qg_mpu(true);
        park_ack = sq;
        __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
        __sev(); // 返事を待つ Core 0 を起こす
    }
}
static void __not_in_flash_func(park_gate)(void) {
    const uint32_t sq = park_req;
    if (sq) {
        if ((!gate_on)) {
            gate_on = true;
            rb_tick_gate(true);
        }
        if (mb_gate_close_isr()) {
            qg_mpu(true);
            park_ack = sq;
            __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
            __sev(); // 返事を待つ Core 0 を起こす
        } // いまのタスクに印がある: MPU を入れてすぐ返事（ほかの割り込みの途中でも、触れば MPU が止める）
        vtrace(VT_PARK_IN, 0);
    } else if (gate_on) {
        gate_on = false;
        qg_mpu(false);
        park_ack = 0u;
        mb_gate_open_isr();
        rb_tick_gate(false);
        vtrace(VT_PARK_OUT, 0);
    }
}
void __not_in_flash_func(render_qmi_wait)(const void *p) {
    if ((((!gate_on) || (((uintptr_t)p >> 28) != 1u)) ||
         (__get_current_exception() != 0u)))
        return;
    render_qg_waits++;
    (void)mb_gate_wait(
        3000); // 取得のまとまりは 1 回 0.3ms ほど。念のため 3ms で戻る（戻ってまだ閉じていれば MPU が待たせる）
}
void __not_in_flash_func(render_qmi_copy)(void *dst, const void *src,
                                          uint32_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    const void *q =
        (((((uintptr_t)d >> 28) == 1u) ? (const void *)d
                                       : (const void *)s)); // PSRAM の側
    // 【2026-10-31】256 バイトずつ区切って毎回見る形も試したが、関所の開いている間が短く、MPU に止められる回数・待つ時間とも変わらなかった
    // （940KB を 6 回読んで 1,400 回・0.27 秒、読みの時間も 1.70 秒のまま）。写し始める前に 1 回だけ待つ
    render_qmi_wait(q);
    memcpy(d, s, n);
}
// MemManage（core1）: 関所の MPU で止まったなら、取得が終わるまで待ってやり直す。そうでなければ HardFault の扱いへ
void __not_in_flash_func(render_qg_fault_c)(uint32_t *frame,
                                            uint32_t exc_return) {
    if ((!(mpu_hw->ctrl &
           M33_MPU_CTRL_ENABLE_BITS))) { // 関所の MPU ではない: 本物の誤り
        void (*hf)(void) = (void (*)(void))((const uint32_t *)scb_hw->vtor)[3];
        hf();
        for (;;) {
        }
    }
    const uint32_t cfsr = scb_hw->cfsr;
    render_qg_last_addr = (((cfsr & 0x80u) ? scb_hw->mmfar : 0u)); // MMARVALID
    const uint32_t pc =
        (((cfsr & 0x10u)
              ? 0u
              : frame[6])); // MSTKERR（積むところで止まった）なら PC は無い
    render_qg_last_pc = pc;
    render_qg_pc[(render_qg_faults % QG_LOG)] = pc;
    render_qg_lr[(render_qg_faults % QG_LOG)] =
        (((cfsr & 0x10u) ? 0u : frame[5]));
    render_qg_ipsr[(render_qg_faults % QG_LOG)] =
        (((cfsr & 0x10u) ? 0u : (frame[7] & 0x1FFu)));
    render_qg_lr[(render_qg_faults % QG_LOG)] =
        (((cfsr & 0x10u) ? 0u : frame[5]));
    render_qg_ipsr[(render_qg_faults % QG_LOG)] =
        (((cfsr & 0x10u) ? 0u : (frame[7] & 0x1FFu)));
    render_qg_faults++;
    scb_hw->cfsr = ((cfsr & 0xFFu)); // MMFSR の印を下ろす
    // 【2026-10-31】タスクの中で触った（スレッド・PSP・積めた・ほかの割り込みの途中でない・カーネルの排他の途中でない）なら、空回りせず
    // そのタスクに QMI の印を付けて関所が開くまで眠らせる（mb_gate_touched）。戻ると PendSV が印の無いタスクへ切り替える。触った命令は開いてからやり直す
    {
        uint32_t basepri, primask;
        __asm volatile("mrs %0, basepri\n mrs %1, primask"
                       : "=r"(basepri), "=r"(primask));
        const bool thread =
            (((exc_return & 0xCu) == 0xCu)); // スレッドへ戻る・PSP
        if ((((((thread && (!(cfsr & 0x10u))) && (!basepri)) &&
               (!(primask & 1u))) &&
              (scb_hw->icsr & M33_ICSR_RETTOBASE_BITS)) &&
             mb_gate_touched())) {
            render_qg_yields++;
            return;
        }
    }
    const uint32_t t0 = timer_hw->timerawl;
    while (((park_req != 0u) && ((timer_hw->timerawl - t0) < 2000u)))
        __wfe(); // 待たせの解除（fe_unpark の __sev）かライン割り込みの心拍で起きる
    render_qg_fault_us += ((timer_hw->timerawl - t0));
    qg_mpu(false); // 関所そのものは doorbell（開ける知らせ）で開く
}
void __attribute__((naked)) __not_in_flash_func(render_qg_fault)(void) {
    __asm volatile("tst   lr, #4      \n"
                   "ite   eq          \n"
                   "mrseq r0, msp     \n"
                   "mrsne r0, psp     \n"
                   "mov   r1, lr      \n"
                   "push  {r4, lr}    \n"
                   "bl    render_qg_fault_c \n"
                   "pop   {r4, pc}    \n");
}
// MPU の区画（core1、起動時に 1 回）: 0 = ROM（0x00000000〜）、1 = SRAM（0x20000000〜0x3FFFFFFF）、2 = 周辺（0x40000000〜0xDFFFFFFF、デバイス）。
// PPB（0xE0000000〜）はいつも触れる。MPU は関所が閉じている間だけ入れる
static void qg_init(void) {
    mpu_hw->ctrl = 0u;
    mpu_hw->mair[0] =
        0xFF00u; // 属性 0 = 0x00 デバイス nGnRnE、1 = 0xFF ふつうのメモリ（ライトバック）
    static const struct {
        uint32_t base, limit, attr, xn;
    } rg[3] = {{0x00000000u, 0x0FFFFFE0u, 1u, 0u},
               {0x20000000u, 0x3FFFFFE0u, 1u, 0u},
               {0x40000000u, 0xDFFFFFE0u, 0u, 1u}};
    for (unsigned i = 0; (i < 3u); (i++)) {
        mpu_hw->rnr = i;
        mpu_hw->rbar =
            (((rg[i].base | (1u << 1)) |
              rg[i].xn)); // AP = 01（読み書き、特権・非特権とも）、SH = 0
        mpu_hw->rlar = (((rg[i].limit | (rg[i].attr << 1)) | 1u));
    }
    scb_hw->shpr[0] &=
        (~0xFFu); // MemManage の優先度 = 0（どの割り込みの中で触っても入る）
    scb_hw->shcsr |= M33_SHCSR_MEMFAULTENA_BITS;
    __dsb();
    __isb();
}

// フラッシュ（S:）を消して書く間の描画の手伝い（2026-12-19）。core1 は BASEPRI 0x80
// でタスクの切り替えを止めているので、手伝いのタスクへは移れない。core0 だけでは
// 間に合わないモード 8・9 は、1 回の書き込みで約 3 フレーム乱れた。doorbell（0x40、
// SRAM だけ）は入るので、その中で描く。UART の受け取り（0x60、FIFO は 0.35ms で
// 埋まる）を待たせすぎないよう 1 回に 1 ペアだけ描き、足りなければ次のラインの
// 割り込みがまた鳴らす。FB は隠してあるので、描画は PSRAM を読まない
static volatile bool flash_help;
static bool render_step(unsigned c);
void __not_in_flash_func(render_flash_help)(bool on) {
    flash_help = on;
    __dmb();
    // 眠ったまま待たされている手伝いの頼みを下ろして、鳴らし直せるようにする。
    // 先に flash_help を立てるので、この間に鳴っても取りこぼさない
    if (on)
        render_helper_active = false;
}
static void __not_in_flash_func(flash_help_pair)(void) {
    helper_busy = true;
    __dmb();
    if ((!render_halt))
        (void)render_step(1);
    helper_busy = false;
    __dmb();
    render_helper_active = false;
}

static void __not_in_flash_func(core1_bell_isr)(void) {
    const uint32_t in = sio_hw->doorbell_in_set;
    c0task_core1_bell_isr(
        in); // Core 0 サブタスクからの sem_give 通知（2026-11-24）
    if (((help_db >= 0) && (in & (1u << help_db)))) {
        sio_hw->doorbell_in_clr = ((1u << help_db));
        if (flash_help)
            flash_help_pair();
        else
            mb_sem_give_isr((&help_sem)); // 上限 1: 重ねて鳴っても 1 回
    }
    if (((park_db >= 0) && (in & (1u << park_db)))) {
        sio_hw->doorbell_in_clr = ((1u << park_db));
        if ((render_park_yield || gate_on)) {
            if ((!(helper_busy && park_req)))
                park_gate();
            return;
        }
        if (helper_busy)
            return; // 手伝いが描いている: 待たない（core0 は ack を待ちきれず数える）
        // 【2026-10-17】頼みには番号がある。core0 は待たせを解いた（0）直後に次を頼むことがある（core0 がほぼ全部のペアを描くので、CLUT8 の
        // 「ペアの終わりまで」ではペアとペアの間が無い）。解かれたのを見ないうちに次の頼みが来たら、その番号に返事をして時間を数え直す。
        // 以前は 1 回の頼みとして 500µs で抜けていて、ペアの途中で抜けたまま core0 は止まっていると思って取得していた（モード 3 の fifo_stall が 10 倍）。
        // 続けて待つのは合わせて 2ms まで（アプリを止めきらない。ウォッチドッグは 500ms）
        const uint32_t t0 = timer_hw->timerawl;
        vtrace(VT_PARK_IN, 0);
        uint32_t t = t0, sq;
        while (((sq = park_req) != 0u)) {
            const uint32_t now = timer_hw->timerawl;
            if ((park_ack != sq)) {
                park_ack = sq;
                t = now;
                __dmb();
                __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
                __sev(); // 返事を待つ Core 0 を起こす
            } // 新しい頼み
            if ((((now - t) >= 500u) || ((now - t0) >= 2000u)))
                break;
            __wfe(); // 解除・新しい頼み（__sev）かライン割り込みの心拍で起きる
        }
        park_ack = 0u;
        vtrace(VT_PARK_OUT, 0);
        render_park_us += ((timer_hw->timerawl - t0));
    }
}

// ライン（絶対番号 a, 画面内 y）は、もう表示に間に合わないか。
// 表示中 d・表示用 DMA が保持中 d+1 より前（a < d + 2）は間に合わない。
// また、リングバッファのスロット（y & rg_mask）に既に未来のラインが書かれている場合も
// 未来のラインを壊さないよう破棄する（render_late_lines カウント）。
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static __attribute__((noinline)) bool
__not_in_flash_func(too_late)(unsigned c, uint32_t y, uint32_t a) {
    if (((int32_t)(a - (vga_abs_line + 2u)) < 0)) {
        render_late_lines[c]++;
        // スロットに既に未来のラインが書かれている場合のみ破棄する（未来のラインを壊さないため）
        if (((int32_t)(render_slot_ready[(y & rg_mask)] - a) > 0))
            return true;
        // そうでなければ遅れてでも描いてスロットを最新化する（前フレームの古い残骸表示を防ぐ）
        return false;
    }
    if (((int32_t)(render_slot_ready[(y & rg_mask)] - a) > 0)) {
        render_late_lines[c]++;
        return true;
    }
    return false;
}

// ペア1つを描く（SPEC §4.3）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
// ============================ 取得の処理（2026-10-18、パイプライン化。積み残し 46）============================
// PSRAM の FB からリングのスロットへの取得は、core0 のこの処理だけが行う（1 本の DMA = dma_copy[0]）。取り終えた知らせの割り込み
// （DMA_IRQ_0、core0）が、取ってよいラインがあれば続けて取る。止まっていれば、ライン割り込みが毎ライン起こし直す（render_fetch_kick）。
// 取ってよいのは「そのフレームの開始が出ている」「表示中のライン d から ring_lead 先まで」のライン（claim_locked と同じ決まり）。
// 間に合わないラインは飛ばす。ワーカーは取り終えたライン（fe_done_abs）に重ねるだけ（render_pair）。
// 以前はワーカーがペアごとに自分で取得し、ペアの時間の 7 割（RGB555）を取得の完了を待っていた（2026-10-18 の測り）。模擬は scripts/test_fetch_pipe.py
// Ruby が FB を使っている間・アプリ時間のはみ出しの間は、続けて取っている間だけ core1（アプリ）を待たせ、止まったら解く（返事は待たない）
static volatile uint32_t
    fe_done_abs; // 取り終えたいちばん新しいライン（絶対番号。取る順に進む）
static uint32_t fe_f, fe_y,
    fe_abs; // 次に取るライン（フレーム・表示ライン・絶対番号）
static volatile bool fe_busy; // DMA が動いている
static uint32_t fe_cur;       // 取っているライン
static bool fe_parked;        // core1 を待たせている
static uint32_t fe_park_n;    // 待たせてから取ったライン数
static volatile bool
    fe_free; // いまの取得は core1 を待たせずに始めた（手伝いが描いている間。手伝いは終わるまで戻らない）
volatile uint32_t render_fe_free_waits;
static uint32_t park_seq;
volatile uint32_t render_fe_lines, render_fe_skipped;
#define HELPER_BASEPRI                                                         \
    0x80u // 手伝いがペアを描く間に止める割り込みの優先度（USB 0x80 もマスクしてペア描画中のストールを防止）
volatile uint32_t render_fe_burst =
    8; // 待たせるときにまとめて取るライン数（SWD で変えて試す）

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static inline bool __not_in_flash_func(fe_on)(void) {
#if SGNANO_PSRAM_FB
    return (
        (((fb_mode != VGA_MODE_NONE) && (!fb_hidden)) && (fb_base != NULL)));
#else
    return false;
#endif
}
// ペア（絶対番号 abs0 と abs0+1）を取ってよいほど FB の取得が進んでいるか。取得しないとき（FB なし・
// 隠している）は true。ローレゾを描くモード（CLUT8 / CLUT4）では、頭のラインの取得が始まっていればよい:
// ワーカーはペアのローレゾを先に描くので、その間に取得が終わる（2 ラインとも済むまで待つと、取得と描画の
// 重なりが無くなり、標準の負荷試験のオブジェクトの上限が 108 -> 101 に下がった。2026-12-04）。
// ローレゾの無いモード（RGB555）では重ねる仕事が無いので、2 ラインとも済んでから
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static bool __not_in_flash_func(pair_fetched)(uint32_t abs0) {
    if ((!fe_on()))
        return true;
    if ((lr_ctrl.enable && (fb_mode != VGA_MODE_RGB555)))
        return (((int32_t)(*(volatile uint32_t *)(&fe_abs) - abs0) > 0));
    return (((int32_t)(fe_done_abs - (abs0 + 1u)) >= 0));
}
static inline void __not_in_flash_func(fe_advance)(void) {
    fe_y++;
    fe_abs++;
    if ((fe_y >= rg_v_active)) {
        fe_y = 0;
        fe_abs += ((rg_v_total - rg_v_active));
        fe_f++;
    }
}
extern volatile bool render_park_yield;
static inline void __not_in_flash_func(fe_unpark)(void) {
    if (fe_parked) {
        park_req = 0u;
        fe_parked = false;
        __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
        __sev(); // Core 1 の待たせ（core1_bell_isr・関所の違反）を起こす
        if (render_park_yield) {
            __dmb();
            sio_hw->doorbell_out_set = ((1u << park_db));
        } // 関所を開けてもらう（空回りしていないので知らせる）
    }
}

// 次のラインの取得を始める（取れるなら）。取得の DMA の割り込み（core0）からだけ呼ぶ
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
extern volatile uint32_t c0_in_subtask; // c0task.c（Core 0 のサブタスクの中か）
static void __not_in_flash_func(fe_try)(uint32_t d) {
#if SGNANO_PSRAM_FB
    if (fe_busy)
        return;
    if ((render_halt || (!fe_on()))) {
        // 取らない間（FB を隠している・NONE）は、取る位置を共有の次のペアに合わせ続ける。止まった位置のままだと、表示し直したとき何秒も前から
        // 追いつこうとして、追いつくまで underrun が出た（ZMODEM で FB を隠して戻すたびに約 80）
        fe_unpark();
        if ((!render_halt)) {
            fe_f = sh.f;
            fe_y = sh.y0;
            fe_abs = sh.abs;
            if (((int32_t)((sh.abs - 1u) - fe_done_abs) > 0))
                fe_done_abs = ((sh.abs - 1u));
        }
        return;
    }
    for (unsigned g = 0; (g < ((unsigned)rg_v_active + 2u)); (g++)) {
        if (((int32_t)(fe_f - video_start_seq) >= 0))
            break; // そのフレームの開始が出ていない
        if (((int32_t)(fe_abs - (d + 2u)) < 0)) {
            render_fe_skipped++;
            fe_advance();
            continue;
        } // 間に合わない: 飛ばす
        if (((int32_t)(fe_abs - d) > (int32_t)rg_lead))
            break; // 先へ行きすぎない（表示中・まだ表示していないスロットに書かない）
        // 【2026-12-04】Core 0 のサブタスクが走っている間は取得を始めない。先に退避させ、描画のループへ
        // 戻ったら取り直す（render_core0_loop）。以前は取得を始めてから退避させていて、サブタスクが PSRAM を
        // 使っている最中と短く重なった（ワーカーが取得を空回りで待たなくなりサブタスクが走れるようになって、
        // cpubench の 2 コア・モード 2 で fifo_stall 2,590）。取るラインがあるときだけ（FB の無いモードや
        // リングが埋まっているときに毎ライン退避させると、2 コアの計算が 1〜3% 落ちた）
        if (c0_in_subtask) {
            c0task_preempt_isr();
            return;
        }
        bool pm = (((((render_park_on && (!render_park_diag_off)) ||
                      video_app_overrun) &&
                     (park_db >= 0)) &&
                    (!helper_busy)));
        // 待たせるときは、空いたラインが render_fe_burst 本たまってからまとめて取る（急ぐときを除く）。1 ラインごとに待たせて解くと、
        // core1 の割り込みの出入りが毎秒 3 万回近くになり、mandel640.rb が 89.6 -> 108 秒に遅くなった
        // 1 回に取るのも render_fe_burst 本まで: 追いつくまで続けると、取る間に表示が進んで次々に空き、1 回の待たせが core1 の上限（500µs）を越えた。
        // 越えると core1 が先に動き出し、取得とぶつかって表示の DMA が止まった（fifo_stall 百万）
        if ((((pm && fe_parked) && (fe_park_n >= render_fe_burst)) &&
             ((int32_t)(fe_abs - d) > (int32_t)(rg_lead / 2u))))
            break;
        if ((((pm && (!fe_parked)) &&
              ((int32_t)((d + rg_lead) - fe_abs) < (int32_t)render_fe_burst)) &&
             ((int32_t)(fe_abs - d) > (int32_t)(rg_lead / 2u))))
            break;
        // 手伝いが描いている（待たせない）なら、先に「待たせずに取る」の印を立ててから、もう一度手伝いを見る。手伝いはペアを描き終えたら
        // 印を下ろしてから（helper_busy = false）こちらの印を見る。どちらも書いてから読むので、どちらかが必ず相手に気づく
        // （以前は、こちらが「描いている」と読んだ直後に手伝いが描き終えて「取得は無い」と読み、戻って取得とぶつかった）
        if ((((!pm) && ((render_park_on && (!render_park_diag_off)) ||
                        video_app_overrun)) &&
             (park_db >= 0))) {
            fe_free = true;
            __dmb();
            if ((!helper_busy)) {
                fe_free = false;
                pm = true;
            }
        }
        if ((pm && (!fe_parked))) { // 続けて取る間 core1 を待たせる
            // 止まったという返事を待ってから取る（core1 の PSRAM の読み書きの途中で取得が QMI に詰まると、DMA の読み口が塞がって
            // 表示の DMA まで止まる。返事を待たずにまとめて取ったら fifo_stall が百万を超えた）。待つのは取得の DMA の割り込みの中だけ
            // （ライン割り込みからは render_fetch_kick がこの割り込みを起こす）
            if ((!(++park_seq)))
                park_seq = 1u;
            park_req = park_seq;
            __dmb();
            sio_hw->doorbell_out_set = ((1u << park_db));
            __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
            __sev(); // 待たせの中で眠っている Core 1 に新しい頼みを知らせる
            fe_parked = true;
            fe_park_n = 0;
            render_park_count++;
            const uint32_t t = timer_hw->timerawl;
            while (((park_ack != park_seq) && ((timer_hw->timerawl - t) < 35u)))
                __wfe(); // Core 1 が返事を書くと __sev で起こす
            if ((park_ack != park_seq)) {
                render_park_timeouts++;
                d = vga_abs_line;
                // まだリングに十分な余裕があるなら park_ack 未受領のまま QMI DMA を強行せず（fifo_stall＝画面グリッチ防止）、
                // 次のライン割り込み（約 32µs 後）で安全に再試行する（2026-11-24）
                if (((int32_t)(fe_abs - d) > 6)) {
                    fe_unpark();
                    break;
                }
            }
            {
                extern volatile uint32_t render_park_ack_max_us;
                const uint32_t w = ((timer_hw->timerawl - t));
                if ((w > render_park_ack_max_us))
                    render_park_ack_max_us = w;
            }
            d = vga_abs_line;
            if (((int32_t)(fe_abs - (d + 2u)) < 0))
                continue; // 待つ間に表示に追い越された: 次のラインへ
        } else if ((!pm))
            fe_unpark();
        fe_cur = fe_abs;
        fe_busy = true;
        fe_park_n++;
        c0task_preempt_isr(); // FB 取得 DMA 中は Core 0 サブタスクを退避（QMI 競合防止）
        const uint ch = dma_copy[0];
        dma_hw->ch[ch].read_addr = (uint32_t)(fb_base + (fe_y * fb_stride));
        dma_hw->ch[ch].write_addr =
            (((uint32_t)VGA_RING((fe_y & rg_mask)) + copy_dst_off));
        dma_channel_set_trans_count(ch, copy_words, true);
        vtrace(VT_FE_START, fe_y);
        render_fe_lines++;
        fe_advance();
        return;
    }
    fe_unpark(); // 止まった: 待たせを解く
    __sev();     // Core 0 の描画ループを起こす（サブタスク再開用）
#else
    (void)d;
#endif
}

// 切り分け用（2026-10-18）: fifo_stall の出たときの取得の様子。bit0 取得中・bit1 core1 を待たせている・bit2 core1 の返事あり・bit3 手伝いが描いている・
// bit4 Ruby の待たせ・bit5 はみ出し・bit6 手伝いが起きている。bit8〜15 = 取る次のラインの先行（fe_abs - d）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
uint32_t __not_in_flash_func(render_stall_flags)(uint32_t d) {
    return (((((((((fe_busy ? 1u : 0u) | (fe_parked ? 2u : 0u)) |
                  (park_ack ? 4u : 0u)) |
                 (helper_busy ? 8u : 0u)) |
                (render_park_on ? 16u : 0u)) |
               (video_app_overrun ? 32u : 0u)) |
              (render_helper_active ? 64u : 0u)) |
             (((fe_abs - d) & 0xFFu) << 8)));
}

// ライン割り込みから（毎ライン）: 止まっていれば起こす
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(render_fetch_kick)(uint32_t d) {
    (void)d;
#if SGNANO_PSRAM_FB
    if ((!fe_busy))
        irq_set_pending(
            DMA_IRQ_0); // 取得の DMA の割り込みの中で始める（core1 の返事を待つことがあるので、ライン割り込みの中では待たない）
#endif
}

// 取得の DMA の完了（DMA_IRQ_0、core0、優先度 0x40）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(fe_dma_isr)(void) {
#if SGNANO_PSRAM_FB
    // 本当に終わったときだけ終わりと数える。ライン割り込みが「止まっている」と読んでこの割り込みを起こす間に、ここが次の取得を始めることがあり、
    // その起こされた分で走っている取得を終わったことにしていた（まだ届いていないラインを仕上げる・待たせずに取る印が早く下りる）
    const uint32_t bit = ((1u << dma_copy[0]));
    const bool fin = (((dma_hw->ints0 & bit) != 0u));
    if (fin)
        dma_hw->ints0 =
            bit; // 立っているときだけ消す（読んでから消すまでに来た完了を消さない。消すと止まったままになる）
    // fe_try を呼ぶのはこの割り込みだけ（ライン割り込みはこれを起こすだけ）なので、割り込みは止めない（止めると返事を待つ間ライン割り込みが遅れる）
    if ((fin && fe_busy)) {
        fe_done_abs = fe_cur;
        __dmb();
        fe_busy = false;
        fe_free = false;
        vtrace(VT_FE_DONE, 0);
        __dsb(); // 書いた印が相手に見えてから起こす（2026-12-04、監査 M1）
        __sev(); // 取得の完了を待っている所（wait_line・手伝い）を起こす
    }
    fe_try(vga_abs_line);
#endif
}

// ワーカー: ライン a の取得が済むまで待つ。済めば true、間に合わなくなったら false（上限つき）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static bool __not_in_flash_func(wait_line)(unsigned c, uint32_t a) {
    if (((int32_t)(fe_done_abs - a) >= 0))
        return true;
    const uint32_t t = timer_hw->timerawl;
    bool ok = false;
    for (;;) {
        if (((int32_t)(fe_done_abs - a) >= 0)) {
            ok = true;
            break;
        }
        if (((int32_t)(a - (vga_abs_line + 2u)) < 0))
            break; // 表示に追い越された
        if (render_halt)
            break; // 止めている（render_stop。監査 H5）
        if (((timer_hw->timerawl - t) >= FETCH_WAIT_US))
            break;
        __wfe(); // 取得の完了（fe_dma_isr の __sev）かライン割り込みの心拍で起きる
    }
    const uint32_t us = ((timer_hw->timerawl - t));
    render_wait_sum_us[c] += us;
    pair_wait_us[c] += us;
    if ((us > render_copy_wait_max_us[c]))
        render_copy_wait_max_us[c] = us;
    return ok;
}

// ペア1つを描く（2026-10-18 から取得はしない: ローレゾ -> y0 の取得を待って仕上げ -> y1 も）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(render_pair)(unsigned c, const pair_t *p) {
    const uint32_t t0 = timer_hw->timerawl;
    pair_wait_us[c] = 0;
    const uint32_t y0 = p->y0, abs0 = p->abs;
    uint16_t *const s0 = VGA_RING((y0 & rg_mask));
    uint16_t *const s1 = VGA_RING(((y0 + 1) & rg_mask));
    const bool fetch =
        fe_on(); // NONE・隠しているときは取得しない（背景色で塗る）
    // ローレゾ面は CLUT8 / CLUT4 / NONE で表示する（RGB555 では表示しない。SPEC §2）
    const bool lr_on = ((lr_ctrl.enable && (fb_mode != VGA_MODE_RGB555)));
    // ローレゾのラインを描く（取得と関係ないので先に）。**縦2倍ならペアで1行、縦等倍なら表示ラインごとに別の行**（15kHz）。
    // 上下の余白とローレゾの下端より下は描かない（余白の上端・下端は偶数なのでペアは割れない）
    const int r0 = ((lr_on ? lr_row_of(y0) : -1));
    if ((r0 >= 0))
        lr_render_pair_raster(c, (unsigned)r0, vga_raster_at(y0));
    if ((render_slot_ready[(y0 & rg_mask)] != abs0)) {
        if ((((!fetch) || wait_line(c, abs0)) && (!too_late(c, y0, abs0))))
            finish_line(c, (r0 >= 0), (!fetch), s0, y0, abs0);
    }
    int r1 = r0; // y1。縦等倍なら、その前にもう1行ぶん描き直す
    if ((lr_on && (rg_lr_vscale == 1u))) {
        r1 = lr_row_of((y0 + 1u));
        if ((r1 >= 0))
            lr_render_pair_raster(c, (unsigned)r1, vga_raster_at((y0 + 1u)));
    }
    if ((render_slot_ready[((y0 + 1u) & rg_mask)] != (abs0 + 1u))) {
        if ((((!fetch) || wait_line(c, (abs0 + 1u))) &&
             (!too_late(c, (y0 + 1u), (abs0 + 1u)))))
            finish_line(c, (r1 >= 0), (!fetch), s1, (y0 + 1), (abs0 + 1));
    }
    const uint32_t us = ((timer_hw->timerawl - t0));
    render_pair_sum_us[c] += us;
    render_pair_cnt[c]++;
    if ((us > render_pair_max_us[c]))
        render_pair_max_us[c] = us;
    const uint32_t wu = pair_wait_us[c];
    const uint32_t du = (((us > wu) ? (us - wu) : 0u));
    if ((du > render_draw_max_us[c]))
        render_draw_max_us[c] = du;
    render_draw_sum_us[c] += du;
    render_pair_wait_sum_us[c] += (((us > wu) ? wu : us));
}

// ペアを 1 つ描けたら（か、予約したペアを放したら）true。取れるペアが無ければ false
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static bool __not_in_flash_func(render_step)(unsigned c) {
    render_core_beat[c]++; // 生きているしるし（scripts/check_cores.sh が見る）
    const uint32_t d = vga_abs_line; // 表示中ライン。d+1 は表示用DMAが保持中
    pair_t p;
    const uint32_t save = spin_lock_blocking(rg_lock);
    const bool got = claim_locked(c, (&p), d, false);
    spin_unlock(rg_lock, save);
    if ((!got)) {
        if (((c == 0) && helper_pair_valid)) {
            pair_t hp = (*(pair_t *)(&helper_pair));
            const uint32_t d2 = vga_abs_line;
            // Core 1 のペアが表示期限に迫っており（d+2 以上 d+16 以下）、スロットが未完成なら救済描画
            if ((((int32_t)(hp.abs - (d2 + 2u)) >= 0) &&
                 ((int32_t)(hp.abs - (d2 + 16u)) <= 0))) {
                if ((render_slot_ready[(hp.y0 & rg_mask)] != hp.abs)) {
                    vtrace(VT_PAIR0_START, hp.y0);
                    render_pair(0, (&hp));
                    vtrace(VT_PAIR0_END, hp.y0);
                    render_rescue_count++;
                    render_core_pairs[0]++;
                    return true;
                }
            }
        }
        return false;
    }

    vtrace((c ? VT_PAIR1_START : VT_PAIR0_START), p.y0);
    render_pair(c, (&p));
    vtrace((c ? VT_PAIR1_END : VT_PAIR0_END), p.y0);
    release(c);
    render_core_pairs[c]++;
    return true;
}

// ライン割り込み（core0）から: 表示の余裕が RENDER_HELP_ON を切ったら、眠っている手伝いを doorbell で起こす
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
volatile uint8_t render_help_on_lines = RENDER_HELP_ON,
                 render_help_off_lines =
                     RENDER_HELP_OFF; // 切り分け用（SWD から書ける）
volatile uint8_t render_help_on =
    1; // 切り分け用（SWD から 0 を書くと手伝いを起こさない。2026-10-17）
void __not_in_flash_func(render_help_check)(int32_t ready) {
    if ((((((!render_help_on) || render_helper_active) || render_halt) ||
          (help_db < 0)) ||
         (ready >= (int32_t)render_help_on_lines)))
        return;
    // 【2026-12-04】次のペアの取得が済んでいなければ、手伝いを起こしても描くものが無い（ワーカーは
    // 取得の済んだペアだけを取る）。起こすと Core 1 の仕事を横取りするだけ（cpubench の 1 コアの PSRAM の
    // DMIPS が 102.5 -> 63.9 に落ちた）
    if ((!pair_fetched(render_next_abs)))
        return;
    render_helper_active = true;
    __dmb();
    sio_hw->doorbell_out_set = ((1u << help_db));
    render_help_wakes++;
}

// Core 0 サブタスク基盤向け: いま描画すべきペアがあるか / FB 取得 DMA が動いているか（SRAM、ロック不要）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
bool __not_in_flash_func(render_has_work)(void) {
    if (render_halt)
        return false;
    if (helper_pair_valid)
        return true;
    if (((int32_t)(render_next_f - video_start_seq) >= 0))
        return false;
    if (((int32_t)((render_next_abs + 1u) - vga_abs_line) > (int32_t)rg_lead))
        return false;
    // 次のペアの取得が済んでいなければ、描く仕事はまだ無い（claim_locked と同じ決まり。2026-12-04）
    return pair_fetched(render_next_abs);
}
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
bool __not_in_flash_func(render_fe_busy)(void) {
    return fe_busy;
}

// core0: 描画のループ（戻らない）。ペアを取って描き続け、取れなければ Core 0 サブタスクを空き時間で走らせ、
// それも無ければ __wfe() で待つ（ライン割り込みの __sev か、ほかのコアの __sev で起きる）。
// core1 からの頼みごと（表示経路の作り直し、vga.c）も、ペアとペアの間でここで受ける
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
// 【2026-10-23】for (;;) の中に __wfe()（SDK のマクロ、アセンブラ）があると cppcheck が文を組み立てられなかった（internalAstError）。while (true) なら読める
void __attribute__((noreturn)) __not_in_flash_func(render_core0_loop)(void) {
    while (true) {
        vga_core0_service();
        if ((render_halt || (!render_step(0)))) {
            if (c0task_run_idle()) {
                // サブタスクから戻った: その間に始めなかった取得を起こす（fe_try）
                if ((!fe_busy))
                    irq_set_pending(DMA_IRQ_0);
            } else {
                const uint32_t t0 = timer_hw->timerawl;
                __wfe(); // spin_unlock の __sev によるラッチをクリア
                // 次のライン割り込み（31.78µs 周期）または外部イベントまで真にスリープ。
                // 【2026-12-04、監査 M2】描画を止めている間（ライン割り込みも止まっている）は 2 回目を
                // 呼ばない: Core 1 の頼み（core0_exec の doorbell + __sev）を 1 回目が消費して、2 回目で
                // 眠ったまま起きないことがある。1 回だけなら、次の周回で vga_core0_service が頼みを見る
                if ((!render_halt))
                    __wfe();
                const uint32_t dt = ((timer_hw->timerawl - t0));
                render_core0_idle_us += dt;
            }
        }
    }
}

// core1: 描画の手伝いのタスク（いちばん高い優先度）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(render_helper_task)(void *arg) {
    (void)arg;
    for (;;) {
        mb_sem_take((&help_sem), MB_FOREVER);
        for (;;) {
            if (render_halt)
                break;
            // 1 ペアを描く間は、優先度 0xE0 以下の割り込み（Ruby の tick: フラッシュの mruby を呼び PSRAM の状態を触る・ADC）を止める（2026-10-18）。
            // 手伝いが描いている間は core1 を待たせずに取得するので、その間に tick が PSRAM を読み書きすると取得の DMA が QMI で詰まり、
            // DMA の読み口が塞がって表示の DMA まで止まった（CLUT8・CLUT4 の Ruby で fifo_stall 4 秒に 100〜200。出た時の 9 割が手伝いの描画中）。
            // USB（0x80）・doorbell（0x40）は SRAM なので止めない。tick は 1 ペア（約 0.1ms）遅れるだけ
            uint32_t bp;
            __asm volatile("mrs %0, basepri" : "=r"(bp));
            __asm volatile("msr basepri_max, %0" ::"r"(HELPER_BASEPRI)
                           : "memory");
            helper_busy = true;
            __dmb();
            const bool got = (((!render_halt) && render_step(1)));
            if (got)
                mb_prof_count(); // 描いたペアの数（プロファイル、2026-10-23）
            helper_busy = false;
            __dmb();
            // 待たせずに始めた取得（手伝いが描いている間に始めたもの）が残っていれば、終わるまで待ってから戻る（上限つき）。
            // 戻るとすぐ tick の割り込みかアプリが PSRAM を触り、走っている取得とぶつかった（時刻つきの記録で fifo_stall 6 件とも、
            // 手伝いのペアの終わり -> tick が取得の途中に入る形。取得が 6µs -> 7〜17µs に延びた）
            if (fe_free) {
                const uint32_t tw = timer_hw->timerawl;
                while ((fe_free && ((timer_hw->timerawl - tw) < FETCH_WAIT_US)))
                    __wfe(); // 取り終えると下ろす（fe_dma_isr の __sev で起きる）
                render_fe_free_waits++;
            }
            __asm volatile("msr basepri, %0" ::"r"(bp) : "memory");
            if ((!got))
                break; // 取れるペアが無い（ring_lead の先・アプリ時間）
            const int32_t ready =
                (int32_t)(render_earliest_abs() - (vga_abs_line + 1u));
            if ((ready >= (int32_t)render_help_off_lines))
                break; // 追いついた
        }
        __dmb();
        render_helper_active =
            false; // 眠る（このあとライン割り込みがまた起こせる）
    }
}

// core1 で mb_start() の前に呼ぶ: doorbell の割り込み（このコアにつながる）と、手伝いのタスク
static uint32_t helper_stack[256] __attribute__((aligned(8)));
static mb_task_t helper_tcb;
__attribute__((section(".text.flashcold.render"))) void
render_core1_init(void) {
    mb_sem_init((&help_sem), 0, 1);
    mb_task_create((&helper_tcb), "render", render_helper_task, NULL,
                   helper_stack, sizeof helper_stack, 0);
    mb_gate_set_hook(gate_hook);
    ((uint32_t *)scb_hw->vtor)[4] = (uint32_t)(uintptr_t)
        render_qg_fault; // MemManage（core1 の例外の表は SRAM の写し）
    qg_init();
    c0task_core1_bell_init();
    irq_set_exclusive_handler(SIO_IRQ_BELL, core1_bell_isr);
    irq_set_priority(
        SIO_IRQ_BELL,
        0x40); // RTOS のカーネルの排他（0x20）より低く、USB（0x80）より高い
    irq_set_enabled(SIO_IRQ_BELL, true);
}

// ============================ 初期化・開始・停止 ============================

__attribute__((section(".text.flashcold.render"))) void
render_init(void) { // 起動のとき 1 回だけ（フラッシュ）
    for (unsigned c = 0; (c < 2); (c++)) {
#if SGNANO_PSRAM_FB
        dma_copy[c] = dma_claim_unused_channel(true);
        dma_channel_config ck = dma_channel_get_default_config(dma_copy[c]);
        channel_config_set_transfer_data_size((&ck), DMA_SIZE_32);
        channel_config_set_read_increment((&ck), true);
        channel_config_set_write_increment((&ck), true);
        channel_config_set_chain_to((&ck),
                                    dma_copy[c]); // 自分自身 = チェーンなし
        dma_channel_set_config(dma_copy[c], (&ck), false);
#endif
        prefetch_y[c] = 0xFFFFFFFFu;
    }
    rg_lock = spin_lock_init(
        spin_lock_claim_unused(true)); // 共有の次のペア（ワーカーが取り合う）
#if SGNANO_PSRAM_FB
    fetch_lock =
        spin_lock_init(spin_lock_claim_unused(true)); // 取得の DMA を 1 本ずつ
#endif
    may_reserve[0] = ((
        may_reserve[1] =
            false)); // 【2026-10-18】取得は取得の処理が行うので、先読みのための予約は使わない
#if SGNANO_PSRAM_FB
    irq_set_exclusive_handler(
        DMA_IRQ_0,
        fe_dma_isr); // 取得の DMA の完了（core0）。ライン割り込み（0）より低い
    irq_set_priority(DMA_IRQ_0, 0x40);
    irq_set_enabled(DMA_IRQ_0, true);
#endif
    // core0 -> core1 の doorbell（受けるのは core1。割り込みは render_core1_init が core1 でつなぐ）。
    // 両コアの分として取る: pico-sdk 2.2.0 の multicore_doorbell_claim_under_lock は core1 の印を doorbell_num + 1 のビットで見ていて、
    // core1 だけで取ると同じ番号が何度でも返る（2 つが同じ 7 になった。2026-10-17）
    if ((help_db < 0))
        help_db = multicore_doorbell_claim_unused(3u, false);
    if ((park_db < 0))
        park_db = multicore_doorbell_claim_unused(3u, false);
    c0task_init();
    render_halt = true;
}

#if SGNANO_PSRAM_FB
uint32_t render_dma_mask(void) {
    return (((1u << dma_copy[0]) | (1u << dma_copy[1])));
}
#else
uint32_t render_dma_mask(void) {
    return 0;
} // 取得ch を持たない
#endif

unsigned render_line_pixels(void) {
    return ((rg_words * 2u));
}
unsigned render_frame_lines(void) {
    return rg_v_active;
}

void render_set_framebuffer(const void *fb) {
    fb_base = (const uint8_t *)fb;
}

void render_set_mode(vga_mode_t mode) {
#if SGNANO_PSRAM_FB
    fb_mode = mode;
    fb_stride = vga_mode_stride(mode);
    copy_words = ((fb_stride / 4));
    copy_dst_off = (((VGA_H_ACTIVE * 2) -
                     fb_stride)); // パックドデータはスロットの後ろ側へ読み込む
#else
    (void)mode; // FB 無しのビルドでは NONE から動かさない
#endif
}

void render_set_backdrop(uint16_t native_color) {
    backdrop2 = (((uint32_t)native_color | ((uint32_t)native_color << 16)));
}
uint16_t render_get_backdrop(void) {
    return (uint16_t)backdrop2;
}
void render_set_fb_hidden(bool hidden) {
    fb_hidden = hidden;
}
bool render_fb_hidden(void) {
    return fb_hidden;
}

#if !SGNANO_PSRAM_FB
void render_set_palette(unsigned index, uint16_t native_color) {
    (void)index;
    (void)native_color;
}
void render_set_palette_all(const uint16_t *c, unsigned n) {
    (void)c;
    (void)n;
}
#else
void render_set_palette(unsigned index, uint16_t native_color) {
    if ((index >= VGA_PALETTE_SIZE))
        return;
    palette[index] = native_color;
    if ((index < 16)) { // CLUT4 用の「1バイト=2ピクセル」表を作り直す
        for (unsigned b = 0; (b < 256); (b++))
            palette4x2[b] = (((uint32_t)palette[((b >> 4) & 15)] |
                              ((uint32_t)palette[(b & 15)] << 16)));
    }
}

void render_set_palette_all(const uint16_t *native_colors, unsigned count) {
    if ((count > VGA_PALETTE_SIZE))
        count = VGA_PALETTE_SIZE;
    for (unsigned i = 0; (i < count); (i++))
        palette[i] = native_colors[i];
    for (unsigned b = 0; (b < 256); (b++))
        palette4x2[b] = (((uint32_t)palette[((b >> 4) & 15)] |
                          ((uint32_t)palette[(b & 15)] << 16)));
}
#endif

// 表示開始前に core0 単独でリングの先頭を作る（割り込みは無効、core1 は待機中）
static void render_prime(uint32_t line0_abs) {
    for (uint32_t y = 0; (y < ((uint32_t)rg_prime * 2u)); (y++)) {
        uint16_t *slot = VGA_RING((y & rg_mask));
        const bool lr_on = ((lr_ctrl.enable && (fb_mode != VGA_MODE_RGB555)));
        const bool fb_off =
            ((((fb_mode == VGA_MODE_NONE) || fb_hidden) || (fb_base == NULL)));
        if ((!fb_off)) {
            copy_start(0, y, slot);
            copy_wait(0);
        }
        // 縦2倍ならペアの先頭ラインで1回、縦等倍なら毎ライン描く
        const int r = ((lr_on ? lr_row_of(y) : -1));
        if (((r >= 0) && ((rg_lr_vscale == 1u) || (!(y & 1)))))
            lr_render_pair(0, (unsigned)r);
        finish_line(0, (r >= 0), fb_off, slot, y, (line0_abs + y));
    }
}

// 記述子と rg_lr_256 からローレゾ面の幾何を反映する（render_start と、タイミングを替えない 256x224 切替の両方から呼ぶ）
static void apply_lr_geometry(const vga_timing_t *t) {
    if ((!rg_text_ok)) {
        rg_vis_top = t->v_margin_top;
        rg_vis_bottom = (uint16_t)(rg_v_active - t->v_margin_bottom);
        rg_lr_rows = t->src_h;
        rg_lr_vscale = t->v_repeat; // 1 か 2（表の値）
        rg_ml_words = (uint16_t)((t->h_margin_left / t->h_repeat) / 2u);
        rg_mr_words = (uint16_t)((t->h_margin_right / t->h_repeat) / 2u);
        lr_set_geometry(t->src_w, false, rg_ml_words);
    } else if ((rg_lr_256 && (vga_timing_v_visible(t) >= 448u))) {
        // 31kHz の 640x480 タイミングのまま 256x224 を 2 倍（512x448）で中央表示（ABI 5.22、2026-11-29）
        // 上下余白 (480 - 448) / 2 = 16 ライン、左右余白 (640 - 512) / 2 = 64 画素 = 32 ワード
        const uint16_t pad = (uint16_t)((rg_v_active - 448u) / 2u);
        rg_vis_top = pad;
        rg_vis_bottom = (uint16_t)(pad + 448u);
        rg_lr_vscale = 2u;
        rg_lr_rows = 224u;
        rg_ml_words = 32u;
        rg_mr_words = 32u;
        lr_set_geometry(256u, true, 32u);
    } else {
        // 640 幅: ローレゾ面を表示の高さに合わせて広げる。
        // **記述子の `v_repeat` ではない**（640x480 は等倍なので 1）。上の注記を参照。
        // 【2026-10-02】400 ライン以上あれば縦2倍にし、行数は「ライン数 / 2」（上限 240）。
        // 以前は「240 で割った商」で決めていたので、640x400（24kHz）では 400/240 = 1 となり、
        // 上の 240 ラインだけにローレゾが出て、下の約4割が背景色のままだった（ユーザー報告）。
        // 縦2倍なら 640x400 は 320x200 を 400 ラインいっぱいに出す（24kHz の 320x200 x2 と同じ見え方）
        rg_vis_top = t->v_margin_top;
        rg_vis_bottom = (uint16_t)(rg_v_active - t->v_margin_bottom);
        const unsigned vis = vga_timing_v_visible(t);
        rg_lr_vscale = (uint8_t)((vis >= 400u) ? 2u : 1u);
        rg_lr_rows =
            (uint16_t)(((vis / rg_lr_vscale) < LR_H) ? (vis / rg_lr_vscale)
                                                     : LR_H);
        rg_ml_words = ((rg_mr_words = 0));
        lr_set_geometry(LR_W, true, 0);
    }
}

void render_set_lr_256(bool on) {
    rg_lr_256 = on;
    apply_lr_geometry(vga_timing_current());
}

void render_lr_size(uint16_t *w, uint16_t *h) {
    if (w)
        *w = (uint16_t)lr_view_width();
    if (h)
        *h = rg_lr_rows;
}

// ビットマップ面（モード 7）の高さが変わったとき、
// 表示を作り直さずに幾何だけ写す（2026-12-07）。
// 320x200 -> 320x240 は timing も FB も変わらないので、
// apply() は表示を作り直さない。screen.c が bm8_open_wh のあとに呼ぶ
// （hot path ではなく冷たい経路）
void render_set_bm8_geometry(void) {
    const unsigned lines = bm8_display_lines();
    rg_bm8_lines = (uint16_t)lines;
    rg_bm8_top = (uint16_t)((rg_v_active > lines)
                                ? ((rg_v_active - lines) / 2u)
                                : 0u);
}

void render_start(uint32_t line0_abs) {
    // ---- フレームの幾何を記述子から写す（T6）----
    // ここが唯一の反映点。表示経路を作り直すときにしか呼ばれない
    {
        const vga_timing_t *t = vga_timing_current();
        rg_v_active = vga_timing_v_active(t);
        render_set_bm8_geometry();
        rg_v_total = vga_timing_v_total(t);
        rg_pairs = (uint16_t)(rg_v_active / 2u);
        rg_mask = (uint16_t)(t->ring_lines - 1u);
        rg_lead = t->ring_lead;
        rg_prime = (uint16_t)(t->ring_lead / 2u);
        rg_words = (uint16_t)((vga_timing_h_active(t) / t->h_repeat) / 2u);
        // 【ネイティブかどうか】スロットが 640 画素に満たなければ、ローレゾ専用のタイミング
        // （モード6）。ローレゾの1画素 = スロットの1画素、ローレゾの1行 = 元の解像度の1行。
        rg_text_ok = ((rg_words >= (VGA_H_ACTIVE / 2u)));
        apply_lr_geometry(t);
    }
    for (unsigned i = 0; (i < VGA_RING_LINES); (i++))
        render_slot_ready[i] = 0xFFFFFFFFu;
    for (unsigned c = 0; (c < RENDER_WORKERS); (c++)) {
        prefetch_y[c] = 0xFFFFFFFFu;
        render_busy_f[c] = ((render_busy_abs[c] = RENDER_NONE));
    }
    helper_pair_valid = false;

    render_prime(line0_abs);

    const uint32_t y = (((uint32_t)rg_prime *
                         2u)); // 先詰めの次のライン（= ペア rg_prime の先頭）
    fe_f = 0;
    fe_y = y;
    fe_abs = ((line0_abs + y)); // 取得の処理は先詰めの次のラインから
    fe_done_abs = (((line0_abs + y) - 1u));
    fe_busy = false;
    fe_parked = false;
    fe_free = false;
#if SGNANO_PSRAM_FB
    dma_hw->ints0 = ((1u << dma_copy[0])); // 先詰めの取得の知らせは捨てる
    dma_hw->inte0 |= ((1u << dma_copy[0]));
#endif
    sh.f = 0; // 最初に表示するフレームを 0 とする
    sh.k = rg_prime;
    sh.y0 = y;
    sh.abs = ((line0_abs + y));
    render_next_f = sh.f;
    render_next_abs = sh.abs;
    __dmb();

    render_helper_active = false;
    render_halt = false;
    __dmb();
    __sev(); // ライン割り込みはまだ動いていないので明示的に起こす
}

// core0 から呼ぶ（vga.c が core0 で走らせる）: core0 のループはここを走らせているので描いていない。手伝いがペアを描き終えるのを待つ
void render_stop(void) {
    render_halt = true;
    __dmb();
    // 【2026-12-04、監査 H5】WFE で眠っている待ち（wait_line・手伝いの fe_free・Core 1 の待たせ・関所の違反）を
    // 起こしてから止める。表示を止めるとき（display_stop_c0）はライン割り込み（毎ラインの心拍の __sev）を先に
    // 止めるので、ここで起こさないと Core 1 が起きられず、手伝いが止まらない（render_timeout）
    fe_free = false;
    if (fe_parked)
        fe_unpark(); // 待たせを正しく解く（関所の doorbell も。__sev を含む）
    __dsb();
    __sev();
    uint32_t g = HALT_WAIT_GUARD;
    while ((helper_busy && g)) {
        g--;
        if (((g & 0xFFu) == 0u))
            __sev(); // 手伝いが止まるまで、ときどき起こし直す
    }
    if (helper_busy)
        render_timeout[1]++; // 手伝いが止まらなかった
    for ((g = HALT_WAIT_GUARD); (fe_busy && g); (g--))
        tight_loop_contents(); // 取得の処理（render_halt で次を始めない）
#if SGNANO_PSRAM_FB
    dma_hw->inte0 &= (~(1u << dma_copy[0]));
#endif
    fe_busy = false;
    fe_free = false;
    if (fe_parked) {
        park_req = 0u;
        fe_parked = false;
    }
    copy_wait(0); // 取得中の転送が残っていれば待つ
    copy_wait(1);
}

void render_print_state(void) {
    printf(
        "[rnd] mode=%d stride=%u words=%u dstoff=%u halt=%d helper active=%d busy=%d wakes=%u rescues=%u\n",
        (int)fb_mode, (unsigned)fb_stride, (unsigned)copy_words,
        (unsigned)copy_dst_off, (int)render_halt, (int)render_helper_active,
        (int)helper_busy, (unsigned)render_help_wakes,
        (unsigned)render_rescue_count);
    printf("[rnd] next pair: f=%u k=%u y0=%u abs=%u\n", (unsigned)render_next_f,
           (unsigned)sh.k, (unsigned)sh.y0, (unsigned)render_next_abs);
    for (unsigned c = 0; (c < RENDER_WORKERS); (c++))
        printf(
            "[rnd] worker%u: holds f=%d abs=%d prefetch=%d pairs=%u beat=%u dma_busy=%d timeout=%u\n",
            c, (int)(int32_t)render_busy_f[c], (int)(int32_t)render_busy_abs[c],
            (int)(int32_t)prefetch_y[c], (unsigned)render_core_pairs[c],
            (unsigned)render_core_beat[c],
#if SGNANO_PSRAM_FB
            (int)dma_channel_is_busy(dma_copy[c]),
#else
            -1, // 取得ch を持たないビルド
#endif
            (unsigned)render_timeout[c]);
}

void render_print_info(void) {
    printf(
        "[rnd] 2-core pair pipeline: core0 renders (reserves ahead), the core1 helper task wakes below %u lines of margin, sleeps at %u\n",
        (unsigned)RENDER_HELP_ON, (unsigned)RENDER_HELP_OFF);
#if SGNANO_PSRAM_FB
    printf(
        "[rnd] copy DMA ch=%u/%u, doorbells help=%d park=%d, pairs/frame=%u, prime=%u pairs\n",
        dma_copy[0], dma_copy[1], help_db, park_db, (unsigned)rg_pairs,
        (unsigned)rg_prime);
#else
    printf(
        "[rnd] no framebuffer in this build, doorbells help=%d park=%d, pairs/frame=%u, prime=%u pairs\n",
        help_db, park_db, (unsigned)rg_pairs, (unsigned)rg_prime);
#endif
}
