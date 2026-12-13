// アプリ層（キー操作・画面のステータス・診断の報告）で共有する宣言（2026-10-02 のリファクタリング）
//
// 【位置づけ】ここにあるものは**すべて冷たい経路**（キーを押したとき・毎秒・起動時にだけ動く）。
// 描画・割り込み・音源の補充からは呼ばない。次の段階で SRAM を空けるときに、
// フラッシュ実行へ戻す候補のまとまりになる（申し送り T7）。
#ifndef SGNANO_APP_APP_H
#define SGNANO_APP_APP_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifndef SGNANO_WATCHDOG_MS
#define SGNANO_WATCHDOG_MS 500
#endif
#ifndef SGNANO_AUDIO_ENABLE
#define SGNANO_AUDIO_ENABLE 1
#endif

// ---- main.c ----
void *
app_task_handle(void); // アプリ（監督）のタスク。コンパクションの持ち主に使う
extern void *app_fb;   // フレームバッファ（PSRAM 非キャッシュ窓）
extern bool app_key_from_uart; // いまのキーは UART から（USB キーボードでない）
extern bool
    app_fb_keep; // true の間は FB の形式を切り替えてもテストパターンを描かない
extern bool
    app_fb_needs_wallpaper; // true: 新規確保・再取得直後（ファイラーで壁紙を描画する）
// FB のページ（動的確保、最大 4 ページ。PSRAM 低位先頭 VMEM_PLANE から取得・解放可能）。アプリ時間に呼ぶ
#define APP_FB_MAX_PAGES 4u
bool app_fb_alloc(
    unsigned want_pages,
    size_t page_bytes); // 0 = 既定 600KB。1 ページ以上で true
bool app_fb_free(
    void); // 全ページを解放（VGA_MODE_NONE かつ非表示・未借用時のみ）
bool app_fb_is_allocated(void);
size_t app_fb_page_bytes(void); // 1 ページの大きさ（600/300/150KB）
unsigned app_fb_pages(void);
unsigned app_fb_disp(void);
unsigned app_fb_write(void);
void app_fb_set_disp(unsigned p);
void app_fb_set_write(unsigned p);
void *app_fb_page(
    unsigned
        p); // ページの先頭（PSRAM 非キャッシュ窓。VGA_H_ACTIVE x VGA_V_ACTIVE x 2 バイト）。無ければ NULL

// ---- keys.c ----
// キーを1つ処理する（アプリ時間に呼ぶ）。表示経路を作り直したら true（そのフレームのアプリ処理を飛ばす）
bool app_handle_key(int key);
// キーの表に重複が無いか数える。起動時に呼び、重複があれば理由を出す
unsigned app_keys_check(void);

// ---- status.c ----
void app_text_demo(void);     // テキスト面のデモ（半角・全角・色・透過）
void app_kbd_echo(int c);     // 打たれた文字をテキスト面の下と UART に出す
void app_status_update(void); // 毎フレームのステータス行（アプリ時間に呼ぶ）

// ---- apptest.c（試験用の仕掛け）----
extern bool app_vga_state_always; // true なら毎秒 [vga] state を出す（s キー）
extern uint32_t app_delay_us;     // 開始をわざと遅らせる（L キー）
extern unsigned
    app_psram_test_kb; // アプリ時間の PSRAM 書き込み試験の量（p キー、0 = 行わない）
void app_psram_write_test(void);
void app_delay_before_start(void);
void app_test_report(void); // 毎秒の報告に試験の結果を足す

// ---- report.c ----
void app_boot_reason_capture(
    void); // 起動直後に1回（ウォッチドッグの理由を覚える）
const char *app_boot_reason_text(void);
void app_boot_crumb_print(
    void);                   // ウォッチドッグで止まった起動がどの段階にいたか
void app_banner(void);       // コンソールがつながったときの起動バナー
void app_report_start(void); // 毎秒の報告の基準をいまにする
// 毎秒の報告。loop_max_us はアプリのループ1周の最長、app_us_max はアプリ時間の最長
void app_report(uint64_t now_us, uint32_t loop_max_us, uint32_t app_us_max);
void app_report_fast(
    bool on); // true: 毎秒の詳細報告（診断用）。false: 出さない（異常時だけ）
void app_core0_stat_line(
    char *buf, size_t cap); // 遠隔コマンド CORESTAT 用（core0 余裕度・稼働率）
void app_counts_line(char *buf,
                     size_t cap); // 遠隔コマンド COUNTS 用（表示経路カウンタ）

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
} app_core_stat_t;
void app_core_stat_get(app_core_stat_t *out);
void app_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us);
// 直近 1 秒に、ペアの中で FB の取得を待った割合と時間（2026-12-04。稼働率には入れない）
void app_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us);

// ---- diag.c（診断ビルドのループ。戻らない）----
void app_diag_psram_loop(void);
void app_diag_no_vga_loop(void);

#endif
