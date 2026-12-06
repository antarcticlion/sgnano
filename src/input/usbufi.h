// USB フロッピードライブ（UFI + CBI）のクラスドライバ。
//
// TinyUSB の MSC ドライバは **SCSI(06) + BOT(50)** しか受け付けないので、
// **UFI(04) + CBI(00/01)** を名乗るフロッピードライブは弾かれる（実機で確認）。
// そこで `usbh_app_driver_get_cb()` で独自のクラスドライバを足す。
//
// CBI の転送の作法（BOT との違い）:
//   コマンド … **制御転送**（`bmRequestType=0x21, bRequest=0x00`、12バイトの UFI コマンド）
//   データ  … bulk IN / OUT（ここは BOT と同じ）
//   完了    … **割り込み IN の2バイト**（BOT の CSW にあたる）
#ifndef SGNANO_INPUT_USBUFI_H
#define SGNANO_INPUT_USBUFI_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool connected;
    uint8_t daddr, itf_num;
    uint8_t ep_in, ep_out, ep_int;
    uint16_t vid, pid;
    bool ready; // 容量が取れた
    uint32_t block_count;
    uint32_t block_size;
    uint32_t reads_ok, reads_fail;
} usbufi_t;

const usbufi_t *usbufi_get(void);
// ファイラーのための口（2026-10-05）。idx = 0..1（2台まで）。つながっていなければ false
typedef struct {
    bool optical, ready;
    uint32_t blocks, block_size;
    uint16_t vid, pid;
    uint8_t daddr;
} usbufi_drive_t;
bool usbufi_drive(unsigned idx, usbufi_drive_t *out);
// 光学ドライブの TOC。トラック数（読めていなければ 0）。start[0..n] は各トラックの開始 LBA（[n] はリードアウト）、
// audio のビット t が立っていれば音声トラック。start は 100 個、audio は 13 バイトの場所を渡す
unsigned usbufi_toc(unsigned idx, uint32_t *start, uint8_t *audio);
// 光学ドライブのデータのセクタ（2048 B）を n 個（31 まで）まとめて読む。終わったら done（USB の完了コールバックの中）
bool usbufi_cd_ready(void);
bool usbufi_reprobe(unsigned idx);
bool usbufi_eject(
    unsigned
        idx); // 媒体を取り出す（START STOP UNIT の LoEj）。塞がっていれば false
// 光学ドライブへ 12 バイトのコマンドをそのまま送り、len バイトを buf（SRAM）へ読む（2026-10-10、ファイラーの Shift+F12）。
// len は機器が返す長さちょうどに（先に頭を読んで長さを知る）。ATA PASS-THROUGH は送らない（GT50N が固まった）
bool usbufi_scsi_in(unsigned idx, const uint8_t *cdb, uint8_t *buf,
                    uint16_t len, const char **why);
int usbufi_scsi_poll(bool *sensed, uint8_t *key, uint8_t *asc, uint8_t *ascq,
                     uint16_t *got); // 0 待ち / 1 読めた / -1 だめ
// 媒体を入れ替えた: 準備の確認・容量・TOC を読み直す（idx = 0..1）
bool usbufi_cd_io(uint32_t lba, uint32_t n, uint8_t *buf,
                  void (*done)(bool ok));
// 画面のステータス行用に1行で書く（例 "cd 1132:4511 ready 392MB toc 6(6a) idle"）
void usbufi_describe(unsigned idx, char *buf,
                     unsigned n); // idx = 0..1（2台まで）
void usbufi_print_info(void);
// 定期的に呼ぶ（出しそびれたコマンドを出し直す）
void usbufi_task(void);
// フロッピーをまとめて読む・書く（2026-10-04、usbfat の FAT12 の読み書き）。終わったら done（USB の処理の中から）
bool usbufi_block_ready(uint8_t *daddr);
void usbufi_release(void);
bool usbufi_block_io(bool write, uint32_t lba, uint32_t n, uint8_t *buf,
                     void (*done)(bool ok));
// セクタを1つ読む（読めたら `usbufi_sector()` で中身を見られる）
void usbufi_read_sector(uint32_t lba);
const uint8_t *usbufi_sector(void);
// 容量を取り直す（メディアを入れ替えたとき）
void usbufi_probe(void);
// ドライブの自動判別を迂回して 1.44MB の書式を指定する
void usbufi_force_1440(void);
// 書式を指定する: 0=1.44MB 1=1.2MB(1024B/セクタ) 2=1.2MB(512B) 3=720KB
void usbufi_force_format(uint8_t kind);
// いまドライブが認識している書式を聞く（読み取りのみ）
void usbufi_mode_sense(void);
// 切り分け用: 0=REZERO 1=SEEK 2=VERIFY 3=強制READ
void usbufi_force(uint8_t what, uint32_t lba);
// フロッピーの FAT を読んで一覧する
void usbufi_fat_open(void);
// 光学メディアの ISO9660 を読んで一覧する
void usbufi_iso_open(void);
// オーディオCD のトラックを PT8211 へ流す（ボイス1を使う）
void usbufi_play(uint32_t lba,
                 uint32_t sectors); // sectors = 0 でディスクの終わりまで
void usbufi_play_stop(void);
// ファイラーから（2026-10-05）: PSRAM にアプリ時間にだけ触る作りで鳴らす（FB を表示したまま）。だめなら理由
const char *usbufi_play_track(uint32_t lba, uint32_t sectors);
void usbufi_play_app_time(void); // アプリ時間に毎フレーム
bool usbufi_play_status(uint32_t *played, uint32_t *total, bool *buffering,
                        uint32_t *buffered);
unsigned
usbufi_play_tap(int16_t *out,
                unsigned frames); // 鳴らした PCM の最新（L/R 交互、2026-10-30）

// TinyUSB のアプリ側のクラスドライバの受け口（表は src/input/usbapp.c。2026-11-28 に usbufi.c から公開にした: 常駐コードの区画の跳び台を通すため）
#if defined(_TUSB_H_) ||                                                       \
    defined(                                                                   \
        TUSB_H_) // 0.21.0 で include guard が _TUSB_H_ → TUSB_H_ に改名された
bool usbufi_drv_init(void);
bool usbufi_drv_deinit(void);
uint16_t usbufi_drv_open(uint8_t rhport, uint8_t daddr,
                         tusb_desc_interface_t const *itf, uint16_t max_len);
bool usbufi_drv_set_config(uint8_t daddr, uint8_t itf_num);
bool usbufi_drv_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                        uint32_t len);
void usbufi_drv_close(uint8_t daddr);
#endif

#endif
