// PC-9801SX エミュレータ ディスクイメージ層（2026-12-06）。
// FDD（Raw/.img/.hdm/.fdi/.d88/.nfd 読み書き・書き戻し対応）および
// HDD（.hdi/.nhd/.thd/.slh/.vhd/Raw 読み書き・ストリーミング I/O 対応）。
#ifndef SGNANO_PC98EMU_DISK98_H
#define SGNANO_PC98EMU_DISK98_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  DISK98_FMT_UNKNOWN = 0,
  DISK98_FMT_RAW_HDD,
  DISK98_FMT_HDI, // Anex86 PC-98 HDD (.hdi)
  DISK98_FMT_NHD, // T98-Next PC-98 HDD (.nhd)
  DISK98_FMT_THD, // T98 PC-98 HDD (.thd)
  DISK98_FMT_SLH, // SL9821 PC-98 HDD (.slh)
  DISK98_FMT_VHD, // Microsoft Fixed VHD (.vhd)
} disk98_hdd_fmt_t;

typedef struct {
  disk98_hdd_fmt_t fmt;
  uint32_t data_off;
  uint32_t data_size;
  uint16_t sec_size; // 256 or 512
  uint16_t cylinders;
  uint8_t heads;
  uint8_t sectors_per_track;
  uint32_t total_sectors;
  bool read_only;
} disk98_hdd_info_t;

// HDD イメージの先頭 4096B と末尾 512B から形式・ジオメトリを自動判別する
bool disk98_hdd_probe(const uint8_t *head, uint32_t head_len,
                      const uint8_t *tail512, uint32_t file_size,
                      const char *path, disk98_hdd_info_t *out, char *err,
                      uint32_t err_sz);

const char *disk98_hdd_fmt_name(disk98_hdd_fmt_t fmt);

#endif
