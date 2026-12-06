// ファイラーのまとめてのコピー・移動（2026-10-18）。説明は fjob.c
#ifndef SGNANO_FILER_FJOB_H
#define SGNANO_FILER_FJOB_H

#include <stdbool.h>
#include <stdint.h>
#include "input/usbfat.h"
#include "filer/ftree.h"

// 読み出し元（ファイラーのいまのドライブ。ファイラーが口を渡す）
typedef struct {
    char letter;  // 読み出し元のドライブ文字（表示用）
    uint8_t kind; // FCOPY_SRC_FAT / FCOPY_SRC_FS / FCOPY_SRC_ISO（fcopy.h）
    void (*select)(
        void); // 読み出し元を選ぶ（usbfat の向き先・fsrc の ISO / fs）
    bool (*list)(const char *path, usbfat_list_t *out,
                 usbfat_write_done_fn done); // 一覧を読み始める（選んでから）
    bool (*del)(
        const char *path,
        usbfat_write_done_fn done); // 消す（移動のとき。NULL = 消せない）
} fjob_src_t;

typedef struct {
    const char *name;
    uint32_t size;
    uint8_t attr;
    uint32_t mtime, ctime;
} fjob_item_t;

// 始める（アプリ時間に）。move = 移動、src_dir = 読み出し元のフォルダ（"" = ルート）、items[0..n-1] = 選んだ項目（名前は写す）、
// dst = 行き先のドライブ、dst_dir = 行き先のフォルダ、same_drive = 読み出し元と行き先が同じドライブ。断ったら false と理由
bool fjob_start(bool move, const fjob_src_t *src, const char *src_dir,
                const fjob_item_t *items, unsigned n, const ftree_drive_t *dst,
                const char *dst_dir, bool same_drive, const char **why);
bool fjob_active(
    void); // 窓が出ている（終わって「終了しました」を出している間も）
bool fjob_copying(void); // まだコピー/移動の処理中（終了ダイアログは含めない）
bool fjob_key(int key);
void fjob_app_time(void);
bool fjob_take_dirty(void);
void fjob_draw(void);
bool fjob_closed(
    void); // キーで閉じた: 1 度だけ true（ファイラーは一覧を読み直す）

#endif
