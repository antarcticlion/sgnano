// Shift_JIS（cp932）-> Unicode（2026-10-05）。表は sjis_tbl.c（scripts/gen_sjis.py で生成、フラッシュ）
#ifndef SGNANO_FILER_SJIS_H
#define SGNANO_FILER_SJIS_H
#include <stdbool.h>
#include <stdint.h>

#define SJIS_LEADS 60u   // 0x81-0x9F, 0xE0-0xFC
#define SJIS_TRAILS 189u // 0x40-0xFC
extern const uint16_t sjis_tbl[SJIS_LEADS * SJIS_TRAILS];

static inline bool sjis_lead(uint8_t b) {
    return ((((b >= 0x81) && (b <= 0x9F)) || ((b >= 0xE0) && (b <= 0xFC))));
}
// 2バイト文字 -> Unicode（読めなければ 0）。表はフラッシュなので、アプリ時間にだけ呼ぶ
static inline uint32_t sjis_to_ucs(uint8_t lead, uint8_t trail) {
    if ((((!sjis_lead(lead)) || (trail < 0x40)) || (trail > 0xFC)))
        return 0;
    const unsigned li =
        (((lead <= 0x9F) ? (lead - 0x81u) : ((lead - 0xE0u) + 31u)));
    return sjis_tbl[((li * SJIS_TRAILS) + (trail - 0x40u))];
}
#endif
