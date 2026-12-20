// ペア単位の2コア描画パイプライン
//
// 表示ライン 2k と 2k+1 を「ペア k」（k = 0..239）とし、ワーカー（core0・core1）が共有の「次のペア」をスピンロックの中で
// 1 つずつ取っていく（2026-10-16。以前は core0 = 偶数ペア、core1 = 奇数ペアの決め打ち）。各ワーカーはペア単位で全ステージ
// （PSRAM 取得・CLUT 展開・テキスト合成）を行い、完成したラインの絶対番号を render_slot_ready[] に公開する。詳しくは render.c の冒頭
#ifndef SGNANO_VIDEO_RENDER_H
#define SGNANO_VIDEO_RENDER_H

#include <stdbool.h>
#include <stdint.h>
#include "hardware/sync.h"
#include "hardware/structs/nvic.h"
#include "video/vga.h"

// 【T6・2026-09-27】フレームの幾何は**記述子から実行時に決まる**ようになった。
// ここの値は「31kHz のときの値」で、配列の大きさと上限の目安にだけ使う。
// 実際に使うのは render.c の rg_* （`render_start()` が記述子から写す）。
#define RENDER_PAIRS_PER_FRAME (VGA_V_ACTIVE / 2) // 240（31kHz のとき）
// 表示を始める前に core0 単独で作っておくペア数（= VGA_RING_LEAD ライン分）
#define RENDER_PRIME_PAIRS (VGA_RING_LEAD / 2) // 14（31kHz のとき）
#define RENDER_WORKERS 2u       // ペアを取り合うワーカー（core0・core1）
#define RENDER_NONE 0xFFFFFFFFu // render_busy_*: ペアを持っていない

// DMA（取得ch 2本）・ロック・doorbell を用意する。vga_init() から1回だけ呼ぶ（core0）
void render_init(void);
// 【2026-10-17】core1（M33BEATOS）で mb_start() の前に呼ぶ: doorbell の割り込みと、描画の手伝いのタスク（優先度 0）
void render_core1_init(void);
// S: のフラッシュを消して書く前後に core1 から呼ぶ（BASEPRI で切り替えを止めた中で。
// true の間は、描画の手伝いを doorbell の割り込みの中で行う。2026-12-19）
void render_flash_help(bool on);
// core0 の描画のループ（戻らない）。起動の段取りを終えた core0 がここへ入る
void __attribute__((noreturn)) render_core0_loop(void);
// 手伝いを起こす・眠らせる余裕（ライン）。scripts/test_pairs_rtos.py で決めた
#define RENDER_HELP_ON 12
#define RENDER_HELP_OFF 20
void render_help_check(int32_t ready); // ライン割り込みから（SRAM）
extern volatile bool render_helper_active, render_halt;
extern volatile uint32_t render_help_wakes;
void vga_core0_service(
    void); // core0 のループから: core1 から頼まれた表示経路の作り直し（vga.c）

void render_set_framebuffer(const void *fb);
void render_set_mode(vga_mode_t mode); // 描画を止めている間に呼ぶこと
void render_set_backdrop(uint16_t native_color);
uint16_t render_get_backdrop(void);
// FB を隠す（表示経路を作り直さずに、取得をやめて背景色で塗る。ファイラーの F2、2026-10-05）
void render_set_fb_hidden(bool hidden);
bool render_fb_hidden(void);
void render_set_palette(unsigned index, uint16_t native_color);
void render_set_palette_all(const uint16_t *native_colors, unsigned count);

// 状態を初期化し、先頭 RENDER_PRIME_PAIRS ペアを core0 単独で作ってから両コアを動かす。
// line0_abs は「次に表示するフレームのライン0」の絶対番号。
void render_start(uint32_t line0_abs);

// 描画を止める（core0 で呼ぶ）。手伝いがペアを描き終えるのと、取得DMAの完了も待つ（上限つき）
void render_stop(void);

// 取得ch 2本のビットマスク（display_stop() の abort 用）
uint32_t render_dma_mask(void);

void render_print_state(void);
void render_print_info(void);

// ---- 共有状態 ----
extern volatile uint32_t render_slot_ready
    [VGA_RING_LINES]; // スロットに完成しているラインの絶対番号（書くのはそのペアを取ったワーカー）
// 共有の次のペア（まだ誰も取っていないペア）のフレーム番号と先頭ラインの絶対番号。書くのはロックを取ったワーカー
extern volatile uint32_t render_next_f, render_next_abs;
// 各ワーカーが持っている（描いている・予約した）ペアのいちばん前。持っていなければ RENDER_NONE。書くのはそのワーカー
// （取るときは、ここを先に書いてから render_next_* を進める。読み手は render_next_* を先に、ここを後に読む）
extern volatile uint32_t render_busy_f[RENDER_WORKERS],
    render_busy_abs[RENDER_WORKERS];
