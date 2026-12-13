// Ruby の Machine クラスの下回り（2026-10-11、SPEC_rubymachine.md）。実機は rbrun.c、ホスト試験は scripts/host_ruby/rbmach_host.c
#ifndef SGNANO_RUBY_RBMACH_H
#define SGNANO_RUBY_RBMACH_H

#include <stdbool.h>
#include <stdint.h>

#define RBM_W 640
#define RBM_H 480

int rbm_mode(void); // いまの画面モード
const char *
rbm_set_mode(int m); // 切り替える（終わるまで待つ）。NULL = できた、ほかは理由
bool rbm_fb_visible(void);
void rbm_set_fb_visible(bool on); // 終わるまで待つ
bool rbm_text_visible(void);
void rbm_set_text_visible(bool on); // 終わるまで待つ
void rbm_wait_frames(unsigned n);   // n フレーム待つ
uint16_t *rbm_fb(
    void); // 書き込みページ（640 x 480、1 行 640 画素。実機は PSRAM のキャッシュを通らない窓）
void rbm_fb_clear(
    uint32_t color); // 全面を DMA で埋める（16 ビットの FB。2026-10-29、#38）
// 長い描画の途中で呼ぶ（2026-10-16）。前に譲ってから時間がたっていればアプリのループへ 1 周譲る（映像・USB・ウォッチドッグ）。
// 全面の blit は 1 回 約 0.26 秒かかり、譲らないとループが止まった（[wdt] slow loop）。止める（ESC）のは区切りの口で
void rbm_poll(void);
uint16_t *rbm_page_fb(
    int p); // ページ p（0〜rbm_pages()-1）の先頭（2026-10-16、blit の元のページ）
// FB のページ（2026-10-11）: 表示するページと描くページを別々に選ぶ（ダブルバッファ）。終わるまで待つ。表示の切り替えはフレームの境目
int rbm_pages(void);
const char *
rbm_fb_release(void); // FB を PSRAM アリーナへ解放（NULL = 成功、ほかは理由）
const char *rbm_fb_acquire(
    unsigned
        pages); // FB を動的確保（0 = 最大 4 ページ、NULL = 成功、ほかは理由）
const char *rbm_fb_acquire_ex(
    unsigned pages,
    uint32_t page_bytes); // 1 ページの大きさを指定（0 = 既定 600KB。ABI 5.39）
int rbm_disp_page(void);
void rbm_set_disp_page(int p);
int rbm_write_page(void);
void rbm_set_write_page(int p);
uint16_t rbm_rgb(unsigned r, unsigned g, unsigned b); // 0..255 -> 画素の値
uint32_t rbm_ms(void); // 起動からのミリ秒（Machine.ms）
// いまの日時（2026-10-16、Time.now）: 1970 年からの UTC の µs。時計（NTP）を合わせていなければ、ファイルの既定の日時
// （2026-10-04 12:00 日本時間、src/fs/fstime.h）に起動からの時間を足したもの
uint64_t rbm_utc_us(void);
bool rbm_clock_set(void); // 時計を合わせてある（Machine.clock_set?）
// キー（2026-10-16、Machine.key など）。コードは src/input/keycode.h（文字は ASCII、特殊キーは 0x80 以上）。ESC は実行を止めるので届かない
int rbm_key(
    bool wait); // 次のキー（届いた順）。無ければ -1（wait なら届くまで待つ）
void rbm_key_clear(void); // 届いて取っていないキーを捨てる
bool rbm_key_down(
    int key); // いま押されているか（USB キーボードだけ。修飾キーは 0x100 Shift・0x101 Ctrl・0x102 Alt）
bool rbm_keyboard(void); // USB キーボードがつながっている
uint32_t
rbm_seed(void); // 乱数の始めの種（実機はタイマー、ホスト試験は決まった値）

struct VM;
bool rbmachine_init(
    struct VM *
        vm); // Machine・Machine::FrameBuffer を定める（rbfile_init と同じ所で）

// ---- 画面モード 3（2026-10-17）: CLUT8 の FB とローレゾ面 ----
int rbm_fb_bytes(
    void); // 書き込みページの 1 画素のバイト数（モード 3 = CLUT8・モード 4 = CLUT4 は 1、ほかは 2）
int rbm_fb_bits(
    void); // 1 画素のビット数（モード 3 は 8、モード 4 は 4（1 行 320 バイト・上位ニブルが左）、ほかは 16。2026-10-17）
const uint16_t *rbm_fb_palette_table(
    void); // FB のパレット 256 色（gfx が近い色を探すのに使う。2026-11-13）
void rbm_fb_palette(int i,
                    uint16_t native); // CLUT8 のパレット（0〜255）。すぐ効く
