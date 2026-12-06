// USB ストレージの区画（パーティション）を一覧にする（2026-10-09、USB-HDD の対応）。
// MBR（基本区画4つ + 拡張区画の中の論理区画）、GPT（すべての項目）、区画の無いもの（セクタ0 がブートセクタ = 全体を1つ）。
// 区画ごとに先頭のセクタを読み、ファイルシステム（FAT12/16/32・exFAT・NTFS・ext2/3/4）とラベルを見分ける。
// 非同期（USB の完了コールバックで進む）なので SRAM に置く。調べた結果は機器ごとに覚え、抜かれたら捨てる。
// 【制約】READ(10) で読むので、2TB（2^32 セクタ）を超える位置から始まる区画は扱わない（一覧に出さない）。
#ifndef SGNANO_INPUT_USBPART_H
#define SGNANO_INPUT_USBPART_H

#include <stdbool.h>
#include <stdint.h>

#define USBPART_MAX 8

enum {
    PFS_UNKNOWN,
    PFS_FAT12,
    PFS_FAT16,
    PFS_FAT32,
    PFS_EXFAT,
    PFS_NTFS,
    PFS_EXT2,
    PFS_EXT3,
    PFS_EXT4
};
enum {
    PSCHEME_NONE,
    PSCHEME_MBR,
    PSCHEME_GPT
}; // NONE = 区画の表が無い（全体が1つのボリューム）

typedef struct {
    uint32_t lba; // 先頭（2TB 未満）
    uint64_t sectors;
    uint8_t fs;       // PFS_*
    uint8_t mbr_type; // MBR の種別（GPT なら 0）
    char label[24];   // ボリュームラベル（FAT・ext）か GPT の区画名（UTF-8）
} usbpart_t;

// 調べていない機器があれば調べ始める（アプリのループから。io_idle = ほかの読み書きをしていない）
void usbpart_poll(bool io_idle);
void usbpart_reserve(
    void); // 起動時に 1 セクタの受け場を取っておく（2026-11-13）
// 機器 msc の区画。-1 = まだ（調べている）、0 以上 = 数（*parts に表、*scheme に PSCHEME_*）
int usbpart_get(unsigned msc, const usbpart_t **parts, uint8_t *scheme);
// 調べ直す（ファイラーの F5）
void usbpart_rescan(unsigned msc);
bool usbpart_busy(void);
const char *usbpart_fs_name(uint8_t fs);
static inline bool usbpart_is_fat(uint8_t fs) {
    return ((((fs == PFS_FAT12) || (fs == PFS_FAT16)) || (fs == PFS_FAT32)));
}

#endif
