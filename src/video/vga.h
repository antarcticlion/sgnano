// sgnano VGA 出力（PIO0 + DMA + ライン割り込み）
#ifndef SGNANO_VIDEO_VGA_H
#define SGNANO_VIDEO_VGA_H

#include <stdint.h>
#include "pico/stdlib.h"

// ---- クロック ----
#define VGA_SYSCLK_KHZ 302400u // clk_sys
#define VGA_CLKS_PER_DOT                                                       \
    12u // 1ドット = 12 sysclk（整数分周のみ）。302.4MHz/12 = 25.2MHz

// ---- 水平タイミング（ドット単位）----
#define VGA_H_ACTIVE 640u
#define VGA_H_FP 16u
#define VGA_H_SYNC 96u
#define VGA_H_BP                                                               \
    49u // 標準の 48 より 1 増やして HTOTAL=801（水平31.46kHz/垂直59.92Hz で標準に近い）
#define VGA_H_TOTAL (VGA_H_ACTIVE + VGA_H_FP + VGA_H_SYNC + VGA_H_BP) // 801

// ---- 垂直タイミング（ライン単位）----
// ライン番号は「表示開始ライン = 0」とする。
//   0..479   表示
//   480..489 フロントポーチ / 490..491 VSYNC(Low) / 492..524 バックポーチ
#define VGA_V_ACTIVE 480u
#define VGA_V_FP 10u
#define VGA_V_SYNC 2u
#define VGA_V_BP 33u
#define VGA_V_TOTAL (VGA_V_ACTIVE + VGA_V_FP + VGA_V_SYNC + VGA_V_BP) // 525
#define VGA_V_SYNC_START (VGA_V_ACTIVE + VGA_V_FP)                    // 490
#define VGA_V_SYNC_END (VGA_V_SYNC_START + VGA_V_SYNC)                // 492

// ---- ピン割り当て ----
#define VGA_PIN_RGB_BASE                                                       \
    1u // GP1..GP15 = R4..R0, G4..G0, B4..B0（各色 LSB が若い番号。2026-10-03 の基板）
#define VGA_PIN_RGB_COUNT 15u
#define VGA_PIN_HSYNC 16u
#define VGA_PIN_VSYNC 17u

// vga.pio の固定タイミング（1ライン 9612 sysclk）との整合確認。
// タイミングを変える場合は vga.pio のループ回数も合わせて変更すること。
_Static_assert(((VGA_H_TOTAL * VGA_CLKS_PER_DOT) == 9612),
               "vga.pio の1ライン長(9612clk)と不一致");
_Static_assert(((VGA_H_SYNC * VGA_CLKS_PER_DOT) == 1152),
               "vga.pio の同期期間(1152clk)と不一致");
_Static_assert((((VGA_H_SYNC + VGA_H_BP) * VGA_CLKS_PER_DOT) == 1740),
               "vga.pio の表示開始位置(1740clk)と不一致");
_Static_assert(((VGA_H_FP * VGA_CLKS_PER_DOT) == 192),
               "vga.pio のフロントポーチ(192clk)と不一致");
_Static_assert((VGA_H_ACTIVE == 640),
               "vga.pio のピクセル数(2ピクセル x 320回)と不一致");

// ---- ピクセル形式（ピン順ネイティブ形式）----
// 【2026-10-03 の基板から】GP1=R4(LSB) .. GP5=R0(MSB)、G・B も同じ向き。PIO は bit0 を GP1 へ出すので
//   bit0-4 = R（bit0 が LSB）, bit5-9 = G, bit10-14 = B, bit15=0
// つまり R と B の位置を入れ替えた RGB555（いわゆる BGR555）。各色の中でビットを反転する必要はない。
// （それより前の基板は GP1=R0(MSB) で、一般的な RGB555 を15ビット反転した形式だった。）
// PIO 側ではビットを並べ替えない。色はすべてここで作る（描画コードは必ず RGB() か rgb555_to_native()）。

