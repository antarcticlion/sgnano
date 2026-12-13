// 仮想ドライブ（FDD / CD-ROM イメージのマウント管理、2026-12-06）。
// - FDD イメージ（Raw / FDI / NFD / D88 / DIM 等）: PSRAM に展開し、
//   usbfat（USBFAT_VIMG_BASE + slot）経由で FAT12/16/32
//   ドライブとして利用可能。 Raw / FDI
//   は書き込み・アンマウント時の書き戻しに対応。D88/NFD/DIM は RO。
// - CD-ROM イメージ（ISO / Raw BIN / CUE）:
// 元ファイルのエクステント表を保持し、
//   isofs（isofs_use_vimg(slot)）経由で ISO9660/Joliet ドライブとして利用可能。
// - I/O 完了処理はすべてアプリ時間（vimg_app_time）で行い、
//   本体コードはフラッシュ配置。
#ifndef SGNANO_STORAGE_VIMG_H
#define SGNANO_STORAGE_VIMG_H

#include "storage/vimg_fmt.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VIMG_MAX 4u
#define VIMG_FDD_MAX_BYTES (3u * 1024u * 1024u)

typedef struct {
  bool active;
  bool is_cd;
  bool read_only;
  bool dirty;
  vimg_fmt_t fmt;
  uint32_t blocks;     // FDD: 512B セクタ数、CD: 2048B セクタ数
  uint16_t block_size; // FDD: 512、CD: 2048
  char img_path[260];  // マウント元ファイル（絶対パス）
  char backing[260];   // .cue の実体ファイル（通常は path と同じ）
  char parent_letter;  // 元ファイルがあるドライブ文字
} vimg_status_t;

// イメージファイルをマウントし、割り当てたスロット番号（0..VIMG_MAX-1）を返す。
// 失敗時は -1 を返し err に理由を書く。
int vimg_mount(const char *abs_path, unsigned disk_idx, char *err,
               size_t err_cap);

// 指定スロットをアンマウント（dirty な FDD は元ファイルへ書き戻す）
bool vimg_umount(unsigned slot, char *err, size_t err_cap);

// 全スロットをアンマウント
void vimg_umount_all(void);

// 親ドライブ（または物理 USB 機器）が外れたときに依存スロットを解放
void vimg_on_drive_gone(char parent_letter);

// スロットの状態取得（active でなければ false）
bool vimg_get(unsigned slot, vimg_status_t *out);

// usbfat から呼ばれる仮想 FDD のブロック I/O（512B 単位）
typedef void (*vimg_done_fn)(bool ok);
bool vimg_fat_ready(unsigned slot);
bool vimg_fat_io(unsigned slot, bool write, uint32_t lba, uint32_t n,
                 uint8_t *p, vimg_done_fn done);

// isofs から呼ばれる仮想 CD-ROM のブロック I/O（2048B 単位）
bool vimg_cd_ready(unsigned slot);
bool vimg_cd_io(unsigned slot, uint32_t lba, uint32_t n, uint8_t *dst,
                vimg_done_fn done);

// アプリ時間に毎フレーム呼ぶ（sysdisk_app_time と同じ位置）
void vimg_app_time(void);
bool vimg_busy(void);

#endif
