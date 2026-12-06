// CRC-32 / CRC-64（2026-11-17）。LZMA SDK の 7zCrc.c・XzCrc64.c の代わり: あちらは起動のとき表を作って静的な変数（SRAM）に
// 12KB + 24KB 置くので、表をフラッシュの定数にした 1 バイトずつの版を同じ名前で出す（速さは 1/3 ほどだが、圧縮の手間に比べ小さい）。
// g_CrcTable は XzDec.c が CRC_UPDATE_BYTE で直に引くので、その名前で出す（見出しは const の無い宣言だが、書き換える所は無い）
#include <stddef.h>
#include <stdint.h>
#include "arc.h"
extern const uint32_t g_CrcTable
    [256]; // 表は arc_crc_tab.inc（7zCrc.h の g_CrcTable[] と同じ並び）
#include "arc_crc_tab.inc"

void CrcGenerateTable(void) {
}
uint32_t CrcUpdate(uint32_t crc, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    while ((size--))
        crc = ((g_CrcTable[((crc ^ (*(p++))) & 0xFFu)] ^ (crc >> 8)));
    return crc;
}
uint32_t CrcCalc(const void *data, size_t size) {
    return ((CrcUpdate(0xFFFFFFFFu, data, size) ^ 0xFFFFFFFFu));
}
void Crc64GenerateTable(void) {
}
uint64_t Crc64Update(uint64_t crc, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    while ((size--))
        crc = ((crc64_tab[((crc ^ (*(p++))) & 0xFFu)] ^ (crc >> 8)));
    return crc;
}
uint32_t arc_crc32(uint32_t crc, const void *p, size_t n) {
    return ((CrcUpdate((crc ^ 0xFFFFFFFFu), p, n) ^ 0xFFFFFFFFu));
}