//
// 【旧ボード用・2026-10-03】CMake の `-DSGNANO_RGB_MSB_FIRST=ON` で、旧ボード（GP1=R0(MSB)）の向きにする。
// 新しい基板の映像回路が不良で、当面は旧ボードで映像を出すため。旧ボードの形式は
// 各色の中でビットが逆（一般的な RGB555 を15ビット反転したもの）。
#ifndef SGNANO_RGB_MSB_FIRST
#define SGNANO_RGB_MSB_FIRST 0
#endif

#if SGNANO_RGB_MSB_FIRST
// 5ビットを反転する（定数なら畳み込まれる）
#define VGA_REV5(x)                                                            \
    ((((x) & 1u) << 4) | (((x) & 2u) << 2) | ((x) & 4u) | (((x) & 8u) >> 2) |  \
     (((x) & 16u) >> 4))

// 一般的な RGB555 -> 旧ボードのネイティブ形式（32bit反転して右シフト = 15ビット反転）
static inline uint16_t rgb555_to_native(uint16_t c) {
    uint32_t r;
    __asm__("rbit %0, %1" : "=r"(r) : "r"((uint32_t)c));
    return (uint16_t)(r >> 17);
}

// 各 0..31。描画コードは必ずこのマクロで色を作る（定数なら畳み込まれる）
#define RGB(r, g, b)                                                           \
    ((uint16_t)(VGA_REV5((r) & 31u) | (VGA_REV5((g) & 31u) << 5) |             \
                (VGA_REV5((b) & 31u) << 10)))
#else
// 一般的な RGB555（bit14-10=R, bit9-5=G, bit4-0=B）-> ネイティブ形式（R と B を入れ替える）
static inline uint16_t rgb555_to_native(uint16_t c) {
    return (uint16_t)((((c >> 10) & 31u) | (c & (31u << 5))) |
                      ((c & 31u) << 10));
}

// 各 0..31。描画コードは必ずこのマクロで色を作る（定数なら畳み込まれる）
#define RGB(r, g, b)                                                           \
    ((uint16_t)(((r) & 31u) | (((g) & 31u) << 5) | (((b) & 31u) << 10)))
#endif

// ---- PSRAM フレームバッファを組み込むか（CMake の SGNANO_PSRAM_FB。既定 ON）----
// OFF にすると RGB555 / CLUT8 / CLUT4 の経路（取得DMA 2本・CLUT展開・パレット）が丸ごと消え、
// VGA_MODE_NONE（背景色 + ローレゾ面 + テキスト面）だけになる。
// **PSRAM 自体は使い続ける**（CD 音声の先読みバッファ）。外れるのは「表示のための取得」だけ。
#ifndef SGNANO_PSRAM_FB
#define SGNANO_PSRAM_FB 1
#endif

// ---- ラインバッファのリング ----
// フレームバッファ（PSRAM 上 640x480 RGB555）から、DMA で表示ラインの少し先までをリングへコピーする。
// 表示ライン y は固定でリングの (y % VGA_RING_LINES) 番目を使う（480 が割り切れるのでフレーム間でも対応が変わらない）。
#define VGA_RING_LINES 32u
#define VGA_RING_LEAD 28u // 表示ラインから最大この本数先までコピーする
_Static_assert(((VGA_V_ACTIVE % VGA_RING_LINES) == 0),
               "リング本数は表示ライン数の約数にすること");
_Static_assert(((VGA_RING_LEAD + 2) <= VGA_RING_LINES),
               "先行本数はリング本数-2 以下にすること");

// ---- ピクセル形式（フレームバッファ側）----
// PIO へ渡すラインバッファは常にネイティブ16bit形式だが、PSRAM 上のフレームバッファは
// 下の3形式から選べる。CLUT モードでは、コピー後に CPU がパレット展開してからリングへ置く。
typedef enum {
    VGA_MODE_RGB555 =
        0, // 16bpp ネイティブ形式そのまま。1280 B/ライン（計 600KB）。CPU展開なし
    VGA_MODE_CLUT8, // 8bpp パックド。256色パレット。640 B/ライン（計 300KB）
    VGA_MODE_CLUT4, // 4bpp パックド。16色パレット。320 B/ライン（計 150KB）
                    //   1バイトに2ピクセル。**上位ニブルが左のピクセル**
    VGA_MODE_NONE, // フレームバッファを表示しない。背景色1色で埋める。PSRAM の取得を一切行わない
} vga_mode_t;

