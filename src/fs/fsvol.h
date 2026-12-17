// exFAT・NTFS のボリューム（2026-10-09）。FAT12/16/32 は usbfat.c、ISO9660 は isofs.c のまま。
//
// 作りの決まり:
// - **ボリュームは塊（fsvol_t）で持ち、2 つまで同時に開ける**（将来のコピーのため。グローバルな状態を持たない）
// - 解析はすべて**アプリ時間**（fs_poll、フラッシュ）。USB の完了は印を付けるだけ（SRAM、fsio.c）。
//   管理データ（ディレクトリ・MFT・FAT）は PSRAM のブロックのキャッシュ（4KB 単位）から読む。キャッシュに無ければ読み出しを頼み、
//   その操作は次の fs_poll でやり直す（各操作は「どこまで進んだか」を覚えていて、やり直しても同じ結果になる作り）
// - ファイルの中身はキャッシュを通さず、エクステント（連続した LBA の並び）を求めてから 16KB ずつ SRAM の受け場へ読み、受け手へ渡す
// - 一覧・ストリームの口は usbfat と同じ形（usbfat_list_t・usbfat_stream_t）。受け手のコールバックはアプリ時間に呼ばれる
// - 書き込みは exFAT だけ（2026-10-09: 新しく作る・中身を置き換える・消す。fs_write / fs_delete）。NTFS は読み出し専用。
//   【追記 2026-10-09】NTFS も書ける（ntfs_w.inc）。【追記 2026-10-11】フォルダの作成・名前の変更も（fs_mkdir / fs_rename。exFAT・NTFS とも）
//   READ(10) / WRITE(10) なので 2TB を超える位置は扱わない
#ifndef SGNANO_FS_FSVOL_H
#define SGNANO_FS_FSVOL_H

#include <stdbool.h>
#include <stdint.h>
#include "input/usbfat.h"

#define FSVOL_MAX 2u

enum { FSV_NONE, FSV_EXFAT, FSV_NTFS };

typedef struct fsvol fsvol_t;

// 起動時に 1 枠分のボリューム構造体（約 2KB）を SRAM の上の端へ予約する（テキスト面より上に置き、分断を防ぐ。2026-11-24）
void fs_reserve(void);

// 開く（非同期。fs_poll が進める）。msc = usbmsc の番号、part_lba = 区画の先頭、type = FSV_EXFAT / FSV_NTFS
fsvol_t *fs_open(unsigned slot, unsigned msc, uint32_t part_lba, int type);
void fs_close(fsvol_t *v);
void fs_cache_release(
    void); // exFAT・NTFS の 2MB キャッシュを返す（開いているボリュームが無いとき。2026-11-09）
fsvol_t *fs_vol(unsigned slot); // 開いていなければ NULL
bool fs_vol_open(const fsvol_t *v);
bool fs_vol_is(
    const fsvol_t *v, unsigned msc,
    uint32_t
        part_lba); // v はその機器・区画のボリュームか（2026-10-24）   // v がまだ開いているボリュームか（閉じたあとの控えを使わないため、2026-10-23）
bool fs_ready(const fsvol_t *v);        // 開き終えた
const char *fs_error(const fsvol_t *v); // 開けなかった理由（NULL = まだ・成功）
bool fs_busy(const fsvol_t *v);         // 一覧・ストリームの途中
bool fs_writing(
    const fsvol_t *v); // 書く・消す・名前を変える・属性の途中（2026-11-01）
const char *fs_label(const fsvol_t *v);

// 一覧（"" でルート）。done はアプリ時間に呼ばれる
bool fs_list(fsvol_t *v, const char *path, usbfat_list_t *out,
             usbfat_write_done_fn done);
