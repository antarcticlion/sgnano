// ISO9660（CD/DVD のファイルシステム）の解析。
//
// FAT と同じく「セクタを1つ読む手段」だけを差し替えられるようにしてあるので、
// 光学ドライブ（ATAPI/BOT）でも、将来ほかの経路でも使える。
//
// Joliet 拡張（補助ボリューム記述子に UCS-2 の名前を置く）にも対応する。
// **Joliet の名前は UTF-16BE** で、フォント ROM が Unicode 索引・テキストプレーンが
// UCS-16/32 なので、変換表なしでそのまま渡せる（FAT の長いファイル名と同じ利点）。
#ifndef SGNANO_INPUT_USBISO_H
#define SGNANO_INPUT_USBISO_H

#include <stdbool.h>
#include <stdint.h>

// 解析を始める。`reader` は「その LBA を1つ読んで、終わったら
// `usbiso_sector_ready()` を呼ぶ」関数。`block_size` はふつう 2048。
void usbiso_open(bool (*reader)(uint32_t lba), uint32_t block_size);
// 1セクタ読めたときに読み出し元から呼ぶ
bool usbiso_sector_ready(const uint8_t *data, bool ok);

#endif