uint16_t rbm_fb_palette_get(int i);
// ローレゾ面（320x240、BG 2 面 + オブジェクト 128 個。video/lowres.h と同じ形・同じ値）
#define RBM_LR_W 320
#define RBM_LR_H 240
#define RBM_LR_MAP_W 64
#define RBM_LR_MAP_H 64
#define RBM_LR_OBJS 128
#define RBM_LR_COLORS 128
#define RBM_LR_TRANSPARENT 0x80 // パターンの画素の bit7 = 透過
#define RBM_LR_ME_TILE                                                         \
    0x03FFu // マップのます（16 ビット、2026-10-31）: bit0-9 タイル、bit10 横反転、bit11 縦反転、bit12-15 パレット
#define RBM_LR_ME_HFLIP 0x0400u
#define RBM_LR_ME_VFLIP 0x0800u
#define RBM_LR_ME_PAL_SHIFT 12
#define RBM_LR_ME_PALS 16 // BG から指せるパレットの数
typedef struct {
    int16_t x, y;
    uint16_t pattern, attr;
    uint32_t attr2;
} rbm_lr_obj_t; // lr_obj_t と同じ（12 バイト）
#define RBM_LR_OBJ_SHOW                                                        \
    0x4000u // attr: bit0-7 高さ-1、bit8-9 幅（0=8 1=16 2=32 3=64）、bit10-11 優先度、bit12 横反転、bit13 縦反転、bit14 表示
typedef struct {
    bool bg[2], obj;
    uint16_t sx[2], sy[2];
} rbm_lr_ctrl_t;
bool rbm_lr_open(void); // ローレゾ面が開いている（モード 3〜6 で開く）
uint8_t *rbm_lr_pattern(
    uint32_t *
        bytes); // パターン（64 バイト = 8x8 の 1 タイル）。直接書く（すぐ効く）
uint16_t *
rbm_lr_map(int plane); // マップ（64 x 64 ます、1 ます 16 ビット）。直接書く
int rbm_lr_map_palettes(
    void); // マップのますから指せるパレットの数（開いた本数と 16 の小さい方）
uint16_t *rbm_lr_palette(int pal); // パレット（128 色、画素の値）。直接書く
int rbm_lr_planes(void);
int rbm_lr_palettes(void);
// オブジェクトとスクロール・表示の切り替えは影に書き、rbm_lr_commit で次のフレームの頭（アプリ時間）にまとめて写す
// （描いている途中のフレームでオブジェクトが半分だけ動いて見えないように）
rbm_lr_obj_t *rbm_lr_oam(void);
rbm_lr_ctrl_t *rbm_lr_ctrl(void);
void rbm_lr_commit(void);
// オブジェクトの回転・拡大縮小（2026-12-03）。attr2 の bit6-13 / bit14-29 を使う。
// rot は 0..239（240..255 は 0 と同じ）、scale は 16 ビット 2 の補数（0 = 1 倍）。
void rbm_lr_obj_set_transform(int i, unsigned rot, int scale);
void rbm_lr_obj_get_transform(int i, unsigned *rot, int *scale);
// 面ごとの表示とスクロール（2026-11-29、α3: BG 0〜3）。BG0・BG1 は rbm_lr_ctrl() と同じ所、BG2・BG3 は別の影。影に書くだけ（rbm_lr_commit で写す）。
// 面の番号が 0〜3 の外なら false
bool rbm_lr_bg_get(int plane, bool *on, int *sx, int *sy);
bool rbm_lr_bg_set(int plane, bool on, int sx, int sy);
// M7（画面モード 8・9、2026-11-29）: BG0 のアフィン面。24.8 固定小数点（1.0 = 256）。
// 裏面に書いて rbm_lr_m7_commit。次のフレームの頭に切り替わる。
void rbm_lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t tx, int32_t ty);
void rbm_lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t cx, int32_t cy, int32_t shx, int32_t svy);
void rbm_lr_m7_set_line(int L, int32_t u0, int32_t v0, int32_t du, int32_t dv);
void rbm_lr_m7_clear_lines(void);
void rbm_lr_m7_begin(void);
void rbm_lr_m7_commit(void);
void rbm_lr_m7_set_over(int mode);
int rbm_lr_m7_get_over(void);
void rbm_lr_m7_set_plane(int plane);
int rbm_lr_m7_get_plane(void);
bool rbm_lr_m7_active(void);
// ラスタオペレーションリスト（2026-10-28）: 表示ライン y（0..479）の背景色・ローレゾ BG の CLUT/スクロール。
// アプリ時間（Ruby のタスク）から書く。描画は毎フレームこの表を読む
void rbm_lr_raster_clear(void);
void rbm_lr_raster_backdrop(int y, uint16_t color);
void rbm_lr_raster(int plane, int y, int clut, int sx, int sy);
void rbm_lr_raster_wave(int plane, const uint8_t *table, unsigned n,
                        unsigned phase);

