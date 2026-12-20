// Ruby のファイル操作の下回り（2026-10-11、SPEC_rubyfile.md）。ファイラーのドライブ（FAT・exFAT・NTFS・ISO9660）を、
// 同期で（終わるまで app_yield を回して）読み書きする。Ruby の実行の中（開始後の長い仕事、モード1）からだけ呼ぶ。パスは rbpath.h の絶対パス
#ifndef SGNANO_RUBY_RBFS_H
#define SGNANO_RUBY_RBFS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RBFS_OK = 0,
    RBFS_ENOENT,    // 無い
    RBFS_EEXIST,    // もうある
    RBFS_EACCES,    // 書けない・読み取り専用
    RBFS_ENOTEMPTY, // フォルダが空でない
    RBFS_ENOTDIR,   // フォルダでない
    RBFS_EISDIR,    // フォルダだ
    RBFS_EROFS,     // 読み出し専用のドライブ
    RBFS_ENOSPC,    // 空きが無い
    RBFS_EIO,       // 読み書きの失敗
    RBFS_ENOTSUP,   // 下回りに無い操作
    RBFS_EINVAL,    // パスがおかしい
    RBFS_ENOMEM,    // PSRAM が足りない
    RBFS_ENODEV,    // ドライブが無い・媒体が無い
} rbfs_err_t;

const char *rbfs_strerror(rbfs_err_t e);
const char *
rbfs_last_why(void); // 直前の失敗の下回りの理由（画面に出す。NULL = 無い）

rbfs_err_t rbfs_stat(const char *abs, bool *is_dir, uint32_t *size);
// 属性（usbfat.h の USBFAT_ATTR_*）と日時（1970 年からの UTC の秒、0 = 分からない）も（2026-10-16）
typedef struct {
    bool is_dir;
    uint8_t attr;
    uint32_t size, mtime, ctime, atime;
} rbfs_st_t;
rbfs_err_t rbfs_stat_ex(const char *abs, rbfs_st_t *st);
rbfs_err_t rbfs_set_attr(const char *abs, uint8_t attr);
rbfs_err_t rbfs_set_meta(
    const char *abs, uint8_t attr, uint32_t mtime, uint32_t ctime,
    uint32_t
        atime); // 0xFF・0 はそのまま                            // USBFAT_ATTR_CHANGE の印をそのとおりに
rbfs_err_t
rbfs_read(const char *abs, uint8_t *buf, uint32_t size,
          uint32_t *got); // buf は PSRAM でよい。size は rbfs_stat の大きさ
rbfs_err_t rbfs_write(const char *abs, const uint8_t *buf,
                      uint32_t len); // 作る・置き換える
// 流し書き（2026-10-24、ZMODEM で 4MB を越えるファイルを受け取るため）: 始めてすぐ戻る。中身は pull(dst, max) で少しずつ引き取る
// （0 = まだ無い。USB の処理の中から呼ばれる）。終わりは rbfs_write_stream_end で待つ。途中でやめるなら rbfs_write_stream_cancel
rbfs_err_t rbfs_write_stream_begin(const char *abs, uint32_t size,
                                   uint32_t (*pull)(uint8_t *dst,
                                                    uint32_t max));
bool rbfs_write_stream_failed(
    void); // 終わる前に失敗した（書けない・空きが無い など）
bool rbfs_write_stream_done(
    void); // 下回りが終わった（成功でも失敗でも）。end を呼ぶ前に、待たずに見る（2026-11-13）
rbfs_err_t rbfs_write_stream_end(void);
void rbfs_write_stream_cancel(void);
void rbfs_write_stream_request_cancel(
    void); // 鍵を取らずに止める頼み（end の待ちで見る。2026-11-09）
rbfs_err_t rbfs_delete(const char *abs); // ファイル・空のフォルダ
rbfs_err_t rbfs_mkdir(const char *abs);
rbfs_err_t rbfs_rename(const char *abs_old, const char *abs_new);
typedef void (*rbfs_entry_fn)(const char *name, unsigned name_len, bool is_dir,
                              uint32_t size, void *user);
rbfs_err_t rbfs_list(const char *abs, rbfs_entry_fn fn, void *user);
typedef struct {
    const char *name;
    unsigned name_len;
    bool is_dir;
    uint32_t size, mtime, ctime, atime;
    uint8_t attr;
} rbfs_entry_t;
typedef void (*rbfs_entry_ex_fn)(const rbfs_entry_t *ent, void *user);
rbfs_err_t rbfs_list_ex(const char *abs, rbfs_entry_ex_fn fn, void *user,
                        bool *truncated);
