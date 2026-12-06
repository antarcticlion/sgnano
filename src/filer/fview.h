// ファイラーのビュアー（2026-10-05）。PNG（fpng.c）・テキスト（ftext.c）・バイナリダンプ（ftext.c）。
#ifndef SGNANO_FILER_FVIEW_H
#define SGNANO_FILER_FVIEW_H

#include <stdbool.h>

// ---- ビュアーの読み出し元（fio.c、SRAM）: FAT（usbfat）か ISO9660（isofs）----
#include <stdint.h>
#include "input/usbfat.h"
void fsrc_use_iso(bool on);
struct fsvol;
void fsrc_use_fs(
    struct fsvol *v); // exFAT・NTFS のボリューム（NULL で戻す。2026-10-09）
bool fsrc_busy(void);
bool fsrc_stream(const char *path, const usbfat_stream_t *st, uint32_t chunk);
void fsrc_resume(void);
void fsrc_cancel(void);

// ---- PNG（fpng.c、SRAM）----
// 開く（アプリ時間に。ドライブは usbfat_use_msc / usbfat_use_floppy で選んでおく）。だめなら why に理由
bool fpng_open(const char *path, const char **why);
void fpng_abort(void);  // 読み込みを止める（描いた所まではそのまま、残りは黒）
bool fpng_active(void); // 読み込み・FB への書き込みの途中
void fpng_app_time(void); // アプリ時間に毎フレーム: 出来た行を FB へ
void fpng_work(void);     // 開始後に毎フレーム: 解読（中で app_yield を回す）
void fpng_status(char *buf, unsigned n);

// ---- ファイルの読み込み（fload.c、SRAM）: USB -> SRAM のリング -> アプリ時間に PSRAM へ ----
#include <stdint.h>
bool fload_open(const char *path, uint32_t max_bytes, const char **why);
bool fload_open_mem(
    uint8_t *src, uint32_t n,
    const char **
        why); // メモリの中身を（2026-10-24）。src（app_alloc_psram）は預かって返す（2026-11-15）
bool fload_app_time(void (*chunk)(const uint8_t *p, uint32_t n, uint32_t off,
                                  void *user),
                    void *user);
void fload_abort(void);
bool fload_close(void); // 置き場を返す（止まるまで false。呼び続ける）
bool fload_active(void);
bool fload_failed(void);
uint32_t fload_size(void); // 読み込む大きさ（上限で切ったもの）
uint32_t fload_file_size(void);
uint32_t fload_loaded(void);
const uint8_t *fload_data(void); // PSRAM（アプリ時間にだけ読む）

// ---- USB ストレージの IDENTIFY DEVICE（fata.c、フラッシュ。アプリ時間にだけ呼ぶ。2026-10-09）----
bool fata_open(bool optical, unsigned idx, const char *title,
               const char **why); // optical = 光学ドライブ（usbufi の番号）
bool fata_active(void);
bool fata_key(int key);   // 扱ったら true
bool fata_app_time(void); // 閉じ終えたら false

// ---- ADC のステレオ入力 -> ボイス 0（fadc.c、フラッシュ。アプリ時間にだけ呼ぶ。2026-10-09、Shift+F9）----
bool fadc_open(const char **why);
bool fadc_active(void);
bool fadc_key(int key);   // 扱ったら true（q / ESC で閉じる）
bool fadc_app_time(void); // 閉じていたら false
void fadc_close(void);
// ---- テキストエディタ（fedit.c、フラッシュ。アプリ時間にだけ呼ぶ。2026-10-10、ファイラーの E）----
// 書き込み先（ファイラーが選ぶ: FAT は usbfat_write_stream、exFAT・NTFS は fs_write）。size バイトを pull で引き出して書く
typedef bool (*fedit_writer_fn)(const char *path, uint32_t size,
                                uint32_t (*pull)(uint8_t *dst, uint32_t max),
                                void (*done)(bool ok, const char *why));
bool fedit_open(const char *path, const char *name, uint32_t size,
                bool writable, fedit_writer_fn writer, const char **why);
bool fedit_active(void);
bool fedit_key(
    int key); // F10 / ESC で閉じる（変更があれば聞く）。エディタが開いている間はすべてのキーを取る
bool fedit_app_time(void); // 閉じていたら false
void fedit_close(void);    // テスト用アプリへ移るとき（変更は捨てる）

// ---- 時計（fclock.c、フラッシュ。アプリ時間にだけ呼ぶ。2026-10-10、F11）----
// SMF プレイヤー（fsmf.c、2026-10-18）: 一覧で .mid / .smf を Enter。重ねる窓で、開いている間はキーを全部取る
bool fsmf_open(const char *path, const char *name, uint32_t size,
               const char **why);
bool fsmf_active(void);
bool fsmf_key(
    int key); // q / ESC で止めて閉じる、Space で一時停止。終わったら何かキーで閉じる
void fsmf_app_time(void);
bool fsmf_take_dirty(void);
void fsmf_draw(void);
bool fsmf_closed(void); // キーで閉じた: 1 度だけ true
// VGM / VGZ プレイヤー（fvgm.c、2026-11-09、ファームにビルトイン）。一覧で .vgm/.vgz を Enter
bool fvgm_open(const char *path, const char *name, uint32_t size,
               const char **why);
bool fvgm_active(void);
bool fvgm_key(int key);
void fvgm_app_time(void);
bool fvgm_take_dirty(void);
void fvgm_draw(void);
bool fvgm_closed(void);

bool fclock_open(const char **why);
bool fclock_active(void);
bool fclock_key(
    int key); // 扱ったら true（F11 / q / ESC で閉じる、s で NTP をすぐ合わせ直す）
bool fclock_app_time(void); // 閉じていたら false
void fclock_close(void);

// ---- テキストビュアー・バイナリダンプ（ftext.c、フラッシュ。アプリ時間にだけ呼ぶ）----
bool ftext_open(const char *path, const char *name, uint32_t size, bool dump,
                const char **why);
bool ftext_open_mem(
    const char *name, uint8_t *text, uint32_t n,
    const char **
        why); // メモリの文字列を見る（2026-10-24）。text（app_alloc_psram）は預かって返す（2026-11-15）
bool flicense_open(
    const char **
        why); // フォント ROM のライセンスとクレジットをビュアーで（flicense.c、Shift+F7）
bool ftext_active(void);
bool ftext_inputting(
    void); // 検索のパターンを打っている（このときファイラーは F2 / F3 / F6 / F7 / ESC を取らない。IME が使う、2026-11-15）
bool ftext_key(int key);   // 扱ったら true
bool ftext_app_time(void); // 閉じ終えたら false
void ftext_close(void);

#endif
