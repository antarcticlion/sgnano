// 仮想ドライブ用の FDD / CD-ROM ディスクイメージ形式パーサ（2026-12-06）。
// 外部依存は標準 C11 ヘッダのみ（ホスト試験 scripts/test_vimg_fmt.py と共有）。
//
// 対応する FDD イメージ（FAT12 / FAT16 / FAT32、512 / 1024 / 2048 B/セクタ）:
//   - ベタ（Raw）: .img .ima .flp .vfd .hdm .xdf .2hd .dup
//   - Anex86:      .fdi（ヘッダ 4096B 等 + ベタデータ）
//   - T98-Next:    .nfd（R0 / R1 形式）
//   - D88 系:      .d88 .d77 .d68 .d98 .1dd .2d（PC-88/98・FM-7・X1・X68000）
//   - X68000 DIM:  .dim（DIFC HEADER、2HD/2HS/2HC/2HDE/2HQ）
//   - Human68k 2HD（X68000 .xdf / .dim）の独自 BPB を標準 FAT12 BPB
//   へ仮想補正可
//
// 対応する CD-ROM イメージ（ISO9660 / Joliet）:
//   - .iso（2048 B/セクタ）
//   - .bin / .img（Raw 2352 B/セクタ Mode1・Mode2 XA Form1、2336 B/セクタ
//   Mode2）
//   - .cue（FILE "..." BINARY + TRACK 01 MODE* を解析して実体ファイル名を返す）
#ifndef SGNANO_STORAGE_VIMG_FMT_H
#define SGNANO_STORAGE_VIMG_FMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  VIMG_FMT_UNKNOWN = 0,
  VIMG_FMT_RAW_FDD,
  VIMG_FMT_FDI,
  VIMG_FMT_NFD_R0,
  VIMG_FMT_NFD_R1,
  VIMG_FMT_D88,
  VIMG_FMT_DIM,
  VIMG_FMT_ISO_2048,
  VIMG_FMT_BIN_2352_M1,
  VIMG_FMT_BIN_2352_M2,
  VIMG_FMT_BIN_2336_M2,
  VIMG_FMT_CUE
} vimg_fmt_t;

typedef struct {
  vimg_fmt_t fmt;
  bool is_cd;
  bool read_only;      // フォーマット仕様またはヘッダ上のライトプロテクト
  uint32_t data_off;   // ベタ/FDI の元ファイル内データ開始オフセット
  uint32_t data_size;  // 展開後の総バイト数（512 の倍数）
  uint32_t sectors512; // 展開後の 512B 換算セクタ数
  uint16_t sec_size;   // 論理セクタ長（512 / 1024 / 2048）
  uint16_t cyls;
  uint8_t heads;
  uint8_t spt;
  uint16_t cd_stride;  // CD: 2048 / 2336 / 2352
  uint16_t cd_off;     // CD: 0 / 16 / 24
  uint32_t cd_sectors; // CD: 2048B 論理セクタ数
  char label[20];      // D88 ディスク名など（任意）
} vimg_info_t;

// 拡張子から「マウント可能なイメージファイルか」を判定（大文字小文字無視）
bool vimg_is_image_ext(const char *name);
bool vimg_is_cd_ext(const char *name);

// フォーマット名（短い表示用: "RAW", "FDI", "NFD", "D88", "DIM", "ISO", "BIN",
// "CUE"）
const char *vimg_fmt_name(vimg_fmt_t fmt);

// FDD イメージ（元ファイル全体 src[src_len]）のヘッダ解析
// disk_idx: マルチディスク D88 のディスク番号（通常 0）
bool vimg_fdd_probe(const uint8_t *src, uint32_t src_len, const char *name,
                    unsigned disk_idx, vimg_info_t *out, char *err,
                    size_t err_cap);

// FDD イメージをリニア 512B 空間へ展開（dst は out->data_size バイト以上）
// Human68k の独自 BPB を検出した場合は dst の先頭セクタに標準 FAT12 BPB
// を補完する
bool vimg_fdd_unpack(const uint8_t *src, uint32_t src_len,
                     const vimg_info_t *info, unsigned disk_idx, uint8_t *dst,
                     uint32_t dst_cap, char *err, size_t err_cap);

// CD-ROM イメージの判定（先頭〜LBA16 付近の最大 40KB を渡す、または 2048/2352
// の PVD 検査） file_size: 実体イメージファイルのバイト数 probe_buf /
// probe_len: ファイル先頭からのデータ（最低 38KB 推奨、2048B なら 34KB）
bool vimg_cd_probe(const uint8_t *probe_buf, uint32_t probe_len,
                   uint32_t file_size, vimg_info_t *out, char *err,
                   size_t err_cap);

// .cue テキストを解析し、最初のデータトラックの実体ファイル名と形式を返す
bool vimg_cue_parse(const char *cue_text, uint32_t cue_len, char *bin_name,
                    size_t bin_cap, uint16_t *stride, uint16_t *off,
                    vimg_fmt_t *fmt);

#endif