#define VGA_MODE_COUNT 4u

#define VGA_PALETTE_SIZE 256u

// 各モードの1ライン分のバイト数（NONE は取得しないので 0）
static inline uint32_t vga_mode_stride(vga_mode_t m) {
    return (((m == VGA_MODE_RGB555)
                 ? (VGA_H_ACTIVE * 2)
                 : ((m == VGA_MODE_CLUT8)
                        ? VGA_H_ACTIVE
                        : ((m == VGA_MODE_CLUT4) ? (VGA_H_ACTIVE / 2) : 0))));
}

// 各モードの FB が実際に使う 1 ページ分のバイト数（NONE は 0）。
// RGB555 は 600KB、CLUT8 は 300KB、CLUT4 は 150KB。FB はこの大きさで確保する
// （2026-12-08。従来は 600KB 固定で、CLUT4 では 450KB/ページが無駄だった）。
static inline uint32_t vga_mode_fb_bytes(vga_mode_t m) {
    return ((uint32_t)vga_mode_stride(m) * VGA_V_ACTIVE);
}

// モード名（ログ用。6文字に揃えてある）
static inline const char *vga_mode_name(vga_mode_t m) {
    return (((m == VGA_MODE_RGB555)
                 ? "RGB555"
                 : ((m == VGA_MODE_CLUT8)
                        ? "CLUT8 "
                        : ((m == VGA_MODE_CLUT4) ? "CLUT4 " : "NONE  "))));
}

// ---- API ----
// GPIO・PIO・DMA・割り込みを設定する（まだ出力は始めない）。core0 から呼ぶ。
void vga_init(void);

// フレームバッファを設定する（4バイト境界。1ラインのバイト数は vga_mode_stride() を参照）。
// PSRAM の場合は非キャッシュ窓（PSRAM_NOCACHE_BASE）のアドレスを渡し、CPU の読み書きも同じ窓で行うこと
// （XIP キャッシュとの不整合を避けるため）。vga_start() の前に呼ぶ。
void vga_set_framebuffer(const void *fb);

// フレームバッファの形式を切り替える。既定は VGA_MODE_RGB555。
// 表示中に呼ぶと、リングを作り直す間（数ライン）画面が乱れる。フレームバッファの中身は
// 呼び出し側が新しい形式で描き直すこと。
void vga_set_mode(vga_mode_t mode);

// ---- 表示の消灯（画面モード0）----
// ライン表を黒へ向け直すだけ。**同期のタイミングは変わらない**ので、モニタは取り直さない
void vga_set_blank(bool on);
bool vga_blanked(void);

// ---- 複合同期（CSYNC、T6）----
// 記述子が `csync` を持つタイミング（15kHz 系）で、HSYNC ピンへ複合同期を出す。
// **既定は CMake の `SGNANO_CSYNC`（既定 OFF = H/V 分離のまま）**。15kHz を
// H/V 分離で映せるモニタで確認済みなので、そちらを壊さない。`Ctrl-D` で切り替える。
// 作り直しを伴うので、表示経路を止めてから反映する（呼べばその場で作り直す）。
void vga_set_csync(bool on);
bool vga_csync_enabled(void);
bool vga_csync_active(void); // いまのタイミングで実際に出しているか
vga_mode_t vga_get_mode(void);

// パレットを設定する（CLUT モードのみ有効）。色は RGB() マクロで作ったネイティブ形式で渡す。
// CLUT4 は下位16エントリだけを使う。展開用の内部テーブルもここで作り直す。
void vga_set_palette(unsigned index, uint16_t native_color);
void vga_set_palette_all(const uint16_t *native_colors, unsigned count);

