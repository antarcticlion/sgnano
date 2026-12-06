// USB ストレージの ATA パススルー（SAT、SCSI / ATA Translation）で IDENTIFY DEVICE を読む（2026-10-09、ファイラーの Shift+F12）。
// USB-SATA / USB-IDE の変換器は、SCSI の ATA PASS-THROUGH(16)（0x85）か (12)（0xA1）で ATA のコマンドを素通しできることがある。
// 16 -> 12 の順に試し、どちらも断られたら REQUEST SENSE で理由を聞く。USB メモリの多くは対応していない。
// 非同期（USB の完了コールバックで進む）なので SRAM に置く。結果は usbata_poll() で受け取る。
#ifndef SGNANO_INPUT_USBATA_H
#define SGNANO_INPUT_USBATA_H

#include <stdbool.h>
#include <stdint.h>

// 【2026-10-10】ATA を送る前に、止まる心配の無い標準のコマンドで素性を集める（INQUIRY・VPD 00h / 80h）。
// 対応しない見込みの機器（取り外せる媒体 = USB メモリ・ディスク以外・一度固まった VID:PID）には ATA PASS-THROUGH を送らない
enum {
    USBATA_SENT,
    USBATA_SKIP_INQUIRY,
    USBATA_SKIP_TYPE,
    USBATA_SKIP_REMOVABLE,
    USBATA_SKIP_HUNG
};
typedef struct {
    bool inq_ok; // 標準の INQUIRY（36 バイト）が読めた
    uint8_t inq[36];
    bool vpd_ok; // VPD 00h（対応ページの一覧）が読めた
    uint8_t vpd_n, vpd[60];
    char serial[41]; // VPD 80h（Unit Serial Number）。無ければ空
    uint8_t ata;     // USBATA_SENT / USBATA_SKIP_*
    // READ CAPACITY(16)（2026-10-10、4K セクタか）。RMB=0 のディスクにだけ送る
    bool rc16_ok;
    uint8_t rc16_exp;  // 物理セクタ = 論理セクタ x 2^exp
    uint32_t rc16_lbs; // 論理セクタのバイト数
    uint64_t rc16_blocks;
} usbata_info_t;

// msc = usbmsc の番号。buf は 512 バイト（SRAM）、info に素性。false = 出せなかった（why に理由）
bool usbata_identify(unsigned msc, uint8_t *buf, usbata_info_t *info,
                     const char **why);
bool usbata_has_vpd89(void);
// 0 = 待ち、1 = 読めた（buf に 512 バイト、*variant に 16 か 12）、2 = 素性だけ（ATA は送らなかった。info->ata に理由）、
// -1 = 読めなかった（text に理由を書く。素性は読めた分だけ info にある）
int usbata_poll(char *text, unsigned n, unsigned *variant);
bool usbata_busy(void);
// 機器 daddr の BOT を立て直す（出している転送を取り下げ、Mass Storage Reset・停止の解除。返事は待たない）
void usbata_bot_reset(uint8_t daddr);

#endif
