// ISO9660（CD / DVD のデータのトラック）のファイラーのための口（2026-10-05）。usbfat と同じ形:
//   isofs_list(path, out, done)   フォルダの一覧（"" でルート）。表と名前の置き場は usbfat_list_t
//   isofs_stream(path, s)         ファイルを読んだ分ずつ受け手へ（0 打ち切り / 1 続ける / 2 止める）。resume / cancel
// Joliet（補助ボリューム記述子、UTF-16BE の名前）があればそちらを使う。無ければ基本の名前（末尾の ";1" と、拡張子の無い
// 名前の末尾の "." を外す）。パスの照らし合わせは英字の大文字小文字を区別しない。複数の区画に分かれたファイル（属性 0x80）は扱わない。
// 読み出しは光学ドライブ（usbufi_cd_io、2048 B のセクタ）。すべて非同期（USB の完了コールバックで進む）なので SRAM に置く。
#ifndef SGNANO_INPUT_ISOFS_H
#define SGNANO_INPUT_ISOFS_H

#include <stdbool.h>
#include "input/usbfat.h"

bool isofs_list(const char *path, usbfat_list_t *out,
                usbfat_write_done_fn done);
bool isofs_stream(const char *path, const usbfat_stream_t *s);
void isofs_stream_resume(void);
void isofs_stream_cancel(void);
bool isofs_busy(void);
void isofs_use_vimg(
    int slot); // 仮想 CD-ROM スロット（-1 = 物理 CD、0..3 = 仮想 CD。2026-12-06）
void isofs_device_gone(void); // 光学ドライブが外れた（usbufi から）

#endif
