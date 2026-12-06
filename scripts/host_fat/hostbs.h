// ホスト試験: 機器の 1 セクタの大きさ（2026-10-17）。環境変数 SGNANO_HOST_BS（既定 512）。2048 なら MO と同じ形
// （読み書きは src/input/msc512.c が 512 単位から直す。イメージのファイルは機器のセクタの単位で読み書きする）
#pragma once
#include <stdint.h>
#include <stdlib.h>
static inline uint32_t host_bs(void) {
    static uint32_t bs;
    if (!bs) { const char *s = getenv("SGNANO_HOST_BS"); bs = s ? (uint32_t)strtoul(s, NULL, 0) : 512u; }
    return bs;
}
uint32_t tuh_msc_get_block_size(uint8_t daddr, uint8_t lun) { (void)daddr; (void)lun; return host_bs(); }