// VGA_MODE_NONE のときに画面を埋める色（RGB() マクロで作ったネイティブ形式）。
// 将来はローレゾ面の透過画素の位置にもこの色が出る。
void vga_set_backdrop(uint16_t native_color);
uint16_t vga_get_backdrop(void);

// ---- ラスタオペレーションリスト（2026-10-28）----
// 表示ラインごとの処理。**アプリ時間にだけ書き換える**（描画中に書くと、そのフレームの途中から変わる）。
// 描画は毎フレームこの表を読む。書かないラインはグローバルの背景色・lr_ctrl の値のまま。
//   flags のビットが立っている項目だけ、そのラインで使う。
//   ローレゾは縦2倍のとき、ペアの先頭の表示ライン（2L）の項目を使う（1本のローレゾラインを2本で共有するため）。
#define VGA_RASTER_BACKDROP 0x01u // backdrop を使う
#define VGA_RASTER_LR0 0x02u      // BG0 の clut / sx / sy を使う
#define VGA_RASTER_LR1 0x04u      // BG1 の clut / sx / sy を使う
typedef struct {
    uint16_t backdrop; // そのラインの背景色（RGB() のネイティブ形式）
    int16_t sx[2];     // スクロールの補正（lr_ctrl.sx に足す。負もよい）
    int16_t sy[2];     // スクロールの補正（lr_ctrl.sy に足す。負もよい）
    uint8_t clut
        [2]; // パレット番号の補正（マップのパレット番号に足す。本数-1 で頭打ち）
    uint8_t flags; // VGA_RASTER_* のビット
} vga_raster_t;
// 【2026-11-13】表（6.7KB）は使い始めたときに SRAM のアリーナから取る（SRAM 不足 #78、ユーザー判断。いつも .bss に置いていた）。
// 取っていない間は NULL で、描画は「指定なし」と読む。PSRAM には置かない: 描画の手伝い（core1）は表示の取得の間も走り、PSRAM に触れない
extern vga_raster_t *volatile vga_raster;
static inline const vga_raster_t *vga_raster_at(unsigned y) {
    vga_raster_t *const t = vga_raster;
    return (((t && (y < VGA_V_ACTIVE)) ? (&t[y]) : NULL));
}
// 【2026-11-29、α3】BG2・BG3 のラスタは別の表（SPEC_lowres_bg4.md）。BG2・BG3 のラスタを書いたときだけ取る（5.8KB）。
// 2 面のプログラムの SRAM は増やさない。行の番号は vga_raster と同じ。flags は下の 2 ビット
#define VGA_RASTER_LR2 0x01u // BG2 の clut / sx / sy を使う
#define VGA_RASTER_LR3 0x02u // BG3 の clut / sx / sy を使う
typedef struct {
    int16_t sx[2]; // BG2, BG3 のスクロールの補正
    int16_t sy[2];
    uint8_t clut[2];
    uint8_t flags; // VGA_RASTER_LR2 / LR3
    uint8_t pad;
} vga_raster_ext_t;
extern vga_raster_ext_t *volatile vga_raster_ext;
bool vga_raster_ensure(
    void); // 表を取る（取ってあれば何もしない）。取れなければ false（書き込みは捨てる）
bool vga_raster_ext_ensure(void); // BG2・BG3 の表を取る（本の表も取る）
void vga_raster_reset(
    void); // 全ラインを「指定なし」に戻す（表は持ったまま。プログラムの raster_clear）
void vga_raster_clear(
    void); // 表を返す（プログラムの始め・終わり。アプリ時間に）
void vga_raster_set_backdrop(unsigned y, uint16_t native_color);
void vga_raster_set_lowres(unsigned y, unsigned plane, unsigned clut, int sx,
                           int sy); // plane は 0〜3（2・3 は 2026-11-29）
