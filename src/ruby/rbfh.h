// Ruby のファイル操作の共通の層（2026-10-16、mruby への差し替え）。開いたファイルの表・中身の置き場・いまのフォルダ。
// 案A（自前の File / Dir / IO、mrb/rbfile_mrb.c）と案B（mruby-io の HAL、mrb/rbio_hal.c）が、同じこの層を使う（比べるため）。
// 中身は開くときに丸ごと読み、閉じるとき（終わるとき）に書き戻す（rbfile.c と同じ考え。SPEC_rubyfile.md）。下回りは rbfs.h、パスは rbpath.h
#ifndef SGNANO_RUBY_RBFH_H
#define SGNANO_RUBY_RBFH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rbfs.h"

#define RBFH_MAX 8u // 同時に開けるファイル
#define RBFH_FILE_MAX (4u * 1024u * 1024u)
#define RBFH_PATH 260u

enum {
    RBFH_RD = 1,
    RBFH_WR = 2,
    RBFH_APPEND = 4,
    RBFH_CREAT = 8,
    RBFH_TRUNC = 16,
    RBFH_EXCL = 32
};

bool rbfh_init(const char *cwd); // 実行の始め（cwd は "A:/dir"）
void rbfh_finish(void); // 実行の終わり: 閉じていないファイルを書き出して返す
void rbfh_finish_slot(int slot_id); // 指定スロットのファイルを書き出して返す
void rbfh_abandon_slot(
    int slot_id); // SIGKILL 等の強制回収: 書き出しをせずハンドルとメモリだけ返す（2026-11-26）
const char *rbfh_cwd(void);
rbfs_err_t rbfh_chdir(const char *path);
bool rbfh_resolve(
    const char *in,
    char *abs); // いまのフォルダから絶対パスへ（abs は RBFH_PATH バイト）

int rbfh_open(const char *path, int flags,
              rbfs_err_t *err); // ハンドル（0..RBFH_MAX-1）か -1
rbfs_err_t rbfh_close(int h);   // 書き戻してから返す（失敗しても返す）
bool rbfh_valid(int h);
bool rbfh_readable(int h);
bool rbfh_writable(int h);
int32_t rbfh_read(int h, void *dst,
                  uint32_t n); // 読んだ数（0 = 終わり）、負は -rbfs_err_t
int32_t rbfh_write(int h, const void *src,
                   uint32_t n); // 書いた数、負は -rbfs_err_t
int64_t rbfh_seek(
    int h, int64_t off,
    int whence); // 新しい位置、負は -rbfs_err_t（whence: 0 先頭 / 1 いま / 2 終わり）
uint32_t rbfh_tell(int h);
uint32_t rbfh_size(int h);
rbfs_err_t rbfh_flush(int h);
const char *rbfh_path(int h);
const uint8_t *
rbfh_data(int h); // 中身（gets などで先を見るため。rbfh_size バイト）

// パスを解いてから下回りへ
rbfs_err_t rbfh_stat(const char *path, bool *is_dir, uint32_t *size);
rbfs_err_t rbfh_stat_ex(const char *path,
                        rbfs_st_t *st); // 属性と日時も（2026-10-16）
rbfs_err_t rbfh_set_attr(
    const char *path,
    uint8_t attr); // 属性を変える（usbfat.h の USBFAT_ATTR_CHANGE の印）
rbfs_err_t rbfh_delete(
    const char *path,
    bool
        want_dir); // want_dir = Dir.rmdir（ファイルなら ENOTDIR）、false = ファイルだけ（フォルダなら EISDIR）
rbfs_err_t rbfh_mkdir(const char *path);
rbfs_err_t rbfh_rename(const char *from, const char *to);
rbfs_err_t rbfh_list(const char *path, rbfs_entry_fn fn, void *user);

// 大きな置き場（中身・状態）。本体は PSRAM（rbcore_mrb.c）、ホスト試験は malloc
void *rb_big_alloc(size_t n);
void rb_big_free(void *p);

#endif