// ---- 画面モード 7（2026-10-23）: 320x200、1 画素 1 バイト（256 色のパレットの番号）のビットマップ。video/bitmap8.h ----
#define RBM_BM_W 320
#define RBM_BM_H 200
uint8_t *rbm_bm8(
    void); // 行の順に 320 x 200 バイト。モード 7 を一度も選んでいなければ NULL
void rbm_bm8_palette(int i, uint16_t native); // 色の番号 i（0〜255）。すぐ効く
uint16_t rbm_bm8_palette_get(int i);

// ---- 機械の状態（読むだけ、2026-10-17。テスト用アプリの Ruby 版 samples/ruby/testapp/ のため）----
typedef struct {
    const char *timing, *mode_name,
        *fb_name; // タイミング・画面モード・FB の形式の名前
    uint32_t line_hz,
        frame_hz_x100; // ライン周波数（Hz）・フレームレート（Hz x 100）
    uint32_t frames, underrun, fifo_stall, recover, late_start, late_render;
    uint32_t pair_us[2]; // 1 ペアを描く時間の最大（µs、ワーカーごと）
    uint16_t lr_w,
        lr_h; // ローレゾ面の見える大きさ（画素、2026-11-29、ABI 5.22）
} rbm_video_info_t;
void rbm_video_info(rbm_video_info_t *o);
typedef struct {
    uint32_t
        idle_pct_x10; // 直近 1 秒の Core 0 余裕度（% x 10、例 703 = 70.3%）
    uint32_t
        busy_pct_x10; // 直近 1 秒の Core 0 稼働率（% x 10、例 275 = 27.5%）
    uint32_t idle_us; // 直近 1 秒の Core 0 アイドル待機時間（µs）
    uint32_t busy_us; // 直近 1 秒の Core 0 描画処理時間（µs）
    uint32_t pair_max_us[2]; // Core 0 / Core 1 の最長ペア描画時間（µs）
    uint32_t pairs[2];       // Core 0 / Core 1 の直近 1 秒の描画ペア数
    uint32_t min_ready;      // 直近 1 秒の最小先読み完了ライン数
} rbm_core_stat_t;
void rbm_core_stat(rbm_core_stat_t *o);
void rbm_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us);
// Core 0 がペアの中で FB の取得を待った割合（% x 10）・時間（µs）。2026-12-04、ABI 5.34
void rbm_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us);
uint32_t rbm_core_id(void);
typedef struct {
    char name[16];
    uint8_t state, prio, base_prio, current, suspended, qmi, core, reserved;
    uint32_t stack_size, stack_unused, run_us, switches;
} rbm_task_info_t;
unsigned rbm_task_info(rbm_task_info_t *out, unsigned max);
typedef struct {
    uint32_t uptime_s, mem_free,
        mem_largest; // 起動からの秒・SRAM のアリーナの空きの合計と最大の塊
    uint32_t usb_devices, hubs, pads, usb_reinit, usb_wedged;
    bool kbd, mouse;
    uint16_t kbd_vid, kbd_pid;
    uint8_t kbd_leds; // bit0 NumLock・bit1 CapsLock・bit2 ScrollLock
} rbm_sys_info_t;
void rbm_sys_info(rbm_sys_info_t *o);
typedef struct {
    bool connected;
    uint8_t buttons;
    int32_t x, y, wheel;
} rbm_mouse_t; // buttons: bit0 左・bit1 右・bit2 中
void rbm_mouse(rbm_mouse_t *o);
// ペンタブレット（2026-10-23、usbtablet.h）。tool: 0 なし・1 ペン・2 消しゴム・3 マウス、pad: bit0 / bit1 = 板のボタン
typedef struct {
    bool connected, ready, proximity, tip, button1, button2;
    uint8_t tool, pad;
    uint16_t x, y, pressure, x_max, y_max, pressure_max;
    int32_t wheel;
    const char *name;
} rbm_tablet_t;
void rbm_tablet(rbm_tablet_t *o);
#define RBM_PAD_MAX 4
#define RBM_PAD_AXES 6
typedef struct {
    bool connected;
    uint16_t vid, pid;
    uint8_t hat, buttons_n, axes_mask;
    uint32_t buttons;
    int16_t axis[RBM_PAD_AXES];
} rbm_pad_t;
bool rbm_pad(int i, rbm_pad_t *o); // つながっていなければ false
typedef struct {
    rbm_pad_t base;
    uint32_t buttons_raw;
    uint8_t layout;
} rbm_pad_ex_t;
bool rbm_pad_ex(int i, rbm_pad_ex_t *o); // + buttons_raw（記述子の生）と layout
bool rbm_pad_rumble(int i, int weak,
                    int strong); // DS3 だけ（weak 0/1、strong 0..255）
#define RBM_MSC_MAX 4
typedef struct {
    char vendor[9], product[17];
    uint32_t mb;
} rbm_msc_t;
bool rbm_msc(int i,
             rbm_msc_t *o); // USB ストレージ（つながっていなければ false）

#endif