// サイン波テーブル（uint8_t、128 = 0）から、全表示ラインの sx を一括で書き換える。
// ライン y の値は table[(phase + y) % n]。clut / sy はそのまま（2026-10-28）
void vga_raster_wave(unsigned plane, const uint8_t *table, unsigned n,
                     unsigned phase);
// FB の表示を隠す / 戻す（表示経路は作り直さない。隠している間は PSRAM から取得しないので、帯域も空く）
void vga_set_fb_visible(bool on);
bool vga_fb_visible(void);

// 2つのSMを同期起動し、出力を始める
void vga_start(void);

// 表示経路を止める（vga_start() で再開）。PSRAM へ大量に書く前に呼ぶと、表示用の取得 DMA と
// QMI を奪い合わずに済む。止めている間は画面が出ない（黒）。
void vga_stop(void);
bool vga_running(
    void); // 表示経路が動いているか（テキスト面の入れ替えの前後で使う）

// 起動ログ用の情報を出力する
void vga_print_info(void);

// 表示経路を作り直す。ライン同期を失って TX FIFO が毎ライン枯渇するような状態からの復帰用。
// 再同期のあいだ（数ライン）画面が乱れる。core0 のメインループから呼ぶこと。
void vga_recover(void);

// 診断用: コピー処理の内部状態を出力する（映像が止まったときの切り分け用）
void vga_print_state(void);

// 統計（割り込みハンドラが更新）
extern volatile uint32_t vga_frame_count;
extern volatile uint32_t vga_line_index;
extern volatile uint32_t
    vga_underrun_count; // 表示に間に合わなかったライン数（0 が正常）
extern volatile uint32_t
    vga_fifo_stall_count; // RGB用SMの TX FIFO が枯渇したライン数（0 が正常。増えると画面が横にずれる）
extern volatile uint32_t
    vga_min_ready; // 表示直前のコピー済みライン数の最小値（読み出し側が 0xFFFF に戻して区間最小値として使う）
extern volatile uint32_t vga_recover_count; // 表示経路を作り直した回数
extern volatile uint32_t vga_stop_count,
    vga_stop_hsync_low; // 表示経路を止めた回数・そのとき HSYNC が同期の最中だった回数
// 表示経路が壊れた（RGB用SMの TX FIFO が連続して枯渇した）ことを検出したときに立つ。
// メインループが見つけたら vga_recover() を呼んで 0 に戻すこと（割り込み内では復帰できない）。
extern volatile uint32_t vga_recover_request;
extern volatile uint32_t
    vga_start_timeout; // display_start() の FIFO 待ちが上限に達した回数
// ライン単位の枯渇が何ライン続いたら異常とみなすか（正常時は単発なので当たらない）
#define VGA_STALL_RUN_LIMIT 32u
// 枯渇が起きた表示ラインを先頭から数件だけ記録する（どこで始まったかの切り分け用）
#define VGA_STALL_LOG 8u
extern volatile uint16_t vga_stall_lines[VGA_STALL_LOG];
extern volatile uint32_t vga_stall_log_n;
// 枯渇の「最初」と「復帰要求を出した時点」の状態。printf をまたがず同じ割り込み内で読むので、
// ライン番号・DMA・PIO の値どうしが同じ瞬間のものとして比較できる。
//   [0]=line [1]=ctrl_idx [2]=data_cnt [3]=txlevel [4]=rgb_pc(相対) [5]=描画中か
#define VGA_STALL_SNAP_N 6u
extern volatile uint32_t vga_stall_snap_first[VGA_STALL_SNAP_N];
extern volatile uint32_t vga_stall_snap_last[VGA_STALL_SNAP_N];
// 比較用に、正常に動いているときの同じ値も毎フレーム取る（表示の途中のライン）
extern volatile uint32_t vga_snap_ok[VGA_STALL_SNAP_N];
#define VGA_SNAP_OK_LINE 300u
// 1ペア（2ライン）の処理時間の最大値と待ちの打ち切り回数は render.h の
// render_pair_max_us[] / render_timeout[] を参照する。

#endif
