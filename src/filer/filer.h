// ファイラー（2026-10-05）。起動直後のアプリ。PC-98 のフリーソフト「FD」に倣い、1つのフォルダのファイルを2列に並べ、
// カーソルで選んで Enter で拡張子に合ったビュアーを開く（PNG = 画像、TXT = テキスト、ほか = バイナリダンプ）。
//
// 画面はモード2（テキスト + RGB555 の FB）。FB は画像の表示に使い、ファイラーはテキスト面に描く。
// F1 ヘルプ、F2 FB の表示、F3 テキスト面の表示、ESC でこの3つを初期状態に戻す。F10 でテスト用アプリへ。
//
// 【コードの置き場所】キー処理と画面の書き換え（filer.c など）は**フラッシュ**に置き、**アプリ時間にだけ**呼ぶ
// （アプリ時間は描画が PSRAM から取り出していないので、フラッシュを読んでも FB の表示を乱さない）。
// アプリ時間の外で動くもの（USB の完了コールバック・PNG の解読）は SRAM に置く。
#ifndef SGNANO_FILER_FILER_H
#define SGNANO_FILER_FILER_H

#include <stdbool.h>
#include <stdint.h>

void filer_init(void); // 起動時に1回（表示を始める前）
void filer_enter(
    void); // ファイラーに戻ったとき（画面を描き直す。アプリ時間に呼ぶ）
void filer_begin_language(
    void); // シェル・言語の画面へ（ファイラータスクを次に終わらせる）
void filer_pending_python_app_time(
    void); // 手操作の .py 起動を core0 のアプリ時間で行う（2026-11-04）
void filer_release_sram(
    void); // 一覧・下書きの SRAM を返す（MicroPython のローレゾ面のため。2026-10-30）
bool filer_run_ruby(const char *full, const char *name,
                    uint32_t size); // 遠隔テスト用（2026-10-30）
bool filer_select_path(
    const char *full,
    bool
        open_dir); // 遠隔コマンド FSEL / FCD: フォルダを開いてカーソルを名前に（2026-10-31、試しの口）
bool filer_run_ruby_args(
    const char *full, const char *name, uint32_t size, int argc,
    const char *const *argv); // 同じく、外部実行ファイルへ引数（2026-10-31）
// 起動後の画面が boot=shell なら、ファイラータスクが 1 回だけシェルを開く（2026-12-18）。開いたら true
bool filer_boot_shell_try(void);
void filer_release_compose(
    void); // テキスト面の下書き（約 14KB）を返す。ZMODEM の間、SRAM を空ける（2026-10-30）
void filer_leave(
    void); // 一覧と下書きの置き場を返す（PNG を開く前にも呼ぶ。アプリ時間に呼ぶ）
void filer_leave_app(
    void); // テスト用アプリへ移る前（filer_leave に加えて exFAT・NTFS のボリュームも閉じる）
void filer_hold(
    bool
        on); // true の間は画面を描かない（起動時のバナー、2026-10-10）。false で描き直す
bool filer_owns_f10(
    void); // true の間は F10 をファイラー（エディタ）へ渡す（2026-10-10）
// キーを1つ（アプリ時間に呼ぶ）。表示経路を作り直したら true
bool filer_key(
    int key,
    int rich); // key = 今までの形、rich = 修飾キーつきの形（keycode.h の KEY_MOD_*。2026-10-18）
void filer_app_time(
    void); // ファイラーが動いている間の画面（ファイラータスクの app-time）
void filer_global_time(
    void); // どの画面でも回す全体の仕事（S:・USB・CD・一覧の取り込み。監督タスク）
bool filer_language_active(void); // シェル・言語の画面が動いている
bool filer_language_app_time(
    void); // その画面を 1 フレーム進める（監督タスク）。false = 終わった

// ---- ファイラーのタスク（2026-11-03、app タスクから分けた）----
bool filer_task_start(
    void); // 固定の 16KB PSRAM スタックで作る。false = 取れない
void filer_task_stop(void); // 終わらせてスタックを返す
bool filer_task_active(void);
bool filer_task_is_self(
    void); // いまファイラーのタスクで動いている（コンパクションのポンプ用）
void filer_task_post_key(int key, int rich);
bool filer_task_app_time(
    void); // 1 フレームぶん動かす。true = video_start_frame まで済ませた
void filer_work(
    void); // 毎フレーム（開始後）: 長い仕事（PNG の解読）。SRAM のコード
void filer_font_install_work(
    void); // フォントのインストールの続き（アプリタスク。filer_work から）
// 長い仕事の中から、アプリのループを1周ぶん回す（描画終了を待つ -> アプリ時間 -> 開始 -> USB・キー）。main.c
void app_yield(void);
// 読み書き（S: の書き溜め・exFAT / NTFS の fs_poll）だけを進める 1 回（2026-12-06）。アプリのループ全体を回すと入れ子になる所
// （プログラムの後片づけの中など）で使う。画面・キー・遠隔コマンドは回さない
void app_yield_io(void);
// 待つ間の 1 回（2026-10-23）: アプリのタスクなら app_yield（ループを 1 周）、ほかのタスク（Ruby）なら少し眠る（アプリが回るので譲らなくてよい）
void app_yield_any(void);
bool app_is_app_task(void); // 呼んだのがアプリのタスクか（2026-10-23）
void filer_log_flush(
    void); // 溜めたログを出す（開始後に毎フレーム、入れ子のループからも。SRAM）
// ポップアップの外枠を、文字を変えずに線のアトリビュートで付ける（2026-10-29 ユーザー指示）
void filer_frame(unsigned x, unsigned y, unsigned w, unsigned h);

// ---- Ruby のファイル操作のための口（2026-10-11、SPEC_rubyfile.md）----
#include <stdint.h>
enum {
    FDRV_NONE,
    FDRV_FAT_MSC,
    FDRV_FAT_FLOPPY,
    FDRV_EXFAT,
    FDRV_NTFS,
    FDRV_ISO,
    FDRV_OTHER
};
typedef struct {
    uint8_t type;  // FDRV_*
    uint8_t msc;   // USB ストレージの番号（usbmsc_get / fs_open）
    uint32_t plba; // 区画の先頭
    bool ready;    // 媒体が読める
} filer_drive_t;
// ドライブ文字（'A'..）の下回り。無ければ false
bool filer_drive_lookup(char letter, filer_drive_t *out);
// いまのドライブとフォルダ（"A:/dir"。ドライブが無ければ ""）
void filer_cwd(char *buf, unsigned n);
// いまの状態（遠隔コマンドの FSTATE。画面の試し用、2026-11-03）
void filer_state(char *out, unsigned n);
// 一覧を読み直させる（遠隔コマンドで消す・名前を変える・フォルダを作ったあと。印を立てるだけで、読み直しはアプリ時間に。2026-10-23）
void filer_request_relist(void);
void filer_refresh_drives(
    void); // 仮想ドライブのマウント/アンマウント直後にドライブ一覧を更新（2026-12-06）
void filer_request_redraw(
    void); // 一覧は読み直さず、表示だけ描き直す（コンパクションのあと）
// いま一覧（CD の ISO など）を読んでいる最中か。ZMODEM を始める前に終わるのを待つ（2026-10-29）
bool filer_list_busy(void);

void filer_request_shot(
    const char *
        dir); // シェル（sgsh）の screenshot: 次のアプリ時間に画面の写しを始める（2026-11-01）
bool filer_shot_busy(void);

#endif