extern volatile uint32_t render_core_beat
    [RENDER_WORKERS]; // 描画の段を回すたびに増える（生きているしるし。scripts/check_cores.sh）
extern volatile uint32_t render_core_pairs[RENDER_WORKERS]; // 描いたペアの数
// 画面の写し（2026-10-23、ファイラーの Alt+PrintScreen。2026-10-29 に一本化）: 合成し終えたラインを SRAM の受け場へ。窓はアプリ時間にだけ決める（render.c）
#define RENDER_CAP_MAX 32u
extern uint16_t
    *volatile render_cap_buf; // NULL なら写さない。render_cap_n ライン x render_line_pixels() 画素
extern volatile uint32_t render_cap_y0, render_cap_n;
extern volatile uint8_t render_cap_done[RENDER_CAP_MAX];
unsigned render_line_pixels(
    void); // 1 ラインの画素（スロットの幅。640 幅のモードなら 640）
unsigned render_frame_lines(void); // 表示ライン数（480・400 など）
void render_set_lr_256(
    bool
        on); // 640 幅タイミングのままローレゾ面を 256x224 中央表示にする（2026-11-29、ABI 5.22）
void render_set_bm8_geometry(
    void); // モード 7 のビットマップの高さ（200/240）を rg_bm8_* へ写す
           // （2026-12-07、表示を作り直さない）
void render_lr_size(uint16_t *w,
                    uint16_t *h); // いまのローレゾ面の見える大きさ（画素）
extern volatile uint32_t
    render_core0_idle_us; // core0 が描画待ち（WFE）で過ごした累計時間(us)
extern volatile uint32_t
    render_pair_sum_us[RENDER_WORKERS]; // ワーカーごとのペア処理時間の累計(us)
extern volatile uint32_t
    render_pair_cnt[RENDER_WORKERS]; // ワーカーごとの描画ペア数
extern volatile uint32_t render_late_lines
    [RENDER_WORKERS]; // 描いている途中で表示に追い越され、書かずに捨てたライン（0 が正常）
extern volatile uint32_t
    render_rescue_count; // core0 が core1 の遅延ペアを救済描画した回数
extern volatile uint32_t
    render_pair_max_us[RENDER_WORKERS]; // 1ペアの処理時間の最大値(us)。FB の取得の待ちを含む
// 1 ペアの描く時間の最大値(us)。ペアの時間から FB の取得の待ちを引いたもの（2026-12-04）
extern volatile uint32_t render_draw_max_us[RENDER_WORKERS];
// 描く時間の合計（µs、取得の待ちを除く）と、ペアの中で FB の取得を待った時間の合計
extern volatile uint32_t render_draw_sum_us[RENDER_WORKERS],
    render_pair_wait_sum_us[RENDER_WORKERS];
extern volatile uint32_t
    render_timeout[RENDER_WORKERS]; // 待ちが上限に達した回数（0 が正常）

// まだ描き終わっていないいちばん前のラインの絶対番号（表示位置との差が余裕 = min_ready）。SRAM（割り込みから呼ぶ）
uint32_t render_earliest_abs(void);
// フレーム f を描き終えたか: 共有の次のペアが f より後のフレームで、どのワーカーも f 以前のペアを持っていない。SRAM
bool render_frame_done(uint32_t f);
// FB の取得（PSRAM -> リング）の間、core0 を SRAM の中で待たせる（2026-10-11、測定）。core0 がフラッシュ・PSRAM（QMI）を使う仕事
// （Ruby）と取得が重ならないようにする。core1 がペアを描く間は doorbell で core0 を止め、どちらのコアも先読みの転送の終わりを待ってからペアを終える
extern volatile bool render_park_on;
// p が フラッシュ・PSRAM（0x1xxxxxxx）で、FB の取得の間（関所が閉じている）なら、開くまで眠って待つ（タスクからだけ。割り込みの中では
// 何もしない: MPU が止めて待たせる）。USB の完了の受け口が受け場から PSRAM へ写す前に呼ぶ（2026-10-31）
void render_qmi_wait(const void *p);
// PSRAM との間を写す（2026-10-31）: 関所が閉じていれば開くまで眠ってから写す（途中で閉じれば MPU が止めて待たせる）
void render_qmi_copy(void *dst, const void *src, uint32_t n);
extern volatile uint32_t render_park_count, render_park_timeouts,
    render_park_us;

// core0 の描画のループを起こす（__wfe で待っている）。ライン割り込み・開始（core1 から）で呼ぶ
static inline void render_kick(void) {
    __sev();
}
// ライン割り込みから: PSRAM の FB からの取得の処理が止まっていれば次を始める（2026-10-18）
void render_fetch_kick(uint32_t abs_line);

#endif