// ストリーム読み出し。コールバックはアプリ時間に呼ばれる（data の戻り値は usbfat と同じ: 0 打ち切り / 1 続ける / 2 止める）
bool fs_stream(fsvol_t *v, const char *path, const usbfat_stream_t *s);
void fs_stream_resume(fsvol_t *v);
void fs_stream_cancel(fsvol_t *v);
// 置き場の一覧（2026-10-24）: ファイルのエクステント（機器の LBA、512 B 単位）を ext へ。読むのは usbfat_raw_read（その機器を usbfat_use_msc で選ぶ）
bool fs_extents(fsvol_t *v, const char *path, usbfat_extents_t *res,
                usbfat_extent_t *ext, unsigned max, usbfat_write_done_fn done);

// ---- 書き込み（exFAT、2026-10-09）----
// 書き込めるボリュームか（exFAT で、開き終えていて、ビットマップと大文字表が見つかった）
bool fs_writable(const fsvol_t *v);
// 流し書きの出し元。書き手がデータを要るときアプリ時間に呼ぶ: dst へ最大 max バイト写し、写した数を返す
// （0 = まだ無い。次の fs_poll でまた呼ぶ）。合わせて size バイトを出すこと
typedef uint32_t (*fs_pull_fn)(uint8_t *dst, uint32_t max);
// ファイルを書く。同じ名前のファイルがあれば中身を置き換える（新しいクラスタに書いてから項目を書き換え、古いクラスタを返す）。
// 無ければ新しく作る（途中のフォルダはあるものに限る）。size = 0 で空のファイル（pull は NULL でよい）。done はアプリ時間に呼ばれる
bool fs_write(fsvol_t *v, const char *path, uint64_t size, fs_pull_fn pull,
              usbfat_write_done_fn done);
// 消す。フォルダは中が空のときだけ
bool fs_delete(fsvol_t *v, const char *path, usbfat_write_done_fn done);
// フォルダを作る（exFAT・NTFS、2026-10-11）。同じ名前があれば失敗（"already exists"）。途中のフォルダはあるものに限る
bool fs_mkdir(fsvol_t *v, const char *path, usbfat_write_done_fn done);
// 名前を変える（exFAT・NTFS、2026-10-11。同じフォルダの中だけ: new_name は名前だけ）。ファイルもフォルダも。
// 新しい名前の項目を書いてから古い項目を消す（途中で止まっても見えなくならない）。大文字小文字だけの変更もできる
bool fs_rename(fsvol_t *v, const char *path, const char *new_name,
               usbfat_write_done_fn done);
// 属性を変える（exFAT・NTFS、2026-10-16）。attr の USBFAT_ATTR_CHANGE の印をそのとおりにする。ファイルもフォルダも。
// 読み出し専用の印の付いたものは、書く（置き換え）・消す・名前の変更を断る（"the file is read-only"）
bool fs_set_attr(fsvol_t *v, const char *path, uint8_t attr,
                 usbfat_write_done_fn done);
// 属性と日時を変える（2026-10-16、コピーで元の属性と日時を残すため）。attr = USBFAT_ATTR_KEEP ならそのまま、日時（UTC の秒）は 0 ならそのまま
bool fs_set_meta(fsvol_t *v, const char *path, uint8_t attr, uint32_t mtime,
                 uint32_t ctime, uint32_t atime, usbfat_write_done_fn done);
// 空き容量を数える（2026-10-18。exFAT は割り当てのビットマップ、NTFS は $Bitmap の 0 のビット）。done はアプリ時間に呼ばれる。
// バイト数は fs_free_result
bool fs_free(fsvol_t *v, usbfat_write_done_fn done);
uint64_t fs_free_result(const fsvol_t *v);
uint64_t fs_total_bytes(const fsvol_t *v);
// 書いている途中で打ち切る（done(false, "cancelled")）。データを書いている間なら、ディスクは元のまま（どこからも指されていない）
void fs_cancel(fsvol_t *v);

// アプリ時間に毎フレーム: 届いた読み出しを片付け、開く・一覧・ストリームを進める（残り時間を見ながら）
void fs_poll(void);
// PSRAM に取っているバイト数（キャッシュ・エクステント・MFT の並び）。CD の先読みが「4MiB 残す」から引く
unsigned long fs_psram_bytes(void);

#endif
