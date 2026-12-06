// ファイラーのコピー（2026-10-09）。説明は fcopy.c
#ifndef SGNANO_FILER_FCOPY_H
#define SGNANO_FILER_FCOPY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    FCOPY_DST_FAT,
    FCOPY_DST_FDD,
    FCOPY_DST_FS
}; // FS = exFAT・NTFS（src/fs/。fstype で区別、2026-10-09 に NTFS も）
enum {
    FCOPY_SRC_FAT,
    FCOPY_SRC_FS,
    FCOPY_SRC_ISO
}; // FAT = usbfat（USB ストレージ・フロッピー）、FS = exFAT・NTFS（枠 0）
typedef struct {
    uint8_t kind, idx; // 書き込み先の種類と usbmsc の番号
    uint32_t plba;     // 区画の先頭
    uint8_t
        src_kind; // 読み出し元の種類（読み出し元は呼ぶ前に fsrc_use_* / usbfat_use_* で選んでおく）
    uint8_t fstype; // FCOPY_DST_FS のとき: FSV_EXFAT / FSV_NTFS
    // 元の属性と日時（2026-10-16）: 書き終えたら写しに付ける（一覧の項目のもの。日時は UTC の秒、0 なら付けない）
    uint8_t attr;
    uint32_t mtime, ctime;
} fcopy_dst_t;

// 始める（アプリ時間に）。src = 読み出し元のパス、size = 一覧の大きさ、dpath = 書き込み先のパス（途中のフォルダはあるものに限る）
bool fcopy_start(const char *src, uint32_t size, const fcopy_dst_t *dst,
                 const char *dpath, const char **why);
void fcopy_app_time(void); // アプリ時間に毎フレーム
bool fcopy_active(void);
extern volatile uint32_t
    fcopy_sync_gap_ms; // 切り分け用: 書き込み確定から次のファイルまでの間（2026-11-08）
void fcopy_cancel(void);
void fcopy_status(char *buf, unsigned n);
void fcopy_progress(uint32_t *done,
                    uint32_t *size); // 済んだバイト数と大きさ（2026-10-18）
bool fcopy_result(bool *ok, char *text,
                  unsigned n); // 終わったら1度だけ true（知らせの文を text へ）

#endif
