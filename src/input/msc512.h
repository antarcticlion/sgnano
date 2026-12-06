// USB ストレージを、いつも 1 セクタ 512 バイトの機器として読み書きする口（2026-10-17、MO のため）。
// MO（640MB）など 1 セクタ 2048 バイトの機器（1024・4096 も）では、512 単位の LBA と数を機器のセクタへ直す。
// 機器のセクタにそろった部分はまとめてそのまま、端の半端だけは 1 セクタの受け場に読み、書くときは書き直す（読んで・変えて・書く）。
// 512 バイトの機器は tuh_msc_read10 / write10 をそのまま呼ぶ（今までと同じ）。
// 半端を扱う間は「塞がっている」（false を返す。呼び手は今までの「TinyUSB が塞がっていた」と同じく、あとで出し直す）。
// 【2026-10-23】呼び手の置き場が PSRAM なら、512 バイトの機器でも受け場（SRAM、MSC512_BOUNCE）を通して区切って読み書きする
// （PSRAM を USB の受け場にしない）。その間も「塞がっている」。
// 完了の受け口は TinyUSB と同じ形で、user_arg は呼び手が渡した arg（csw は最後に出したコマンドのもの）
#ifndef SGNANO_INPUT_MSC512_H
#define SGNANO_INPUT_MSC512_H

#include <stdbool.h>
#include <stdint.h>
#include "tusb.h"

#define MSC512_MAX_BLOCK 2048u // 扱える機器のセクタの大きさの上限
#define MSC512_BOUNCE                                                          \
    (4u *                                                                      \
     1024u) // 受け場（SRAM）。MSC512_MAX_BLOCK の倍数。呼び手の置き場が PSRAM のときはこれずつ区切る（2026-10-23。fs・usbfat・Ruby・ファイラーは自分の SRAM の受け場を通すので、ここを通るのは残りの呼び手だけ。16KB だと SRAM のアリーナが足りず NTFS のストリーム 32KB が取れなかった）

void msc512_reserve(
    void); // 4KB の受け場を起動時に先に取る（2026-11-09: 一覧・fs の後に取ろうとして SRAM が細かくなり失敗した）
bool msc512_read(uint8_t daddr, uint8_t lun, void *buf, uint32_t lba,
                 uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t arg);
void msc512_release(void);
bool msc512_write(uint8_t daddr, uint8_t lun, const void *buf, uint32_t lba,
                  uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t arg);
bool msc512_sync(uint8_t daddr, uint8_t lun, tuh_msc_complete_cb_t cb,
                 uintptr_t arg); // SYNCHRONIZE CACHE(10)
// 機器の 1 セクタが 512 バイトの何倍か（1 = 512 バイト。扱えない大きさなら 0）
unsigned msc512_factor(uint32_t block_size);
bool msc512_busy(void);
void msc512_debug(uint8_t *daddr, uint32_t *lba,
                  uint32_t *left); // 切り分け用: 詰まっている転送
void msc512_abort(void); // 時間切れで取り下げたあと、塞がりの印を下ろす

#endif
