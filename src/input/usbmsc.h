// USB メモリ（マスストレージ、ホスト）。第6段階の続き。
//
// まずは「認識して、容量が分かって、セクタが読める」ところまで。
// ファイルシステムの解釈はまだ行わない（MBR の署名だけ見る）。
#ifndef SGNANO_INPUT_USBMSC_H
#define SGNANO_INPUT_USBMSC_H

#include <stdbool.h>
#include <stdint.h>

#define USBMSC_MAX 4 // 同時に扱う台数

typedef struct {
    bool connected;
    uint8_t daddr, lun;
    uint16_t vid, pid;
    uint32_t block_count; // 総ブロック数
    uint32_t
        block_size; // 1ブロックのバイト数（ふつう512。MO は 2048。読み書きは msc512 で 512 単位に見せる、2026-10-17）
    char vendor[9]; // SCSI INQUIRY の文字列（ASCII、末尾に 0）
    char product[17];
    // セクタの読み出し（`M` キー）
    uint32_t reads_ok, reads_fail;
    uint32_t last_lba;
    uint32_t
        last_ms; // 最後に MSC の転送が進んだ時刻（時間切れの見張り。2026-11-04）
    uint8_t stall_count; // 続けて時間切れになった回数
    bool have_sector;    // 読み出し済みの内容が `sector` にある
    bool mbr_signature;  // セクタ0の末尾が 55 AA
    uint8_t sector[64];  // 先頭64バイトだけ控える（表示用）
    // MBR のパーティション表（セクタ0を読んだときに埋まる）
    uint8_t parts; // 中身のある枠の数
    struct {
        uint8_t type;
        uint32_t lba, blocks;
    } part[4];
    // FAT の解析結果（`%` キー）
    bool fs_ok;
    uint8_t fs_type;      // 12 / 16 / 32
    char fs_label[12];    // ボリュームラベル（ASCII、末尾に 0）
    char fs_oem[9];       // 作成したツールの名前
    uint32_t fs_clusters; // クラスタ数
    uint32_t fs_bytes_per_clus;
    uint32_t fs_files; // ルートで見つけた項目の数
} usbmsc_t;

unsigned usbmsc_count(void);
const usbmsc_t *usbmsc_get(unsigned i);
void usbmsc_set_capacity(unsigned i, uint32_t blocks,
                         uint32_t bsize); // 読み直した容量（usbpart）
void usbmsc_reset(void);
void usbmsc_poll(void); // 時間切れの見張り（usbpart_poll から）
void usbmsc_note_xfer(
    uint8_t daddr); // MSC の転送が1つ終わった（msch_xfer_cb の包みから）
void usbmsc_test_no_answer(
    bool on);            // 実機の試し: 時間切れの道を通す（通常は使わない）
void usbmsc_bench(void); // 読み出しの速さを測る（1MB を 16KB ずつ。Ctrl-G）

// つながっている全機器の指定 LBA を順に読む（`#` キー）
void usbmsc_read_sector(uint32_t lba);
// FAT を解析してルートディレクトリを一覧する（`%` キー）
void usbmsc_fat_open(unsigned drive);
// フロッピー等、別の読み出し元から FAT を解析する。
// `reader` は「LBA を1つ読んで、終わったら `usbmsc_fat_sector_ready()` を呼ぶ」関数。
void usbmsc_fat_open_with(bool (*reader)(uint32_t lba));
// 1セクタ読めたときに呼ぶ（読み出し元から）
bool usbmsc_fat_sector_ready(const uint8_t *data, bool ok);
// 状態を出す（`m` は音源が使っているので `N` の隣の大文字は避け、`U` に相乗り）
void usbmsc_print_info(void);

// 512 バイト単位のセクタ数（2026-10-17。MO などセクタの大きい機器は block_count x (block_size / 512)。扱えない大きさは 0）
static inline uint32_t usbmsc_secs512(const usbmsc_t *m) {
    if (((((!m) || (!m->block_size)) || (m->block_size % 512u)) ||
         (m->block_size > 2048u)))
        return 0u;
    return ((m->block_count * (m->block_size / 512u)));
}

#endif