bool rbfs_writable(const char *abs);
// ドライブの総容量・空き容量・FS 名（2026-12-14、SGX ABI 5.44 drive_stat 用）
typedef struct {
    char letter;
    uint8_t type;
    bool ready;
    bool writable;
    uint64_t total_bytes;
    uint64_t free_bytes;
    char fs_name[12];
    char label[40];
} rbfs_drive_stat_t;
rbfs_err_t rbfs_drive_stat(char letter, rbfs_drive_stat_t *out);
// 好きな位置から読む（2026-10-24、Doom の WAD のため）。開くとき鎖を 1 度たどって置き場の一覧を作り、読むときはそこから直に読む
// （SRAM の受け場 16KB で区切り、最後に読んだ所は覚えておく）。いまは FAT（USB ストレージ・フロッピー・S:）だけ。どのタスクからでも
#include "input/usbfat.h"
#define RBFS_RA_EXTENTS 512u
#define RBFS_RA_CHUNK 16384u
typedef struct {
    char letter;
    uint8_t msc;
    bool floppy, open,
        psram; // psram: 受け場を PSRAM に取る（IME の辞書など、SRAM を残したい読み出し。2026-11-03）
    bool
        chunk_psram; // 実際に PSRAM から取った（psram=false でも SRAM 不足で逃げることがある。2026-11-09）
    uint32_t size;
    unsigned n;
    usbfat_extent_t ext[RBFS_RA_EXTENTS];
    uint8_t *chunk; // SRAM または PSRAM（chunk_psram で決まる）
    uint32_t chunk_lba, chunk_secs;
} rbfs_ra_t;
rbfs_err_t rbfs_ra_open(const char *abs, rbfs_ra_t *h);
// 受け場（16KB）を PSRAM に取る。FB を表示している間もアプリ時間にだけ読み書きする（IME の辞書用、2026-11-03）
rbfs_err_t rbfs_ra_open_psram(const char *abs, rbfs_ra_t *h);
rbfs_err_t
rbfs_ra_read(rbfs_ra_t *h, uint32_t off, uint8_t *dst,
             uint32_t len); // dst はどこでもよい（PSRAM も）。足りなければ EIO
// その場で書き換える（2026-11-06、SGX のブロックストア）。off・len は 512 の倍数。大きさ・置き場・日時は変えない。S: は EROFS
rbfs_err_t rbfs_ra_write(rbfs_ra_t *h, uint32_t off, const uint8_t *src,
                         uint32_t len);
void rbfs_ra_close(rbfs_ra_t *h);
// S: のファイルの一部だけを、その場で書き換える（2026-12-12、IME の学習）。
// off・len は 512 の倍数で、1 クラスタ（4KB）の中。大きさ・置き場・日時は変え
// ない。1 -> 0 だけの書き換えなら、フラッシュは消さずに書かれる。書き込みは
// アプリ時間に進むので、終わるまで待つ
rbfs_err_t rbfs_sys_write_at(const char *abs, uint32_t off, uint8_t *src,
                             uint32_t len);
void rbfs_ra_release(
    rbfs_ra_t *
        h); // 受け場を一時返す（次に読むとき取り直す。書く前に SRAM を空けるため）
// exFAT・NTFS はファイラーのアプリ時間の fs_poll() が進める（Ruby の実行中も回っている）
// exFAT・NTFS のキャッシュ（2MB）を、読み書きが終わるのを待ってから返す（プログラムを始めるとき。2026-12-18）
void rbfs_cache_release_wait(void);
void rbfs_lock_init(
    void); // 起動のとき 1 回（usb_lock_init のあと）。操作を 1 度に 1 つにする鍵（2026-11-07）
void rbfs_finish(
    void); // 実行の終わり: 残った操作を待ち、Ruby が開いた exFAT・NTFS のボリュームを閉じる

// ---- rbfsio.c（SRAM）: 下回りの受け手 ----
typedef struct {
    volatile bool done, ok, overflow;
    const char *why;
    void *buf;
    uint32_t cap, got, size;
} rbfs_io_t;
extern volatile rbfs_io_t rbfs_io;
void rbfs_io_done(bool ok, const char *why);
void rbfs_io_start(uint32_t size);
int rbfs_io_data(const uint8_t *p, uint32_t n);
void rbfs_io_end(bool ok);
uint32_t rbfs_io_pull(uint8_t *dst, uint32_t max);

#endif
