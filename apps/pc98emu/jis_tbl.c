// JIS X 0208 (94x94) -> Unicode BMP（PC-98 テキスト VRAM 用、2026-12-06）。
// 【2026-12-18】自前の 94x94 の表（17.6KB）をやめ、ファームの sjis_to_ucs（ABI 5.40、cp932 の表）を呼ぶ。
// JIS を Shift_JIS に直してから引く。8,836 字すべてで元の表と同じ値になることをホストで確かめた。
#include <stdint.h>

#include "sgx_api.h"

extern const sgx_api_t *sgx;

uint16_t pc98_jis_to_ucs2(uint8_t vram_lo, uint8_t vram_hi);

uint16_t pc98_jis_to_ucs2(uint8_t vram_lo, uint8_t vram_hi) {
  const uint8_t j1 = (uint8_t)((vram_lo & 0x7Fu) + 0x20u);
  const uint8_t j2 = (uint8_t)(vram_hi & 0x7Fu);
  if ((((j1 < 0x21u) || (j1 > 0x7Eu)) || ((j2 < 0x21u) || (j2 > 0x7Eu)))) {
    return 0x25A1u;
  }
  // JIS X 0208 の区点 -> Shift_JIS の 2 バイト
  const uint8_t s1 =
      (uint8_t)(((j1 + 1u) >> 1) + ((j1 <= 0x5Eu) ? 0x70u : 0xB0u));
  const uint8_t s2 =
      (uint8_t)((j1 & 1u) ? (j2 + ((j2 <= 0x5Fu) ? 0x1Fu : 0x20u))
                          : (j2 + 0x7Eu));
  const uint32_t u = sgx->sjis_to_ucs(s1, s2);
  return (((u != 0u) && (u <= 0xFFFFu)) ? (uint16_t)u : 0x25A1u);
}
