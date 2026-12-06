// USB フロッピードライブ（UFI + CBI）のクラスドライバ。仕様は usbufi.h を参照。
//
// 【重要】CBI はコマンドを**制御転送**で送る。BOT のように bulk へ CBW を流すのではない。
//   ADSC (Accept Device-Specific Command):
//     bmRequestType = 0x21（OUT | クラス | インタフェース宛）
//     bRequest      = 0x00
//     wValue        = 0
//     wIndex        = インタフェース番号
//     wLength       = 12（UFI のコマンドは常に12バイト）
// そのあとデータを bulk でやりとりし、**割り込み IN の2バイト**で完了を受ける。
//
// 【重要】転送は1本ずつ。状態機械で段階を進める。バッファは転送中も生きている必要が
// あるので静的に置き、DMA の都合で4バイト境界に載せる。

#include "video/render.h"
#include "input/usbufi.h"
#include "net/ecm_int.h"

#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "host/usbh_pvt.h"
#include "input/usbmsc.h"
#include "input/usbiso.h"
#include "input/isofs.h"
#include "input/usbfat.h"
#include "input/usbkbd.h"
#include "input/usbfix.h"
#include "input/usblog.h"
#include "midi/midi_usb_host.h"
#include "audio/audio.h"
#include "mem/appmem.h"
#include "fs/fsvol.h"
#include "video/video.h"
#include "psram/psram.h"
#include "mem/vmem.h"

// 受け付けるサブクラス（TinyUSB の MSC は 06=SCSI しか受け付けない）
#define UFI_SUBCLASS 0x04     // UFI（フロッピー）
#define ATAPI_SUBCLASS 0x02   // MMC-5 / ATAPI（CD/DVD ドライブ）
#define SFF8070_SUBCLASS 0x05 // SFF-8070i（光学・MO など）
// 転送方式
#define UFI_PROTO_CBI_INT 0x00 // CBI（割り込みあり）
#define UFI_PROTO_CBI 0x01     // CBI（割り込みなし）
#define PROTO_BOT 0x50         // Bulk-Only Transport（USB メモリと同じ）

// 【重要】セクタ長は媒体で違う。バッファは**いちばん大きいものに合わせる**:
//   USB メモリ 512 / CD-ROM・DVD 2048 / **オーディオCD の生セクタ 2352**
// 2048 で確保していて 2352 を読み、他の変数を壊した（LBA が化けて気づいた）。
#define UFI_SECTOR_MAX 2352

#define UFI_CMD_LEN 12

// UFI のコマンド（SCSI とほぼ同じ命令語）
#define UFI_TEST_UNIT_READY 0x00
#define UFI_REQUEST_SENSE 0x03
#define UFI_INQUIRY 0x12
#define UFI_READ_CAPACITY 0x25
#define UFI_READ10 0x28
#define UFI_WRITE10 0x2A         // 書く（2026-10-04、FAT12 の書き込み）
#define UFI_START_STOP 0x1B      // モーターを回す／止める
#define UFI_READ_FORMAT_CAP 0x23 // 使える書式（メディアの種類）を聞く
#define UFI_READ_TOC 0x43        // トラック一覧（オーディオCD）
// 【重要】音声トラックは `READ(10)` では読めない（2048バイトのユーザーデータが無いため
// ドライブが拒否する）。**`READ CD`(BEh)** で「種別 = CD-DA、2352バイトを返せ」と頼む。
#define UFI_READ_CD 0xBE
#define CDDA_SECTOR 2352       // 音声1セクタ = 1/75 秒 = 588サンプル(ステレオ)
#define UFI_MODE_SELECT10 0x55 // 書式を指定する（UFI は 10バイト型）
#define UFI_MODE_SENSE10 0x5A  // いまの書式を聞く
#define UFI_REZERO 0x01        // ヘッドを0トラックへ戻す
#define UFI_PREVENT_ALLOW                                                      \
    0x1E // メディアの取り出しを禁止／許可（モーターが回る機種がある）
#define UFI_SEEK10 0x2B   // 指定のトラックへ移動する
#define UFI_VERIFY10 0x2F // 読めるかだけ確かめる（データは返らない）
// 呼び手が組み立てた 12 バイトのコマンドをそのまま送る（データは機器から。2026-10-10、ファイラーの Shift+F12 の
// INQUIRY・GET CONFIGURATION・MODE SENSE）。命令語ではない印（F7h は SCSI で使われていない）。
// 【2026-10-10】それまでは光学ドライブにも ATA PASS-THROUGH(16) で IDENTIFY PACKET DEVICE を送っていたが、GT50N は固まって
// 抜き挿しが要った。光学ドライブの素性は MMC の標準のコマンドで足りるので、ATA は送らない
#define UFI_RAW 0xF7
// フレキシブルディスクのページ（05h）。ドライブの自動判別を迂回して書式を教える
#define UFI_PAGE_FLEXIBLE 0x05
#define UFI_MEDIUM_1440K 0x94 // メディア種別: 1.44MB
#define UFI_MEDIUM_1200K 0x93 // メディア種別: 1.2MB（日本の 2HD、1024B/セクタ）
#define UFI_MEDIUM_720K 0x1E  // メディア種別: 720KB

// ---- 機器ごとの状態（2026-10-04、積み残し 5e: FDD と光学ドライブを2台同時に扱う）----
// 以前は1台分の状態が約45個の static 変数に散らばっていた。機器ごとの構造体にまとめ、
// 関数の中の書き方はマクロで「いま扱っている機器（U）」を指すようにして変えない（text.c の開閉と同じやり方）。
// U を選ぶのは入口だけ: TinyUSB からの呼び出し（接続・完了・切断）はアドレスで、
// キー操作は種類で（FDD のキーはフロッピー、CD のキーは光学ドライブ）、usbufi_task() は全機器を順に。
#define UFI_MAX 2      // 同時に扱う台数
#define UFI_TOC_MAX 99 // CD のトラックは最大99
typedef struct {
    usbufi_t info;
    // 転送のバッファ（転送中も生きている必要がある。4バイト境界）
    uint8_t cmd[16] __attribute__((aligned(4))); // UFI は 12 バイト
    uint8_t cbw[31] __attribute__((aligned(4))); // Bulk-Only Transport の枠
    uint8_t csw[13] __attribute__((aligned(4)));
    uint8_t status[2] __attribute__((aligned(4))); // CBI の完了（割り込み IN）
    uint8_t ep_status[2] __attribute__((aligned(4))); // GET_STATUS の応答
    tusb_control_request_t req;
    bool bot;   // true なら BOT、false なら CBI
    bool atapi; // 光学ドライブ（2048 B/セクタ、書式の問い合わせ方が違う）
    bool
        slow; // LS-120 など（VID:PID の表で見分ける、2026-10-10）: 段の待ちを光学ドライブと同じだけ長くする
    uint8_t state, op; // いま何をしているか / いまのコマンド（UFI_*）
    uint16_t data_len; // データ段の長さ（0 = データ無し）
    bool data_out;     // true なら bulk OUT（MODE SELECT など）
    uint32_t lba;
    uint8_t retry;        // 準備待ちの再試行回数
    uint32_t probe_at_ms; // この時刻になったら問い合わせを始める（0 = しない）
    uint8_t alt; // 選んだ alternate setting（光学ブリッジ用。2026-11-05）
    bool alt_pending, alt_sent; // SET_INTERFACE の手順中
    uint32_t alt_retry_at;
    uint16_t stalls;
    uint8_t stall_op;     // STALL されたコマンド
    uint8_t nomedia;      // 「メディア無し」が続いた回数
    uint8_t fmt_retry;    // 書式が読めなかった回数
    uint32_t stage_at_ms; // 段を始めた時刻（待ちの上限用）
    uint8_t burst;        // 連続実行の段（0 = していない）
    uint8_t hammer;       // READ を連打する残り回数
    bool fat, iso;        // FAT / ISO9660 解析のために読んでいる
    uint32_t got;         // データ段で実際に受け取った長さ
    struct {              // TOC（光学ドライブ）
        bool valid;
        uint8_t n; // トラック数
        uint32_t
            start[UFI_TOC_MAX + 1]; // 各トラックの開始 LBA。[n] はリードアウト
        uint8_t audio[(UFI_TOC_MAX + 7) / 8];
    } toc;
    bool toc_quiet;       // 次の TOC の読み出しは表示しない（自動で読むとき）
    bool toc_header;      // いま先頭4バイトを読んでいる
    bool toc_exact;       // 次の READ TOC は長さちょうど（分けない）
    uint16_t toc_want;    // 呼び出し元が求めた長さ（上限）
    uint8_t *next_dst;    // 次のコマンドの受け先（NULL なら data）
    uint16_t next_blocks; // 次の READ CD のセクタ数（0 なら 1）
    uint8_t *dst;         // いま実行中のコマンドの受け先
    uint16_t blocks;      // いま実行中の READ CD のセクタ数
    uint8_t pending_op;   // 出せなかったコマンド（0xFF = 無し）
    uint16_t pending_len;
    uint32_t pending_lba;
    uint8_t *
        pending_dst; // 出せなかったコマンドの受け先・ブロック数（next_dst / next_blocks を預かる、2026-10-23）
    uint16_t pending_blocks;
    uint8_t halt_ep; // HALT を解除しているエンドポイント
    uint32_t
        halt_retry_at; // 塞がっていて出せなかったら、この時刻に出し直す（0 = 無し）
    bool
        halt_checking; // 出し直すのが GET_STATUS か（false なら CLEAR_FEATURE）
    uint8_t
        reset_step; // 0=Mass Storage Reset 1=IN の HALT 解除 2=OUT の HALT 解除
    uint32_t
        reset_retry_at; // 制御転送が塞がっていたら、この時刻に出し直す（0 = 無し）
    uint32_t resets;    // 立て直した回数
} ufi_dev_t;

CFG_TUH_MEM_SECTION static ufi_dev_t ufi_devs[UFI_MAX] CFG_TUH_MEM_ALIGN;
static ufi_dev_t *U = (&ufi_devs[0]); // いま扱っている機器

#define ufi (U->info)
#define ufi_cmd (U->cmd)
// 受け場（2352 B）は全機器で 1 つ（2026-10-10、SRAM を 2.3KB 空ける）。読むのはコマンドの完了の処理の中だけ（ufi_finish の中でその場で）。
// 使っている機器（shared_owner）が動作中なら、ほかの機器の受け場を使うコマンドは少し後へ回す（ufi_start）。ストリームや
// ブロックの読み書きは呼び手の受け先（next_dst）へ読むので取り合わない
CFG_TUH_MEM_SECTION static uint8_t ufi_shared[UFI_SECTOR_MAX]
    __attribute__((aligned(4)));
static ufi_dev_t *shared_owner;
static uint32_t
    shared_waits; // 受け場が塞がっていて後へ回した回数（状態の表示で見る）
#define ufi_data ufi_shared
#define bot_cbw (U->cbw)
#define bot_csw (U->csw)
#define ufi_status (U->status)
#define ufi_ep_status (U->ep_status)
#define ufi_req (U->req)
#define ufi_bot (U->bot)
#define ufi_atapi (U->atapi)
#define ufi_state (U->state)
#define ufi_op (U->op)
#define ufi_data_len (U->data_len)
#define ufi_data_out (U->data_out)
#define ufi_lba (U->lba)
#define ufi_retry (U->retry)
#define ufi_probe_at_ms (U->probe_at_ms)
#define ufi_alt (U->alt)
#define ufi_alt_pending (U->alt_pending)
#define ufi_alt_sent (U->alt_sent)
#define ufi_alt_retry_at (U->alt_retry_at)
#define ufi_stalls (U->stalls)
#define ufi_stall_op (U->stall_op)
#define ufi_nomedia (U->nomedia)
#define ufi_fmt_retry (U->fmt_retry)
#define ufi_stage_at_ms (U->stage_at_ms)
#define ufi_burst (U->burst)
#define ufi_hammer (U->hammer)
#define ufi_fat (U->fat)
#define ufi_iso (U->iso)
#define ufi_got (U->got)
#define ufi_toc (U->toc)
#define ufi_toc_quiet (U->toc_quiet)
#define ufi_toc_header (U->toc_header)
#define ufi_toc_exact (U->toc_exact)
#define ufi_toc_want (U->toc_want)
#define ufi_next_dst (U->next_dst)
#define ufi_next_blocks (U->next_blocks)
#define ufi_dst (U->dst)
#define ufi_blocks (U->blocks)
#define ufi_pending_op (U->pending_op)
#define ufi_pending_len (U->pending_len)
#define ufi_pending_lba (U->pending_lba)
#define ufi_pending_dst (U->pending_dst)
#define ufi_pending_blocks (U->pending_blocks)
#define ufi_halt_ep (U->halt_ep)
#define ufi_halt_retry_at (U->halt_retry_at)
#define ufi_halt_checking (U->halt_checking)
#define ufi_reset_step (U->reset_step)
#define ufi_reset_retry_at (U->reset_retry_at)
#define ufi_resets (U->resets)

// 機器の状態を初期値に戻す（接続したとき）
static void dev_reset(ufi_dev_t *d) {
    memset(d, 0, sizeof *d);
    d->stall_op = 0xFF;
    d->pending_op = 0xFF;
    d->dst = ufi_shared;
    d->blocks = 1;
}
// アドレスで機器を選ぶ（TinyUSB からの呼び出し）。見つからなければ false
static bool sel_addr(uint8_t daddr) {
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if ((ufi_devs[i].info.connected && (ufi_devs[i].info.daddr == daddr))) {
            U = (&ufi_devs[i]);
            return true;
        }
    return false;
}
// 種類で機器を選ぶ（キー操作）。光学ドライブなら atapi = true。見つからなければ false
static bool sel_kind(bool atapi) {
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if ((ufi_devs[i].info.connected && (ufi_devs[i].atapi == atapi))) {
            U = (&ufi_devs[i]);
            return true;
        }
    return false;
}

static uint32_t bot_tag = 1;

// いま何をしているか
// ST_RESET: 時間切れのあと BOT のリセット手順で立て直している（終わったら元のコマンドを失敗で返す）
enum { ST_IDLE = 0, ST_CMD, ST_DATA, ST_STATUS, ST_RESET };
#define UFI_SETTLE_MS 500     // 列挙が落ち着くのを待つ
#define UFI_BUSY_RETRY_MS 200 // 制御転送が塞がっていたときの間隔
// STALL は「まだ受けられない」の意味なので、間をおいて出し直す（仕様どおりの応答）
#define UFI_STALL_RETRY_MS 300
#define UFI_STALL_MAX 60 // 約18秒ぶん
static uint32_t ufi_forced_blocks = 2880, ufi_forced_bps = 512;
static uint8_t ufi_spin =
    1; // START STOP UNIT で回すか止めるか（2 = 取り出す、2026-10-11）
// 【重要】USB の FDD は**省電力のためモーターをすぐ止める**。
// 待ちを挟むと次のコマンドのときには止まっていて読めない。
// そこで「一気に畳みかける」経路を用意し、**完了コールバックから間を置かずに**次を出す。
// ---- オーディオCD のストリーミング再生 ----
// 音源のリングに空きができたら1セクタ読み、読めたらそのまま流し込む。
// **1セクタ = 2352バイト = 588フレーム = 1/75 秒**なので、毎秒75回のやりとりになる。
static bool ufi_play; // 再生中
static uint32_t ufi_play_lba, ufi_play_end;
static uint32_t ufi_play_sectors;
static uint32_t ufi_play_report_ms;     // 進み具合を出した時刻
static uint32_t ufi_play_report_sec;    // そのときのセクタ数
static uint32_t ufi_play_report_frames; // そのときの再生済みフレーム数

// ---- CD 音声の先読みバッファ（PSRAM）----
//
// 【なぜ必要か・2026-09-26 実測】1コマンドで1セクタ(2352B)ずつ読むと
// **19〜20 セクタ/秒**しか出なかった（必要は 75）。1コマンドあたり約50ms かかっており、
// 転送量ではなく**コマンドの往復**が律速している。まとめ読みにすれば1回の往復で
// 何セクタも取れるので、そのための置き場が要る。
//
// 【なぜ PSRAM か】SRAM は残り約11KB しかない。PSRAM ならフレームバッファの後ろが
// まるごと空いている。音源のリングへ渡すときに読むだけなので、必要な帯域は 176KB/s。
// **ただし 640x480 のフレームバッファを表示していると QMI を奪い合う**ので、
// 再生中は `VGA_MODE_NONE` にすること（main.c の再生キーで自動的に切り替える）。
// 【2026-10-04、P6】置き場所は PSRAM のアリーナから再生のあいだだけ取る（以前は FB の後ろ 1MB 目に決め打ち）
static uint8_t *cd_buf;  // cd_sectors x CDDA_SECTOR（PSRAM 非キャッシュ窓）
#define CD_BUF_MAX 3000u // 7.05MB = 40秒ぶん（PSRAM 8MB のうち）
#define CD_BUF_MIN                                                             \
    (75u * 12u) // 12 秒ぶん（epx で読めば等速の約5倍なので足りる）
// ファイラーから鳴らすとき（アプリ時間モード）は PSRAM にこれだけの空きを残す（2026-10-09 ユーザー指示: 4MB）。
// 先読みは残りで取る（FB 4 ページのあとの約 5.9MB から 4MiB を残すと約 1.7MB = 738 セクタ = 9.8 秒）
#define CD_KEEP_FREE_APPTIME (4u * 1024u * 1024u)
#define CD_BUF_MIN_APPTIME                                                     \
    (75u *                                                                     \
     4u) // 4 秒ぶん（epx で約 5 倍速なので、USB の作り直しなどで止まらなければ足りる）
// 【2026-10-05】PSRAM の空きに合わせて決める（FB を4ページ持つようになり、7.05MB は取れない。約 5MB = 30秒ぶん）
static uint32_t cd_sectors = CD_BUF_MAX;
#define CD_BUF_SECTORS cd_sectors
#define CD_READ_SECTORS 16u // 1コマンドで読むセクタ数（37632 B）
static uint32_t cd_w, cd_r,
    cd_fill;               // 書き位置・読み位置・貯まっている数（セクタ）
static uint32_t cd_target; // 鳴らし始める前に貯める数
static bool cd_buffering;  // まだ貯めている最中
static bool cd_dry_warned; // 空になったと1度だけ言う
// 【2026-10-05】アプリ時間モード（ファイラーから）: FB を表示したままなので、PSRAM に触るのはアプリ時間だけにする。
//   ドライブ -> SRAM の受け場（cd_stage）-> [アプリ時間] PSRAM の先読み（cd_buf）-> [アプリ時間] SRAM の溜め（cd_jit）-> 音源のリング
//   音源のリングへの補充は SRAM の溜めから行うので、いつ行ってもよい（epx で読んでいる間の待ちでも）
static bool cd_apptime;
#define CD_STAGE_SECTORS                                                       \
    8u // 受け場（18.8KB）。埋まったら次の読み出しは出さない
#define CD_JIT_SECTORS                                                         \
    8u // 溜め（18.8KB = 107ms）。アプリ時間が数フレーム来なくても途切れない
static uint8_t *cd_stage, *cd_jit;
static uint32_t cd_stage_n; // 受け場に入っているセクタ数（0 = 空）
static uint32_t
    cd_stage_done; // 受け場のうち PSRAM へ写し終えたセクタ数（アプリ時間に少しずつ）
// 止めたときに READ CD が途中だった: 読み出しが終わるまでメモリを返さない（返したメモリへ残りが書き込まれる）
static bool cd_free_pending;
static uint8_t *cd_pend_buf, *cd_pend_stage, *cd_pend_jit;
static uint32_t cd_jit_r, cd_jit_fill;
static uint32_t cd_play_start, cd_play_total; // 再生位置の表示のため
// スペクトログラム用: 鳴らした PCM の直近（2026-10-30）。PSRAM 4KB。表示は最新 256 フレームを読む
#define CD_TAP_FRAMES 4096u
static int16_t *cd_tap;
static volatile uint32_t cd_tap_w,
    cd_tap_n; // スペクトログラムのタスクが読む（書き終えてから w を進める）
static void cd_tap_put(const int16_t *p, unsigned frames) {
    if (((!cd_tap) || (!frames)))
        return;
    if ((frames > CD_TAP_FRAMES)) {
        p += (((frames - CD_TAP_FRAMES) * 2));
        frames = CD_TAP_FRAMES;
    }
    for (unsigned i = 0; (i < frames); (i++)) {
        const uint32_t d = ((((cd_tap_w + i) & (CD_TAP_FRAMES - 1u)) * 2u));
        cd_tap[d] = p[(i * 2u)];
        cd_tap[(d + 1u)] = p[((i * 2u) + 1u)];
    }
    __dmb(); // データを書いてから末尾を進める（読む側は末尾より前だけを見る）
    cd_tap_w = (((cd_tap_w + frames) & (CD_TAP_FRAMES - 1u)));
    if ((cd_tap_n < CD_TAP_FRAMES)) {
        cd_tap_n += frames;
        if ((cd_tap_n > CD_TAP_FRAMES))
            cd_tap_n = CD_TAP_FRAMES;
    }
}
unsigned usbufi_play_tap(int16_t *out, unsigned frames) {
    if ((((!cd_tap) || (!out)) || (!frames)))
        return 0;
    const uint32_t n = cd_tap_n, w = cd_tap_w; // 一度だけ読む
    __dmb();
    if ((frames > n))
        frames = n;
    if ((frames > CD_TAP_FRAMES))
        frames = CD_TAP_FRAMES;
    const uint32_t start =
        ((((w + CD_TAP_FRAMES) - frames) & (CD_TAP_FRAMES - 1u)));
    for (unsigned i = 0; (i < frames); (i++)) {
        const uint32_t s = ((((start + i) & (CD_TAP_FRAMES - 1u)) * 2u));
        out[(i * 2u)] = cd_tap[s];
        out[((i * 2u) + 1u)] = cd_tap[(s + 1u)];
    }
    return frames;
}

// ---- TOC（光学ドライブ）----
// 【2026-10-03、積み残し 5c】音声トラックへ READ(10) を出すと、このドライブ（HL-DT-ST GT50N）は
// STALL もデータも返さず、IN を NAK し続けて**数分たっても戻らない**。音楽 CD で ISO9660 を
// 開こうとする（LBA 16 を読む）と必ずこうなる。TOC を覚えておき、音声トラックへは READ(10) を出さない。
// メディアを認識したら（READ CAPACITY が通ったら）黙って TOC を読む。
// 【2026-10-03】TOC は2回に分けて読む。1回目は先頭4バイト（ここに全体の長さがある）、2回目はその長さちょうど。
// 要求より短い応答（BOT の Case 5）を起こさないため。Case 5 では機器が bulk IN を STALL してよく、
// HCD はその STALL をこちらへ届けないので CSW を永久に待つ（実機: GT50N でデータ CD の ISO を読んだあとの
// TOC が、20バイトの応答のあと CSW を返さなかった。起動直後は返ることもあり、機器の状態で変わる）。

// `-DSGNANO_UFI_AUDIO_GUARD=0` で止めない（時間切れからの立て直しを試すため）
#ifndef SGNANO_UFI_AUDIO_GUARD
#define SGNANO_UFI_AUDIO_GUARD 1
#endif
// その LBA がデータトラックの中か（TOC が無ければ false）。READ CD（CD-DA）を出してよいかに使う。
// 【2026-10-03】データトラックへ CD-DA 指定の READ CD を出すと、音声トラックへの READ(10) と同じく
// ドライブが固まり、抜き挿しするまで戻らなかった（実機、GT50N・データ CD）。
static bool ufi_lba_is_audio(uint32_t lba);
static bool ufi_lba_is_data(uint32_t lba) {
    if (((!SGNANO_UFI_AUDIO_GUARD) || (!ufi_toc.valid)))
        return false;
    for (unsigned t = 0; (t < ufi_toc.n); (t++))
        if (((lba >= ufi_toc.start[t]) && (lba < ufi_toc.start[(t + 1)])))
            return (!((ufi_toc.audio[(t / 8)] >> (t % 8)) & 1u));
    return false;
}

// その LBA が音声トラックの中か（TOC が無ければ false = 分からないので止めない）。
static bool ufi_lba_is_audio(uint32_t lba) {
    if (((!SGNANO_UFI_AUDIO_GUARD) || (!ufi_toc.valid)))
        return false;
    for (unsigned t = 0; (t < ufi_toc.n); (t++))
        if (((lba >= ufi_toc.start[t]) && (lba < ufi_toc.start[(t + 1)])))
            return (((ufi_toc.audio[(t / 8)] >> (t % 8)) & 1u));
    return false;
}

// 次のコマンドだけに効く指定（ufi_start() が読んで消す）
#define UFI_STAGE_TIMEOUT_MS 3000 // 返ってこないときの上限
// 光学ドライブは、止まっていたディスクを回してから読むので最初の読み出しが遅い
// （実測 2026-10-03、GT50N・データ CD: 抜き挿し直後の最初の READ(10) が 3194ms / 4404ms。2回目以降は 34ms）。
// 3秒で打ち切ると、そのたびに読み出しを中断させ、ドライブを固まらせていた。
#define UFI_STAGE_TIMEOUT_ATAPI_MS 20000
#define UFI_STAGE_LIMIT_MS                                                     \
    ((ufi_atapi || U->slow) ? UFI_STAGE_TIMEOUT_ATAPI_MS : UFI_STAGE_TIMEOUT_MS)
#define UFI_FMT_RETRY_MAX 2
#define UFI_NOMEDIA_MAX 10 // 約5秒ぶん粘る

const usbufi_t *usbufi_get(void) { // 1台目（つながっていなければ NULL）
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if (ufi_devs[i].info.connected)
            return (&ufi_devs[i].info);
    return NULL;
}
const uint8_t *usbufi_sector(void) {
    return ufi_data;
}

static void ufi_start(uint8_t op, uint16_t data_len, uint32_t lba);

// ---- 完了の段（割り込み IN の2バイト） ----
//
// 【2026-10-03 のリファクタリング】以前は1つの switch（複雑度 96）だった。
// コマンドごとの完了処理に分け、`done_tbl` で振り分ける。処理の中身は変えていない。

static void done_test_unit_ready(bool ok) {
    if (ok) {
        ufi_retry = 0;
        // 【重要】フロッピーでは `READ CAPACITY`(25h) が `asc 31`
        // （書式が読めない）で失敗することがある。容量が固定でないためで、
        // **先に `READ FORMAT CAPACITIES`(23h) で書式を聞く**のが正しい手順。
        // 光学ドライブ（ATAPI）は容量が固定なので `READ CAPACITY` でよい。
        if (ufi_atapi)
            ufi_start(UFI_READ_CAPACITY, 8, 0);
        else
            ufi_start(UFI_READ_FORMAT_CAP, 252, 0);
    } else if (((++ufi_retry) < 20)) {
        // メディアの検出やスピンアップの間は「まだ」と返る。少し待って出し直す
        ufi_start(UFI_REQUEST_SENSE, 18, 0);
    } else {
        printf("[ufi] the drive never became ready (no media?)\n");
    }
}

// 文字列の欄を印字できる文字だけにして写す（INQUIRY の vendor / product）
static void __attribute__((noinline)) copy_ascii(char *dst, const uint8_t *src,
                                                 unsigned n) {
    for (unsigned i = 0; (i < n); (i++))
        dst[i] = ((((src[i] >= 0x20) && (src[i] < 0x7F)) ? (char)src[i] : ' '));
    dst[n] = 0;
}

static void done_inquiry(bool ok) {
    if ((!ok)) {
        printf("[ufi] INQUIRY failed\n");
        return;
    }
    char v[9], p2[17];
    copy_ascii(v, (&ufi_data[8]), 8);
    copy_ascii(p2, (&ufi_data[16]), 16);
    printf("[ufi] device type %02x, vendor \"%s\", product \"%s\"\n",
           (ufi_data[0] & 0x1F), v, p2);
    ufi_retry = 0;
    ufi_start(UFI_TEST_UNIT_READY, 0, 0); // 転送は正しい -> 準備を確かめる
}

// センスキーと ASC を人の読める説明にする
static const char *sense_text(uint8_t key, uint8_t asc) {
    if ((key == 0x00))
        return "no error";
    if (((key == 0x02) && (asc == 0x3A)))
        return "no media in the drive";
    if (((key == 0x02) && (asc == 0x04)))
        return "becoming ready";
    if ((key == 0x02))
        return "not ready";
    if (((key == 0x06) && (asc == 0x28)))
        return "media changed";
    if ((key == 0x06))
        return "unit attention";
    if ((key == 0x03))
        return "medium error";
    if ((key == 0x05))
        return "illegal request";
    return "?";
}

// 「メディア無し」と言われたとき
static void sense_no_media(void) {
    // 【重要】1回で諦めてはいけない。フロッピーは**コマンドを受けて初めて
    // モーターを回してディスクを見に行く**ので、電源投入直後の数回は
    // 「メディア無し」と答えることがある。
    // 数回粘り、それでも駄目なら `START STOP UNIT` で明示的に回してみる。
    if (((++ufi_nomedia) <= UFI_NOMEDIA_MAX)) {
        ufi_pending_op =
            (((ufi_nomedia == (UFI_NOMEDIA_MAX / 2)) ? UFI_START_STOP
                                                     : UFI_TEST_UNIT_READY));
        ufi_pending_len = 0;
        ufi_pending_lba = 0;
        if ((ufi_pending_op == UFI_START_STOP))
            printf("[ufi] asking the drive to spin up (START STOP UNIT)\n");
        ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + 500));
        ufi_stalls = 0;
        return;
    }
    printf("[ufi] the drive keeps saying there is no media."
           " Press '=' to try again\n");
    ufi_stalls = 0;
    ufi_nomedia = 0;
}

// メディアのエラー（センスキー 03）
static void sense_medium_error(void) {
    if (ufi_hammer) { // 連打中はそのまま続ける
        if ((--ufi_hammer)) {
            ufi_start(UFI_READ10, 512, 0);
            return;
        }
        printf("[ufi] hammering finished (still failing)\n");
    }
    printf("[ufi] the medium could not be read -- not retrying\n");
    ufi_stalls = 0;
}

// そのまま送ったコマンド（UFI_RAW）の結果（done_raw と done_request_sense が書く、2026-10-10）
static volatile int8_t
    ufi_raw_result; // 0 = 待ち、1 = 読めた、-1 = 読めなかった
static uint8_t ufi_raw_key, ufi_raw_asc, ufi_raw_ascq;
static bool ufi_raw_sensed;
static uint16_t ufi_raw_got;
static uint8_t ufi_raw_cdb[12];

// まとめ読み・書き（usbufi_block_io / usbufi_cd_io）の状態。下の「まとめて読む・書く」の節で使う
static void (*ufi_blk_done)(bool ok);
static bool ufi_blk;
static bool
    blk_write; // 頼まれた読み書き（理由を聞いたあとで出し直すため、2026-10-11）
static uint32_t blk_lba;
static uint16_t blk_n, blk_len;
static uint8_t *blk_buf;
static uint8_t blk_retry;
static ufi_dev_t
    *blk_dev; // どの機器への読み書きか（ほかの機器の失敗で取り違えないように）
// 呼び手の置き場が PSRAM のとき（2026-10-23、ユーザー指示: PSRAM を USB の受け場にしない）: SRAM の受け場で区切って読み書きし、
// 1 回ごとに写す。フロッピーは 8 セクタ、光学は 2 セクタずつ（4KB）
#define UFI_BOUNCE 4096u
static uint8_t *ufi_bounce; // 必要になったときだけ SRAM から取る（2026-10-30）
// 【2026-11-28 ユーザー決定】起動時の取り置き（2026-11-13、#78）をやめ、光学・FDD がつながったときに取って最後の 1 台が外れたら返す
// （SPEC_dynload.md §6.3）。4KB が取れなければ 1 セクタぶんで区切って遅く動く（bounce_get）
static uint16_t ufi_bounce_bytes;
static bool bounce_get(uint32_t ss) {
    if (ufi_bounce)
        return ((ufi_bounce_bytes >= ss));
    ufi_bounce = app_alloc_high(UFI_BOUNCE, 4, "ufi bounce");
    if (ufi_bounce) {
        ufi_bounce_bytes = UFI_BOUNCE;
        return true;
    }
    ufi_bounce = app_alloc_high(ss, 4, "ufi bounce");
    if ((!ufi_bounce))
        return false;
    ufi_bounce_bytes = (uint16_t)ss;
    printf("[ufi] no SRAM for the 4 KB bounce buffer: using %lu B (slower)\n",
           (unsigned long)ss);
    return true;
}
static bool any_connected(void);
static uint8_t *bb_user; // 呼び手の置き場の次の位置（NULL = 区切っていない）
static uint32_t bb_left; // 残りのセクタ数
static uint16_t bb_ss;   // 1 セクタの大きさ
static inline bool in_psram(const void *p) {
    const uintptr_t a = (uintptr_t)p;
    return ((((a >= PSRAM_CACHED_BASE) &&
              (a < (PSRAM_CACHED_BASE + PSRAM_SIZE_BYTES))) ||
             ((a >= PSRAM_NOCACHE_BASE) &&
              (a < (PSRAM_NOCACHE_BASE + PSRAM_SIZE_BYTES)))));
}
#define BLK_MINE() (ufi_blk && blk_dev == U)
static void blk_finish(bool ok);

// 頼まれた読み書きの途中で、ドライブが理由の問い合わせ（REQUEST SENSE）へ逸れたとき（2026-10-11）。
// 以前は理由を聞いたあと準備の確認から読み直すだけで、頼み手（usbfat・isofs）へ結果を返さず、ファイラーが「読み込み中」のまま
// 一覧の置き場とファイルの受け場を抱えた（テスト用アプリのローレゾ面が取れなくなった。LS-120 をハブの先につないだとき）。
// 「注意」（媒体が入れ替わった等、キー 06）なら同じ読み書きを 2 回まで出し直し、それ以外は失敗で返す
static bool blk_after_sense(uint8_t key) {
    if (((!BLK_MINE()) ||
         ((ufi_stall_op != UFI_READ10) && (ufi_stall_op != UFI_WRITE10))))
        return false;
    if (((key == 0x06) && (blk_retry < 2))) {
        blk_retry++;
        ufi_next_dst = blk_buf;
        ufi_next_blocks = blk_n;
        ufi_start((blk_write ? UFI_WRITE10 : UFI_READ10), blk_len, blk_lba);
        return true;
    }
    printf("[ufi] %s LBA %lu x %u failed (sense key %02x)\n",
           (blk_write ? "write" : "read"), (unsigned long)blk_lba,
           (unsigned)blk_n, key);
    blk_finish(false);
    return true;
}

static void done_request_sense(bool ok) {
    (void)ok;
    const uint8_t key = ((ufi_data[2] & 0x0F)), asc = ufi_data[12],
                  ascq = ufi_data[13];
    printf(
        "[ufi] sense: key %02x asc %02x ascq %02x -- %s (after command %02x)\n",
        key, asc, ascq, sense_text(key, asc), ufi_stall_op);
    if ((ufi_stall_op ==
         UFI_RAW)) { // 断られた: 理由を渡して終わる（準備の確認へは進まない）
        ufi_raw_key = key;
        ufi_raw_asc = asc;
        ufi_raw_ascq = ascq;
        ufi_raw_sensed = ok;
        ufi_raw_result = -1;
        return;
    }
    // 「メディアが入れ替わった」「注意」は1回読めば消えるので、そのまま先へ進む。
    // 「メディア無し」なら待っても変わらないので、そこで止める。
    if (blk_after_sense(key)) {
        ufi_stalls = 0;
        return;
    }
    if (((key == 0x02) && (asc == 0x3A))) {
        sense_no_media();
        return;
    }
    ufi_nomedia = 0;
    if ((ufi_stalls > UFI_STALL_MAX)) {
        printf("[ufi] giving up\n");
        return;
    }
    if ((key == 0x03)) {
        sense_medium_error();
        return;
    }
    // 【2026-10-10】READ FORMAT CAPACITIES を「エラーなし」のまま断る機器（LS-120 04BB:0301）: 準備の確認からやり直すと
    // また 23h を出して堂々巡りになるので、容量だけ READ CAPACITY で読む
    if (((ufi_stall_op == UFI_READ_FORMAT_CAP) && (key == 0x00))) {
        printf(
            "[ufi] READ FORMAT CAPACITIES is not supported -- trying READ CAPACITY\n");
        ufi_start(UFI_READ_CAPACITY, 8, 0);
        return;
    }
    ufi_start(UFI_TEST_UNIT_READY, 0, 0);
}

static uint32_t be32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}
static uint32_t be24(const uint8_t *p) {
    return (((((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8)) | p[2]));
}

// ほかに選べる書式も出しておく（ドライブが何に対応しているか分かる）
static void print_other_formats(uint8_t list_len) {
    for (unsigned o = 12; (((o + 8) <= ((unsigned)list_len + 4)) && (o < 60));
         (o += 8)) {
        const uint8_t *f = (&ufi_data[o]);
        const uint32_t fb = be32(f);
        const uint32_t fl = be24((f + 5));
        if ((fb && fl))
            printf("[ufi]  also supports %lu x %lu B = %lu KB\n",
                   (unsigned long)fb, (unsigned long)fl,
                   (unsigned long)(((uint64_t)fb * fl) / 1024));
    }
}

// 書式が読めなかった（未フォーマット扱い・容量0）。挿入直後は失敗することがあるので数回やり直す
static void format_unreadable(void) {
    if (((++ufi_fmt_retry) <= UFI_FMT_RETRY_MAX)) {
        printf("[ufi] the format could not be read (%u) -- trying again\n",
               (unsigned)ufi_fmt_retry);
        ufi_pending_op = UFI_READ_FORMAT_CAP;
        ufi_pending_len = 252;
        ufi_pending_lba = 0;
        ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + 1));
        return;
    }
    printf("[ufi] the drive cannot read this disk's format."
           " Re-insert the disk and press '=' to try again\n");
    ufi_fmt_retry = 0;
}

static void done_read_format_cap(bool ok) {
    if (ufi_burst) {
        // 畳みかけ中は書式の判定を待たずに、すぐ読みにいく
        // （このコマンドでモーターが回っているうちに）
        printf("[ufi] burst: reading LBA 0 right away\n");
        ufi_burst = 0;
        ufi_start(UFI_READ10, 512, 0);
        return;
    }
    if ((!ok)) {
        // 【2026-10-10】LS-120（04BB:0301、MATSHITA LS-120 VER5）は 23h を断る（REQUEST SENSE も stall）が、25h には答える。
        // 書式を聞けないときは容量だけ読む（書式が読めない媒体なら、そのあとの READ(10) が asc 31 で失敗する）
        printf("[ufi] READ FORMAT CAPACITIES failed -- trying READ CAPACITY\n");
        ufi_start(UFI_READ_CAPACITY, 8, 0);
        return;
    }
    // 先頭4バイトがヘッダ（[3] が以降の長さ）、続いて8バイトずつの記述子。
    // 最初の1つが「いまの容量」: ブロック数(4、ビッグエンディアン)、
    // 種別([4]: 01=未フォーマット 02=フォーマット済み 03=メディア無し)、
    // ブロック長(3、ビッグエンディアン)。
    const uint8_t list_len = ufi_data[3];
    if ((list_len < 8)) {
        printf("[ufi] no capacity descriptor\n");
        return;
    }
    const uint8_t *d = (&ufi_data[4]);
    const uint32_t blocks = be32(d);
    const uint8_t code = ((d[4] & 0x03));
    const uint32_t blen = be24((d + 5));
    static const char *code_name[4] = {"?", "unformatted", "formatted",
                                       "no media"};
    printf("[ufi] format: %lu blocks x %lu B = %lu KB (%s)\n",
           (unsigned long)blocks, (unsigned long)blen,
           (unsigned long)(((uint64_t)blocks * blen) / 1024), code_name[code]);
    // 【重要】最初の枠の種別コードの意味（UFI 仕様）:
    //   01 = **未フォーマット**（この容量は「フォーマットできる最大値」）
    //   10 = フォーマット済み（いま入っているメディアの容量）
    //   11 = メディア無し
    // つまり 01 は「ドライブがこのディスクの書式を読めていない」という意味で、
    // そのまま読みに行っても `asc 31`（書式が読めない）で失敗する。
    // 書式の検出は挿入直後に失敗することがあるので、数回やり直す。
    if ((code == 3)) {
        printf("[ufi] no media\n");
        ufi_fmt_retry = 0;
        return;
    }
    if ((((code != 2) || (!blocks)) || (!blen))) {
        format_unreadable();
        return;
    }
    ufi_fmt_retry = 0;
    ufi.block_count = blocks;
    ufi.block_size = blen;
    ufi.ready = true;
    print_other_formats(list_len);
}

// ストリーミング再生のまとめ読みが1回終わった（PSRAM の先読みバッファへ）
static void cd_play_chunk_done(bool ok) {
    if ((!ok)) {
        printf("[cd] read failed at LBA %lu -- stopping\n",
               (unsigned long)ufi_lba);
        usbufi_play_stop();
        return;
    }
    if (cd_apptime) {
        cd_stage_n = ufi_blocks;
        cd_stage_done = 0;
        // 受け場へ（PSRAM へはアプリ時間に写す）
    } else {
        cd_w = (((cd_w + ufi_blocks) % CD_BUF_SECTORS));
        cd_fill += ufi_blocks;
    }
    ufi_play_lba += ufi_blocks;
}

static void cd_free_now(uint8_t *buf, uint8_t *stage, uint8_t *jit) {
    if (buf)
        pmem_free(buf);
    if (stage)
        app_free(stage);
    if (jit)
        app_free(jit);
}

static void done_read_cd(bool ok) {
    if (cd_free_pending) { // 止めたあとに終わった再生の読み出し: 黙って捨て、メモリを返す
        cd_free_pending = false;
        cd_free_now(cd_pend_buf, cd_pend_stage, cd_pend_jit);
        cd_pend_buf = ((cd_pend_stage = ((cd_pend_jit = NULL))));
        return;
    }
    if (ufi_play) {
        cd_play_chunk_done(ok);
        return;
    } // ストリーミング再生（PSRAM へまとめ読み）
    if ((!ok)) {
        printf("[cd] READ CD at LBA %lu failed\n", (unsigned long)ufi_lba);
        return;
    }
    ufi.reads_ok++;
    // 音声は 16bit 符号付きリトルエンディアンの L/R 交互。
    // 中身が本当に波形かを、先頭の何サンプルかと振幅で確かめる。
    const int16_t *pcm = (const int16_t *)(const void *)ufi_data;
    int32_t peak = 0;
    for (unsigned i = 0; (i < (CDDA_SECTOR / 2)); (i++)) {
        int32_t v = pcm[i];
        if ((v < 0))
            v = (-v);
        if ((v > peak))
            peak = v;
    }
    printf("[cd] read LBA %lu OK (%lu bytes), peak %ld, first samples:",
           (unsigned long)ufi_lba, (unsigned long)ufi_got, (long)peak);
    for (unsigned i = 0; (i < 8); (i++))
        printf(" %6d", pcm[i]);
    printf("\n");
}

// TOC を覚える（表示とは別に、先に全部なめる）。[0..1] 以降の長さ、8バイトずつ:
// [1] ADR/Control（bit2=1 ならデータ） / [2] トラック番号（0xAA = リードアウト） / [4..7] 開始 LBA
static void toc_store(void) {
    const unsigned len = (((unsigned)((ufi_data[0] << 8) | ufi_data[1]) + 2));
    memset((&ufi_toc), 0, sizeof ufi_toc);
    for (unsigned o = 4; (((o + 8) <= len) && ((o + 8) <= sizeof ufi_data));
         (o += 8)) {
        const uint8_t *t = (&ufi_data[o]);
        if ((t[2] == 0xAA)) {
            ufi_toc.start[ufi_toc.n] = be32((t + 4));
            ufi_toc.valid = true;
            break;
        }
        if ((ufi_toc.n >= UFI_TOC_MAX))
            break;
        if ((!(t[1] & 0x04)))
            ufi_toc.audio[(ufi_toc.n / 8)] |= (uint8_t)(1u << (ufi_toc.n % 8));
        ufi_toc.start[(ufi_toc.n++)] = be32((t + 4));
    }
}

// TOC を1トラック1行で出す（トラックの長さは「次のトラックの開始 - 自分の開始」）
static void toc_print(void) {
    const unsigned len = (((unsigned)((ufi_data[0] << 8) | ufi_data[1]) + 2));
    printf("[cd] TOC: tracks %u..%u\n", ufi_data[2], ufi_data[3]);
    uint32_t prev_lba = 0;
    uint8_t prev_no = 0;
    bool prev_audio = false;
    for (unsigned o = 4; (((o + 8) <= len) && ((o + 8) <= sizeof ufi_data));
         (o += 8)) {
        const uint8_t *t = (&ufi_data[o]);
        const uint8_t ctrl = ((t[1] & 0x0F)), no = t[2];
        const uint32_t lba = be32((t + 4));
        const bool audio = (!(ctrl & 0x04));
        if (prev_no) { // 1つ前のトラックの長さが、ここで確定する
            const uint32_t n = ((lba - prev_lba));
            printf("[cd]  track %2u  %s  LBA %6lu  %6lu sectors  %lu:%02lu\n",
                   prev_no, (prev_audio ? "audio" : "data "),
                   (unsigned long)prev_lba, (unsigned long)n,
                   (unsigned long)((n / 75) / 60),
                   (unsigned long)((n / 75) % 60));
        }
        if ((no == 0xAA)) {
            printf("[cd]  lead-out at LBA %lu (%lu:%02lu total)\n",
                   (unsigned long)lba, (unsigned long)((lba / 75) / 60),
                   (unsigned long)((lba / 75) % 60));
            break;
        }
        prev_no = no;
        prev_lba = lba;
        prev_audio = audio;
    }
}

static void done_read_toc(bool ok) {
    if (ufi_toc_header) { // 1回目（先頭4バイト）: 全体の長さが分かったので、ちょうどの長さで読み直す
        ufi_toc_header = false;
        if (ok) {
            unsigned total =
                (((unsigned)((ufi_data[0] << 8) | ufi_data[1]) + 2));
            if ((total > ufi_toc_want))
                total = ufi_toc_want;
            if ((total > 4)) {
                ufi_toc_exact = true;
                ufi_start(UFI_READ_TOC, (uint16_t)total, 0);
                return;
            }
        }
    }
    const bool quiet = ufi_toc_quiet;
    ufi_toc_quiet = false;
    if ((!ok)) {
        if ((!quiet))
            printf("[cd] READ TOC failed\n");
        return;
    }
    toc_store();
    if ((!quiet)) {
        toc_print();
        return;
    }
    if (ufi_toc.valid) {
        unsigned na = 0;
        for (unsigned i = 0; (i < ufi_toc.n); (i++))
            na += (((ufi_toc.audio[(i / 8)] >> (i % 8)) & 1u));
        printf("[cd] TOC read: %u tracks (%u audio, %u data)\n", ufi_toc.n, na,
               (ufi_toc.n - na));
    }
}

static void done_mode_sense10(bool ok) {
    if ((!ok)) {
        printf("[ufi] MODE SENSE failed\n");
        return;
    }
    printf("[ufi] mode: medium type %02x, write %s\n", ufi_data[2],
           ((ufi_data[3] & 0x80) ? "protected" : "enabled"));
    const uint8_t *pg = (&ufi_data[8]);
    if (((pg[0] & 0x3F) == UFI_PAGE_FLEXIBLE))
        printf("[ufi]  %u heads, %u sectors/track, %u B/sector, %u cylinders\n",
               pg[4], pg[5], (unsigned)((pg[6] << 8) | pg[7]),
               (unsigned)((pg[8] << 8) | pg[9]));
}

static void done_mode_select10(bool ok) {
    printf("[ufi] MODE SELECT %s\n", (ok ? "accepted" : "refused"));
    if (ok) {
        ufi.block_count = ufi_forced_blocks;
        ufi.block_size = ufi_forced_bps;
        ufi.ready = true;
        printf("[ufi] forced 1.44MB. Press ')' to read sector 0\n");
    }
}

static void done_prevent_allow(bool ok) {
    printf("[ufi] medium %s %s\n", (ufi_spin ? "locked" : "unlocked"),
           (ok ? "OK" : "failed"));
    if ((ok && ufi_spin)) { // ロックできたら、すぐ読みにいく
        printf("[ufi] trying a read while it is locked\n");
        ufi_start(UFI_READ10, 512, 0);
    }
}

static void done_rezero(bool ok) {
    printf("[ufi] REZERO (head to track 0) %s\n", (ok ? "OK" : "failed"));
}

static void done_seek10(bool ok) {
    printf("[ufi] SEEK to LBA %lu %s\n", (unsigned long)ufi_lba,
           (ok ? "OK" : "failed"));
}

static void done_verify10(bool ok) {
    printf("[ufi] VERIFY LBA %lu %s\n", (unsigned long)ufi_lba,
           (ok ? "OK" : "failed"));
}

static void done_start_stop(bool ok) {
    if ((ufi_spin ==
         2)) { // 取り出した: 媒体は無くなったので、準備の確認へは進まない
        printf("[ufi] eject %s\n", (ok ? "accepted" : "refused"));
        if (ok) {
            ufi.ready = false;
            ufi_toc.valid = false;
            ufi_toc.n = 0;
        }
        ufi_spin = 1;
        return;
    }
    printf("[ufi] spin up %s\n", (ok ? "accepted" : "refused"));
    ufi_start(UFI_TEST_UNIT_READY, 0, 0);
}

static void done_read_capacity(bool ok) {
    if ((!ok)) {
        printf("[ufi] READ CAPACITY failed\n");
        return;
    }
    // 最後の LBA（4バイト、ビッグエンディアン）とブック長
    ufi.block_count = be32((&ufi_data[0]));
    ufi.block_count += 1; // 「最後の LBA」なので +1
    ufi.block_size = be32((&ufi_data[4]));
    ufi.ready = true;
    printf(
        "[ufi] media: %lu blocks x %lu B = %lu KB\n",
        (unsigned long)ufi.block_count, (unsigned long)ufi.block_size,
        (unsigned long)(((uint64_t)ufi.block_count * ufi.block_size) / 1024));
    // 光学ドライブなら、続けて TOC を黙って読む（音声トラックへ READ(10) を出さないため）
    ufi_toc.valid = false;
    if (ufi_atapi) {
        ufi_toc_quiet = true;
        ufi_pending_op = UFI_READ_TOC;
        ufi_pending_len = 512;
        ufi_pending_lba = 0;
        ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + 1));
    }
}

// 読めたセクタの先頭16バイトを、16進と文字で出す
static void print_sector_head(void) {
    printf("[ufi] read LBA %lu OK:", (unsigned long)ufi_lba);
    for (unsigned k = 0; (k < 16); (k++))
        printf(" %02x", ufi_data[k]);
    printf("  \"");
    for (unsigned k = 0; (k < 16); (k++))
        putchar((((ufi_data[k] >= 0x20) && (ufi_data[k] < 0x7F))
                     ? (char)ufi_data[k]
                     : '.'));
    printf("\"\n");
}

// ---- まとめて読む・書く（2026-10-04、usbfat から FAT12 の読み書きに使う）----
// 終わったら ufi_blk_done を呼ぶ。1台ずつ・1回ずつ（usbfat が順に出す）。状態の変数は done_request_sense の前に置いた

// 区切った読み書きの次の 1 回を出す（usbufi_block_io / usbufi_cd_io と、終わった 1 回の blk_finish から）
static void bb_issue(void) {
    uint32_t n = ((ufi_bounce_bytes / bb_ss));
    if ((n > bb_left))
        n = bb_left;
    if (blk_write)
        render_qmi_copy(ufi_bounce, bb_user,
                        (n * bb_ss)); // 呼び手の置き場（PSRAM）から受け場へ
    blk_n = (uint16_t)n;
    blk_len = (uint16_t)(n * bb_ss);
    blk_buf = ufi_bounce;
    blk_retry = 0;
    ufi_next_dst = ufi_bounce;
    ufi_next_blocks = blk_n;
    ufi_start((blk_write ? UFI_WRITE10 : UFI_READ10), blk_len, blk_lba);
}

static void blk_finish(bool ok) {
    if (bb_user) { // 区切って読み書きしている
        if (ok) {
            if ((!blk_write))
                render_qmi_copy(bb_user, ufi_bounce,
                                blk_len); // 受け場から呼び手の置き場（PSRAM）へ
            bb_user += blk_len;
            bb_left -= blk_n;
            blk_lba += blk_n;
            if (bb_left) {
                bb_issue();
                return;
            }
        }
        bb_user = NULL;
    }
    ufi_blk = false;
    void (*done)(bool) = ufi_blk_done;
    ufi_blk_done = NULL;
    if (done)
        done(ok);
}

static void done_write10(bool ok) {
    if (ufi_blk) {
        blk_finish(ok);
        return;
    }
    printf("[ufi] write LBA %lu %s\n", (unsigned long)ufi_lba,
           (ok ? "OK" : "failed"));
}

static void done_read10(bool ok) {
    if (ufi_blk) {
        blk_finish(ok);
        return;
    }
    if (ufi_iso) { // ISO9660 解析のための読み出し
        usbiso_sector_ready(ufi_data, ok);
        return;
    }
    if (ufi_fat) { // FAT 解析のための読み出し
        usbmsc_fat_sector_ready(ufi_data, ok);
        return;
    }
    if (ufi_hammer) {
        if ((--ufi_hammer)) {
            if (ok) {
                printf("[ufi] read OK while hammering!\n");
                ufi_hammer = 0;
            } else {
                ufi_start(UFI_READ10, 512, 0);
                return;
            }
        } else {
            printf("[ufi] hammering finished (%s)\n",
                   (ok ? "read OK" : "still failing"));
        }
    }
    if (ok) {
        ufi.reads_ok++;
        print_sector_head();
    } else {
        ufi.reads_fail++;
        printf("[ufi] read LBA %lu failed\n", (unsigned long)ufi_lba);
    }
}

// ---- そのまま送ったコマンド（2026-10-10）----
static void done_raw(bool ok) {
    ufi_raw_sensed = false;
    ufi_raw_got = (uint16_t)ufi_got;
    ufi_raw_result = ((
        ok ? 1
           : -1)); // CSW の失敗は REQUEST SENSE を経て done_request_sense で終える。ここの失敗は転送の失敗
}

static const struct {
    uint8_t op;
    void (*fn)(bool ok);
} done_tbl[] = {
    {UFI_RAW, done_raw},
    {UFI_TEST_UNIT_READY, done_test_unit_ready},
    {UFI_INQUIRY, done_inquiry},
    {UFI_REQUEST_SENSE, done_request_sense},
    {UFI_READ_FORMAT_CAP, done_read_format_cap},
    {UFI_READ_CD, done_read_cd},
    {UFI_READ_TOC, done_read_toc},
    {UFI_MODE_SENSE10, done_mode_sense10},
    {UFI_MODE_SELECT10, done_mode_select10},
    {UFI_PREVENT_ALLOW, done_prevent_allow},
    {UFI_REZERO, done_rezero},
    {UFI_SEEK10, done_seek10},
    {UFI_VERIFY10, done_verify10},
    {UFI_START_STOP, done_start_stop},
    {UFI_READ_CAPACITY, done_read_capacity},
    {UFI_READ10, done_read10},
    {UFI_WRITE10, done_write10},
};

// 呼び出し元（転送の完了）へ展開させない。-O3 だと展開されて呼び出し元が膨らむ（冷たい経路なので速さは要らない）
static void __attribute__((noinline)) ufi_finish(bool ok) {
    ufi_state = ST_IDLE;
    // 頼まれた読み書きの途中で、ほかのコマンド（理由の問い合わせ）が失敗・時間切れになった: 頼み手へ失敗を返す（2026-10-11）
    if (((((!ok) && BLK_MINE()) && (ufi_op != UFI_READ10)) &&
         (ufi_op != UFI_WRITE10))) {
        printf(
            "[ufi] %s LBA %lu x %u failed (command %02x on the way failed)\n",
            (blk_write ? "write" : "read"), (unsigned long)blk_lba,
            (unsigned)blk_n, ufi_op);
        blk_finish(false);
        return;
    }
    for (unsigned i = 0; (i < (sizeof done_tbl / sizeof done_tbl[0])); (i++))
        if ((done_tbl[i].op == ufi_op)) {
            done_tbl[i].fn(ok);
            return;
        }
}

// ---- 各段の進行 ----
static bool ufi_send_status(void); // 前方宣言

static void ufi_halt_done(tuh_xfer_t *xfer) {
    if ((!sel_addr(xfer->daddr)))
        return; // どの機器への制御転送だったか（5e）
    // 【重要】**`hcd_edpt_clear_stall()` は呼んではいけない。**
    // RP2040/RP2350 の HCD では中身が `panic("hcd_clear_stall")` だけの未実装で、
    // 呼ぶとその場で停止する（実機でウォッチドッグ再起動になった）。
    // 機器側の HALT は上の標準要求で解除でき、ホスト側のデータトグルは
    // 次の転送を張り直すときに DATA0 から始まるので、実用上はこれで足りる。
    if ((xfer->result != XFER_RESULT_SUCCESS))
        printf("[ufi] could not clear the halt on ep %02x\n", ufi_halt_ep);
    ufi_send_status(); // どちらにせよ CSW を読みにいく
}

// ---- 時間切れからの立て直し（2026-10-03、積み残し 5c）----
// 以前は打ち切るだけで、出した転送がハードウェアに残り、TinyUSB の使用中の印も立ったままだった。
// 次のコマンドはドライブに受け取られず（ドライブは前のコマンドを抱えている）、データ段は「使用中」で出せず、
// あとから古い転送の完了が届くと `Can't continue xfer on inactive ep 81` で panic して再起動した。
// 手順: (1) 出している転送をハードウェアと TinyUSB の両方から取り下げる
//       (2) BOT のリセット手順（仕様 5.3.4 Reset Recovery）:
//           Bulk-Only Mass Storage Reset（クラス要求 0xFF）-> bulk IN の HALT 解除 -> bulk OUT の HALT 解除
//       (3) 元のコマンドを失敗として返す（解析や再生の呼び出し元へ）
// 立て直しの間は ST_RESET なので、外からのコマンドは「busy」で断られる。
static void ufi_reset_next(void);

static void ufi_reset_cb(tuh_xfer_t *xfer) {
    if ((!sel_addr(xfer->daddr)))
        return; // どの機器への制御転送だったか（5e）
    if ((ufi_state != ST_RESET))
        return;
    if ((xfer->result != XFER_RESULT_SUCCESS))
        printf("[ufi]  reset step %u did not succeed (result %u)\n",
               ufi_reset_step, xfer->result);
    ufi_reset_step++;
    ufi_reset_next();
}

static void ufi_reset_next(void) {
    ufi_reset_retry_at = 0;
    if ((ufi_reset_step >= 3)) {
        printf("[ufi] reset recovery done (%lu so far)\n",
               (unsigned long)ufi_resets);
        ufi_finish(false); // 元のコマンドは失敗
        return;
    }
    if ((ufi_reset_step == 0)) {
        ufi_req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_CLASS,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0xFF, // Bulk-Only Mass Storage Reset
            .wValue = 0,
            .wIndex = tu_htole16(ufi.itf_num),
            .wLength = 0,
        };
    } else {
        ufi_req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = TUSB_REQ_CLEAR_FEATURE,
            .wValue = 0, // ENDPOINT_HALT
            .wIndex =
                tu_htole16(((ufi_reset_step == 1) ? ufi.ep_in : ufi.ep_out)),
            .wLength = 0,
        };
    }
    tuh_xfer_t xfer = {.daddr = ufi.daddr,
                       .ep_addr = 0,
                       .setup = (&ufi_req),
                       .buffer = NULL,
                       .complete_cb = ufi_reset_cb,
                       .user_data = 0};
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    ufi_stage_at_ms = now;
    // 塞がっていたのは失敗ではない（プロジェクトの決まり）。間をおいて出し直す
    if ((!tuh_control_xfer((&xfer))))
        ufi_reset_retry_at = ((now + UFI_BUSY_RETRY_MS));
}

static void ufi_recover(const char *why) {
    printf("[ufi] %s -- cancelling the transfers and resetting the drive\n",
           why);
    ufi_halt_retry_at = 0;
    if (ufi.ep_in)
        usbkbd_cancel_xfer(ufi.daddr, ufi.ep_in);
    if (ufi.ep_out)
        usbkbd_cancel_xfer(ufi.daddr, ufi.ep_out);
    if (ufi.ep_int)
        usbkbd_cancel_xfer(ufi.daddr, ufi.ep_int);
    ufi_resets++;
    if ((!ufi_bot)) {
        ufi_finish(false);
        return;
    } // CBI（フロッピー）は取り下げだけ
    ufi_state = ST_RESET;
    ufi_reset_step = 0;
    ufi_reset_next();
}

// エンドポイントが止まっているかを聞く（標準要求 GET_STATUS、bit0 = HALT）。
// 止まっていれば解除してから、止まっていなければそのまま CSW を読む
static void ufi_clear_halt(uint8_t ep_addr);

static void ufi_check_halt_done(tuh_xfer_t *xfer) {
    if ((!sel_addr(xfer->daddr)))
        return; // どの機器への制御転送だったか（5e）
    if ((ufi_state != ST_DATA))
        return;
    if (((xfer->result == XFER_RESULT_SUCCESS) &&
         (!(ufi_ep_status[0] & 0x01)))) {
        ufi_send_status(); // 止まっていない -> そのまま CSW
        return;
    }
    ufi_clear_halt(
        ufi_halt_ep); // 止まっている（または聞けなかった）-> 解除する
}

static void ufi_check_halt(uint8_t ep_addr) {
    ufi_halt_ep = ep_addr;
    ufi_halt_checking = true;
    ufi_halt_retry_at = 0;
    ufi_req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_IN},
        .bRequest = TUSB_REQ_GET_STATUS,
        .wValue = 0,
        .wIndex = tu_htole16(ep_addr),
        .wLength = tu_htole16(2),
    };
    ufi_ep_status[0] = ((ufi_ep_status[1] = 0));
    tuh_xfer_t xfer = {.daddr = ufi.daddr,
                       .ep_addr = 0,
                       .setup = (&ufi_req),
                       .buffer = ufi_ep_status,
                       .complete_cb = ufi_check_halt_done,
                       .user_data = 0};
    if ((!tuh_control_xfer((&xfer))))
        ufi_halt_retry_at =
            ((to_ms_since_boot(get_absolute_time()) + UFI_BUSY_RETRY_MS));
}

// エンドポイントの HALT を解除する（標準要求 CLEAR_FEATURE(ENDPOINT_HALT)）
static void ufi_clear_halt(uint8_t ep_addr) {
    ufi_halt_ep = ep_addr;
    ufi_halt_checking = false;
    ufi_halt_retry_at = 0;
    ufi_req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_OUT},
        .bRequest = TUSB_REQ_CLEAR_FEATURE,
        .wValue = tu_htole16(0), // 0 = ENDPOINT_HALT
        .wIndex = tu_htole16(ep_addr),
        .wLength = 0,
    };
    tuh_xfer_t xfer = {.daddr = ufi.daddr,
                       .ep_addr = 0,
                       .setup = (&ufi_req),
                       .buffer = NULL,
                       .complete_cb = ufi_halt_done,
                       .user_data = 0};
    // 【2026-10-03】塞がっていたのは失敗ではない（プロジェクトの決まり）。間をおいて出し直す。
    // 以前は失敗にしていて、メディアを認識した直後の TOC の自動読み出しが、ほかの機器の
    // 制御転送と重なっただけで失敗していた（実機で発生）。待ちの上限は段の時間切れ（3秒）が見る。
    if ((!tuh_control_xfer((&xfer))))
        ufi_halt_retry_at =
            ((to_ms_since_boot(get_absolute_time()) + UFI_BUSY_RETRY_MS));
}

static bool ufi_send_status(void) {
    ufi_state = ST_STATUS;
    if (ufi_bot) { // BOT の完了は 13バイトの CSW
        ufi_stage_at_ms = to_ms_since_boot(get_absolute_time());
        if ((!usbh_edpt_xfer(ufi.daddr, ufi.ep_in, bot_csw, sizeof bot_csw))) {
            printf("[ufi] could not read the CSW\n");
            ufi_finish(false);
            return false;
        }
        return true;
    }
    if ((!ufi.ep_int)) {
        ufi_finish(true);
        return true;
    } // 割り込みなしの CBI
    ufi_stage_at_ms = to_ms_since_boot(get_absolute_time());
    if ((!usbh_edpt_xfer(ufi.daddr, ufi.ep_int, ufi_status, 2))) {
        printf("[ufi] could not start the status stage\n");
        ufi_finish(false);
        return false;
    }
    return true;
}

static void ufi_recover(const char *why);
// 【2026-10-05】フラッシュに置く関数の印（キー・アプリ時間・テスト用アプリからだけ呼ばれるもの: 状態の表示・試験のコマンド・
// CD の再生の開始・一覧の入口）。USB の完了コールバックで動く部分は SRAM に残す。リンカの .text.flashcold*
#define USBUFI_COLD __attribute__((section(".text.flashcold.usbufi"), noinline))
static void play_feed_audio(void);
static bool ufi_send_data(void) {
    if ((!ufi_data_len))
        return ufi_send_status();
    ufi_state = ST_DATA;
    // 【重要】方向を取り違えないこと。`MODE SELECT` のようにデータを**渡す**コマンドは
    // bulk OUT へ出す。IN へ出すと当然いつまでも完了しない（実機で固まった）。
    const uint8_t ep = ((ufi_data_out ? ufi.ep_out : ufi.ep_in));
    if ((!ep)) {
        printf("[ufi] no bulk %s endpoint\n", (ufi_data_out ? "OUT" : "IN"));
        ufi_finish(false);
        return false;
    }
    ufi_stage_at_ms = to_ms_since_boot(get_absolute_time());
    if ((!usbh_edpt_xfer(ufi.daddr, ep, ufi_dst, ufi_data_len))) {
        // 開始できないまま黙って戻ると、状態機械が ST_DATA のまま固まる
        printf("[ufi] could not start the data stage on ep %02x (%u bytes)\n",
               ep, (unsigned)ufi_data_len);
        ufi_finish(false);
        return false;
    }
    return true;
}

static void ufi_cmd_done(tuh_xfer_t *xfer) {
    if ((!sel_addr(xfer->daddr)))
        return; // どの機器への制御転送だったか（5e）
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        // 【重要】CBI では、コマンドを受けられない状態の機器が **ADSC を STALL してよい**
        // と決められている（仕様 4.1）。ホストは間をおいて出し直す。
        // フロッピーは挿入直後にメディアを認識しているので、しばらく STALL が続く。
        ufi_state = ST_IDLE;
        if (((xfer->result == XFER_RESULT_STALLED) &&
             ((++ufi_stalls) <= UFI_STALL_MAX))) {
            // 【重要】CBI ではコマンドが STALL されたら、**`REQUEST SENSE` で理由を聞く**のが
            // 正しい手順（仕様 4.1）。ただ同じコマンドを出し直しても状態は変わらない。
            // `REQUEST SENSE` そのものが STALL したときだけ、間をおいて出し直す。
            if ((ufi_op != UFI_REQUEST_SENSE)) {
                ufi_stall_op = ufi_op; // 何が STALL したか覚えておく
                ufi_pending_op = UFI_REQUEST_SENSE;
                ufi_pending_len = 18;
                ufi_pending_lba = 0;
            } else {
                if (((ufi_stalls == 1) || ((ufi_stalls % 10) == 0)))
                    printf("[ufi] REQUEST SENSE also stalled (%u)\n",
                           (unsigned)ufi_stalls);
                ufi_pending_op = UFI_REQUEST_SENSE;
                ufi_pending_len = 18;
                ufi_pending_lba = 0;
            }
            ufi_probe_at_ms =
                ((to_ms_since_boot(get_absolute_time()) + UFI_STALL_RETRY_MS));
            return;
        }
        if (BLK_MINE()) {
            ufi_state = ST_IDLE;
            blk_finish(false);
        } // 頼まれた読み書きは失敗で返す（2026-10-11）
        printf(
            "[ufi] command %02x rejected: %s (setup %02x %02x %04x %04x %04x)\n",
            ufi_op,
            ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"),
            ufi_req.bmRequestType, ufi_req.bRequest, ufi_req.wValue,
            ufi_req.wIndex, ufi_req.wLength);
        return;
    }
    ufi_stalls = 0;
    ufi_send_data();
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

// 出すとドライブが固まるコマンドを断る（上の TOC の説明）。断ったら失敗として返して true
static bool refuse_hang(uint8_t op, uint32_t lba) {
    if ((!((((op == UFI_READ10) && ufi_atapi) && ufi_lba_is_audio(lba)) ||
           ((op == UFI_READ_CD) && ufi_lba_is_data(lba)))))
        return false;
    printf(
        "[ufi] LBA %lu is in %s track -- not sending %s (it hangs the drive)\n",
        (unsigned long)lba, ((op == UFI_READ10) ? "an audio" : "a data"),
        ((op == UFI_READ10) ? "READ(10)" : "READ CD"));
    ufi_op = op;
    ufi_lba = lba;
    ufi_next_dst = NULL;
    ufi_next_blocks = 0;
    ufi_finish(false);
    return true;
}

// コマンドブロック（12バイト）を組み立てる。READ TOC は2回に分けて読むので、データ長が変わることがある
static uint16_t build_cdb(uint8_t op, uint16_t data_len, uint32_t lba) {
    memset(ufi_cmd, 0, sizeof ufi_cmd);
    ufi_cmd[0] = op;
    switch (op) {
    case UFI_READ10:
    case UFI_WRITE10: { // ブロック数は ufi_next_blocks（無ければ 1）
        put_be32((&ufi_cmd[2]), lba);
        const uint16_t nblk = ((ufi_next_blocks ? ufi_next_blocks : 1));
        ufi_cmd[7] = (uint8_t)(nblk >> 8);
        ufi_cmd[8] = (uint8_t)nblk;
        break;
    }
    case UFI_REQUEST_SENSE:
    case UFI_INQUIRY:
        ufi_cmd[4] = (uint8_t)data_len;
        break;
    case UFI_START_STOP: // bit0 Start（1=回す、0=止める）、bit1 LoEj（0=排出しない）
    case UFI_PREVENT_ALLOW: // 1=取り出し禁止（ロック）
        ufi_cmd[4] =
            (((ufi_spin == 2)
                  ? 0x02
                  : (ufi_spin ? 0x01 : 0x00))); // 取り出しは Start=0・LoEj=1
        break;
    case UFI_SEEK10:
    case UFI_VERIFY10:
        put_be32((&ufi_cmd[2]), lba);
        if ((op == UFI_VERIFY10)) {
            ufi_cmd[7] = 0;
            ufi_cmd[8] = 1;
        }
        break;
    case UFI_READ_CD: {
        // [1] bit2-4 = 期待するセクタ種別（001 = CD-DA）
        // [2..5] 開始 LBA（ビッグエンディアン） / [6..8] 読むセクタ数
        // [9] 返してほしい内容（bit4 = ユーザーデータ 2352バイト）
        ufi_cmd[1] = 0x04; // 001b << 2 = CD-DA
        put_be32((&ufi_cmd[2]), lba);
        const uint16_t nblk = ((ufi_next_blocks ? ufi_next_blocks : 1));
        ufi_cmd[6] = 0;
        ufi_cmd[7] = (uint8_t)(nblk >> 8);
        ufi_cmd[8] = (uint8_t)nblk;
        ufi_cmd[9] = 0x10; // ユーザーデータを返す
        break;
    }
    case UFI_READ_TOC:
        if (((!ufi_toc_exact) && (data_len > 4))) {
            ufi_toc_want = data_len;
            ufi_toc_header = true;
            data_len = 4;
        }
        ufi_toc_exact = false;
        ufi_cmd[1] = 0x00; // 位置は LBA で返してもらう（MSF ではなく）
        ufi_cmd[2] = 0x00; // 書式 0 = TOC
        ufi_cmd[6] = 0x00; // 0 = 全トラック
        ufi_cmd[7] = (uint8_t)(data_len >> 8);
        ufi_cmd[8] = (uint8_t)data_len;
        break;
    case UFI_MODE_SENSE10:
        ufi_cmd[2] = UFI_PAGE_FLEXIBLE; // ページ 05h を聞く
        ufi_cmd[7] = (uint8_t)(data_len >> 8);
        ufi_cmd[8] = (uint8_t)data_len;
        break;
    case UFI_MODE_SELECT10:
        ufi_cmd[1] = 0x10; // PF=1（ページ形式で渡す）
        ufi_cmd[7] = (uint8_t)(data_len >> 8);
        ufi_cmd[8] = (uint8_t)data_len;
        break;
    case UFI_READ_FORMAT_CAP:
        ufi_cmd[7] = (uint8_t)(data_len >> 8);
        ufi_cmd[8] = (uint8_t)data_len;
        break;
    case UFI_RAW:
        memcpy(ufi_cmd, ufi_raw_cdb, sizeof ufi_raw_cdb);
        break;
    default:
        break;
    }
    return data_len;
}

// 【BOT】コマンドは **31バイトの CBW** を bulk OUT へ流す（制御転送は使わない）。
//   [0..3] 署名 'USBC' / [4..7] タグ / [8..11] データ長 /
//   [12] 方向(0x80=IN) / [13] LUN / [14] コマンド長 / [15..] コマンド本体
static void send_cbw(uint16_t data_len) {
    memset(bot_cbw, 0, sizeof bot_cbw);
    bot_cbw[0] = 'U';
    bot_cbw[1] = 'S';
    bot_cbw[2] = 'B';
    bot_cbw[3] = 'C';
    const uint32_t tag = (bot_tag++);
    bot_cbw[4] = (uint8_t)tag;
    bot_cbw[5] = (uint8_t)(tag >> 8);
    bot_cbw[6] = (uint8_t)(tag >> 16);
    bot_cbw[7] = (uint8_t)(tag >> 24);
    bot_cbw[8] = (uint8_t)data_len;
    bot_cbw[9] = (uint8_t)(data_len >> 8);
    bot_cbw[12] = ((ufi_data_out ? 0x00 : 0x80));
    bot_cbw[13] = 0; // LUN
    const unsigned cmd_len = UFI_CMD_LEN;
    bot_cbw[14] = (uint8_t)cmd_len;
    memcpy((&bot_cbw[15]), ufi_cmd, cmd_len);
    ufi_stage_at_ms = to_ms_since_boot(get_absolute_time());
    if ((!usbh_edpt_xfer(ufi.daddr, ufi.ep_out, bot_cbw, sizeof bot_cbw))) {
        printf("[ufi] could not send the CBW\n");
        ufi_state = ST_IDLE;
    }
}

// 【CBI】コマンドは制御転送 ADSC で送る。塞がっていたら諦めず、少し待って出し直す
static void send_adsc(uint8_t op, uint16_t data_len, uint32_t lba) {
    ufi_req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                              .type = TUSB_REQ_TYPE_CLASS,
                              .direction = TUSB_DIR_OUT},
        .bRequest = 0x00, // ADSC
        .wValue = 0,
        .wIndex = tu_htole16(ufi.itf_num),
        .wLength = tu_htole16(UFI_CMD_LEN),
    };
    tuh_xfer_t xfer = {.daddr = ufi.daddr,
                       .ep_addr = 0,
                       .setup = (&ufi_req),
                       .buffer = ufi_cmd,
                       .complete_cb = ufi_cmd_done,
                       .user_data = 0};
    if ((!tuh_control_xfer((&xfer)))) {
        ufi_state = ST_IDLE;
        ufi_pending_op = op;
        ufi_pending_len = data_len;
        ufi_pending_lba = lba;
        ufi_probe_at_ms =
            ((to_ms_since_boot(get_absolute_time()) + UFI_BUSY_RETRY_MS));
    }
}

// UFI のコマンドを1つ出す
// ほかの機器が共有の受け場を使っている（動作中で、受け先が受け場）
static bool shared_busy(void) {
    return (((((shared_owner && (shared_owner != U)) &&
               shared_owner->info.connected) &&
              (shared_owner->state != ST_IDLE)) &&
             (shared_owner->dst == ufi_shared)));
}

// ほかの機器の列挙の最中か（2026-10-23）。最後に機器がつながってから 3 秒は、CD・FDD のコマンドを出さずに預かる。
// 列挙の制御転送と CD のバルクの読み出しが重なると、機器記述子の読み出しが「成功・0 バイト」で返り、TinyUSB は受け場に残った
// 前の中身を記述子として読んで、ハブに機器用の番地（3）を配り hub_data の外へ書いた（CD ドライブのハブの先のドックが載らなかった）。
// epx の裏読みも同じ時間を避けている（usbhw.c の EPX_ATTACH_GUARD_MS）。SETUP からの 200ms は見ない（CBI はコマンドが制御転送）
#define UFI_ENUM_GUARD_MS 3000u
static bool enum_guard(void) {
    const uint32_t at = usblog_attach_ms;
    return ((at && ((to_ms_since_boot(get_absolute_time()) - at) <
                    UFI_ENUM_GUARD_MS)));
}
volatile uint32_t usbufi_enum_deferrals;

static void ufi_start(uint8_t op, uint16_t data_len, uint32_t lba) {
    if ((!ufi.connected))
        return;
    if (refuse_hang(op, lba))
        return;
    if (enum_guard()) { // ほかの機器の列挙の最中: 預かって 20ms ごとに出し直す（issue_pending）
        usbufi_enum_deferrals++;
        ufi_pending_op = op;
        ufi_pending_len = data_len;
        ufi_pending_lba = lba;
        ufi_pending_dst = ufi_next_dst;
        ufi_pending_blocks = ufi_next_blocks;
        ufi_next_dst = NULL;
        ufi_next_blocks = 0;
        ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + 20u));
        return;
    }
    if (((!ufi_next_dst) &&
         shared_busy())) { // 受け場が塞がっている: 少し後で出し直す（issue_pending）
        shared_waits++;
        ufi_pending_op = op;
        ufi_pending_len = data_len;
        ufi_pending_lba = lba;
        ufi_pending_dst = NULL;
        ufi_pending_blocks = 0;
        ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + 2u));
        return;
    }
    data_len = build_cdb(op, data_len, lba);
    ufi_op = op;
    ufi_blocks = ((
        ((((op == UFI_READ_CD) || (op == UFI_READ10)) || (op == UFI_WRITE10)) &&
         ufi_next_blocks)
            ? ufi_next_blocks
            : 1));
    ufi_dst = ((ufi_next_dst ? ufi_next_dst : ufi_data));
    if ((ufi_dst == ufi_shared))
        shared_owner = U;
    ufi_next_dst = NULL;
    ufi_next_blocks = 0;
    ufi_data_len = data_len;
    ufi_data_out = (((op == UFI_MODE_SELECT10) || (op == UFI_WRITE10)));
    ufi_lba = lba;
    ufi_state = ST_CMD;
    if (ufi_bot)
        send_cbw(data_len);
    else
        send_adsc(op, data_len, lba);
}

// ---- TinyUSB のクラスドライバとしての受け口 ----
bool usbufi_drv_init(void) {
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        dev_reset((&ufi_devs[i]));
    return true;
}
bool usbufi_drv_deinit(void) {
    return true;
}

// エンドポイントを開く（bulk IN/OUT と、あれば割り込み IN）。bulk の IN と OUT が揃わなければ false
static bool open_endpoints(uint8_t daddr, tusb_desc_interface_t const *itf,
                           uint16_t max_len) {
    const uint8_t *p = (((const uint8_t *)itf + itf->bLength));
    const uint8_t *end = (((const uint8_t *)itf + max_len));
    // 【2026-11-05】先に両方の端点があるか調べ、揃ってから開く。光学ドライブの
    // USB-ATAPI ブリッジは alt 0 が bulk OUT だけ、alt 1/2 が OUT+IN なので、
    // alt 0 で OUT を開いてしまうと alt 1 の open が「既に開いている」で失敗する。
    const tusb_desc_endpoint_t *ep_in = NULL, *ep_out = NULL, *ep_int = NULL;
    while ((((p + 2) <= end) && (p[1] != TUSB_DESC_INTERFACE))) {
        if ((p[1] == TUSB_DESC_ENDPOINT)) {
            const tusb_desc_endpoint_t *ep = (const tusb_desc_endpoint_t *)p;
            if ((ep->bmAttributes.xfer == TUSB_XFER_BULK)) {
                if ((ep->bEndpointAddress & TUSB_DIR_IN_MASK))
                    ep_in = ep;
                else
                    ep_out = ep;
            } else if ((ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT)) {
                ep_int = ep;
            }
        }
        if ((!p[0]))
            break;
        p += p[0];
    }
    if (((!ep_in) || (!ep_out)))
        return false;
    if ((!tuh_edpt_open(daddr, ep_out)))
        return false;
    if ((!tuh_edpt_open(daddr, ep_in)))
        return false;
    if ((ep_int && (!tuh_edpt_open(daddr, ep_int))))
        return false;
    ufi.ep_in = ep_in->bEndpointAddress;
    ufi.ep_out = ep_out->bEndpointAddress;
    ufi.ep_int = ((ep_int ? ep_int->bEndpointAddress : 0));
    return true;
}

// 同じインタフェース番号の alternate setting の中で、bulk IN と bulk OUT が揃うものを探す。
// TinyUSB は alt 0 だけを open に渡すので、光学ドライブのブリッジ（alt 0 は OUT だけ）は
// ここで alt 1 を見つけて端点を開き、あとで SET_INTERFACE する（2026-11-05）。
static const tusb_desc_interface_t *
find_bulk_alt(const tusb_desc_interface_t *itf, uint16_t max_len,
              uint16_t *len_out) {
    const uint8_t *start = (const uint8_t *)itf;
    const uint8_t *end = ((start + max_len));
    const uint8_t num = itf->bInterfaceNumber;
    for (const uint8_t *p = start; ((p + 2) <= end);) {
        const uint8_t bl = p[0];
        if ((bl < 2))
            break;
        if (((p[1] == TUSB_DESC_INTERFACE) && ((p + 8) < end))) {
            const tusb_desc_interface_t *i2 = (const tusb_desc_interface_t *)p;
            if ((i2->bInterfaceNumber == num)) {
                const uint8_t *q = ((p + i2->bLength));
                bool in = false, out = false;
                while ((((q + 2) <= end) && (q[1] != TUSB_DESC_INTERFACE))) {
                    if (((q[1] == TUSB_DESC_ENDPOINT) && (q[0] >= 7))) {
                        const tusb_desc_endpoint_t *ep =
                            (const tusb_desc_endpoint_t *)q;
                        if ((ep->bmAttributes.xfer == TUSB_XFER_BULK)) {
                            if ((ep->bEndpointAddress & TUSB_DIR_IN_MASK))
                                in = true;
                            else
                                out = true;
                        }
                    }
                    if ((!q[0]))
                        break;
                    q += q[0];
                }
                if ((in && out)) {
                    *len_out = (uint16_t)(end - p);
                    return i2;
                }
            }
        }
        p += bl;
    }
    return NULL;
}

// このインタフェース（alt を含む）の記述子の塊の長さ。0.21.0 のクラスドライバの open は
// 「消費した長さ」を返す約束なので、次のインタフェースの手前までを返す（2026-11-30）。
static uint16_t interface_block_len(const tusb_desc_interface_t *itf,
                                    uint16_t max_len) {
    const uint8_t *start = (const uint8_t *)itf;
    const uint8_t *end = ((start + max_len));
    const uint8_t num = itf->bInterfaceNumber;
    const uint8_t *p = ((start + (itf->bLength ? itf->bLength : 9u)));
    while ((((p + 2) <= end) && (p[0] >= 2u))) {
        if ((p[1] == TUSB_DESC_INTERFACE)) {
            const tusb_desc_interface_t *i2 = (const tusb_desc_interface_t *)p;
            if ((i2->bInterfaceNumber != num))
                break;
        }
        p += p[0];
    }
    return (uint16_t)(p - start);
}

uint16_t usbufi_drv_open(uint8_t rhport, uint8_t daddr,
                         tusb_desc_interface_t const *itf, uint16_t max_len) {
    (void)rhport;
    // 【2026-10-10】クラスをベンダー独自（FF）と名乗るが、中身は大容量記憶の機器（VID:PID で見分ける）。
    // I-O DATA の USB の LS-120（04BB:0301）: bulk OUT・bulk IN・2 バイトの割り込み IN（= CBI の状態の通知の大きさ）なので、
    // CBI（割り込みあり）で話すとみなす。コマンドは UFI（フロッピー）と同じ 12 バイトの形で通じる。
    // SFF-8070i（05）とすると、こちらでは「光学ドライブ」として扱い、TOC（43h）などを送ってしまうので UFI（04）にする
    static const struct {
        uint16_t vid, pid;
        uint8_t sub, pro;
    } quirk[] = {
        {0x04BB, 0x0301, UFI_SUBCLASS, UFI_PROTO_CBI_INT},
        // 2026-11-05: 05AB:0200（USB-ATAPI ブリッジ）は class FF・alt 1 に bulk OUT/IN を持つが、
        // 標準 BOT の CSW を返さない（署名が 00 00 00 00）。掴むと UFI の時間切れで
        // ほかの機器まで落ちるため、quirk には入れない。ベンダー独自プロトコルの資料が要る。
    };
    uint8_t sub = itf->bInterfaceSubClass, pro = itf->bInterfaceProtocol;
    bool quirky = false;
    if ((itf->bInterfaceClass == TUSB_CLASS_VENDOR_SPECIFIC)) {
        uint16_t vid = 0, pid = 0;
        tuh_vid_pid_get(daddr, (&vid), (&pid));
        bool hit = false;
        for (unsigned i = 0; (i < (sizeof quirk / sizeof quirk[0])); (i++))
            if (((quirk[i].vid == vid) && (quirk[i].pid == pid))) {
                sub = quirk[i].sub;
                pro = quirk[i].pro;
                hit = true;
            }
        if ((!hit))
            return 0;
        quirky = true;
    } else if ((itf->bInterfaceClass != TUSB_CLASS_MSC))
        return 0;
    // TinyUSB の MSC は 06(SCSI) しか受け付けないので、それ以外をこちらで拾う。
    // 04=UFI(フロッピー) / 02=MMC-5(ATAPI、CD/DVD) / 05=SFF-8070i
    if ((((sub != UFI_SUBCLASS) && (sub != ATAPI_SUBCLASS)) &&
         (sub != SFF8070_SUBCLASS)))
        return 0;
    if ((((pro != PROTO_BOT) && (pro != UFI_PROTO_CBI)) &&
         (pro != UFI_PROTO_CBI_INT)))
        return 0;
    // 【重要・2026-10-03】「1台だけ扱う」の確認より前に、共有の状態（ufi_bot など）を書き換えないこと。
    // 以前は先に ufi_bot を書いていたので、FDD（CBI）を扱っているところへ光学ドライブ（BOT）が
    // 列挙されると、FDD へのコマンドが CBW として送られ、FDD が固まった（実機で発生）。
    // 【2026-11-05】同じ daddr を alt 0 のあとに alt 1/2 でも open しに来るので、
    // すでに引き受けていれば二重に枠を取らない。
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if ((ufi_devs[i].info.connected && (ufi_devs[i].info.daddr == daddr)))
            return 0;
    // 【2026-10-04】空いている枠を探す（UFI_MAX 台まで同時に扱う）
    unsigned slot = UFI_MAX;
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if ((!ufi_devs[i].info.connected)) {
            slot = i;
            break;
        }
    if ((slot == UFI_MAX)) {
        printf("[ufi] already %u drives in use -- ignoring addr=%u\n",
               (unsigned)UFI_MAX, daddr);
        return 0;
    }
    U = (&ufi_devs[slot]);
    dev_reset(U);
    U->slow =
        quirky; // LS-120: 回り始めとシークが遅い（最初の READ(10) の状態の知らせが 3 秒で来なかった）
    ufi_bot = ((pro == PROTO_BOT));

    ufi.daddr = daddr;
    ufi.itf_num = itf->bInterfaceNumber;
    tuh_vid_pid_get(daddr, (&ufi.vid), (&ufi.pid));
    ufi.ep_in = ((ufi.ep_out = ((ufi.ep_int = 0))));
    // alt 0 が bulk OUT だけの機器（光学ブリッジ）は、bulk IN/OUT が揃う alt を選ぶ
    uint16_t alt_len = 0;
    const tusb_desc_interface_t *use = find_bulk_alt(itf, max_len, (&alt_len));
    if ((!use))
        return 0;
    ufi_alt = use->bAlternateSetting;
    if ((!open_endpoints(daddr, use, alt_len)))
        return 0;
    ufi.connected = true;
    static const char *sub_name[6] = {"?", "RBC",          "MMC-5 (ATAPI)",
                                      "?", "UFI (floppy)", "SFF-8070i"};
    printf(
        "[ufi] %s over %s: VID=%04X PID=%04X itf=%u, bulk IN %02x OUT %02x, int IN %02x\n",
        ((sub < 6) ? sub_name[sub] : "?"), (ufi_bot ? "BOT" : "CBI"), ufi.vid,
        ufi.pid, ufi.itf_num, ufi.ep_in, ufi.ep_out, ufi.ep_int);
    ufi_atapi = (((sub == ATAPI_SUBCLASS) || (sub == SFF8070_SUBCLASS)));
    (void)bounce_get((
        ufi_atapi
            ? 2048u
            : 512u)); // 受け場はつながったときに取る（2026-11-28。取れなければ読み書きのときにもう一度）
    return interface_block_len(itf, max_len);
}

bool usbufi_drv_set_config(uint8_t daddr, uint8_t itf_num) {
    if ((!sel_addr(daddr))) {
        usbh_driver_set_config_complete(daddr, itf_num);
        return true;
    }
    // 【重要】ここで**すぐに制御転送を出してはいけない**。列挙の制御転送がまだ走っており、
    // 出そうとしても「塞がっている」と断られる（実機で `command 00 was not accepted`）。
    // 列挙を先に進めさせ、こちらは `usbufi_task()` から間をおいて出す。
    usbh_driver_set_config_complete(daddr, itf_num);
    ufi_retry = 0;
    ufi_alt_pending = ((ufi_alt != 0));
    ufi_alt_sent = false;
    ufi_alt_retry_at = 0;
    ufi_probe_at_ms = ((to_ms_since_boot(get_absolute_time()) + UFI_SETTLE_MS));
    return true;
}

// 【BOT】CBW を送り終えた
static void bot_cbw_done(xfer_result_t result) {
    if ((result != XFER_RESULT_SUCCESS)) {
        printf("[ufi] the CBW was not accepted\n");
        ufi_state = ST_IDLE;
        return;
    }
    ufi_send_data();
}

// 【BOT】データ段が終わった
static void bot_data_done(uint8_t ep_addr, xfer_result_t result, uint32_t len) {
    if ((result != XFER_RESULT_SUCCESS)) {
        // 【重要】BOT では、要求した長さより短いデータしか無いとき
        // **機器がエンドポイントを STALL する**ことがある（仕様どおりの振る舞い）。
        // そのままだと CSW が読めないので、**HALT を解除してから**読みにいく。
        printf(
            "[ufi] data stage on ep %02x: %s (%lu bytes) -- clearing the halt\n",
            ep_addr, ((result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"),
            (unsigned long)len);
        ufi_clear_halt(ep_addr);
        return;
    }
    ufi_got = (uint32_t)len;
    // 【重要・BOT 仕様 Case 5】要求した長さより実データが短いとき、機器は
    // データ段のあと**エンドポイントを STALL したまま CSW を待たせる**ことがある。
    // 短いパケットで転送が終わるので、こちらは STALL に気づけない。
    // 【訂正・2026-10-03】以前は「解除は halt していなくても無害」として先回りで解除していたが、
    // **無害ではない**。CLEAR_FEATURE(ENDPOINT_HALT) は止まっていなくても機器のデータトグルを
    // DATA0 に戻すので、止まっていない機器だと CSW が DATA0 で来て、DATA1 を待つホストが受け取れない。
    // 実機: 音楽 CD の TOC ではドライブが止まる（解除が要る）が、データ CD の TOC では止まらず、
    // 先回りの解除のせいで CSW が永久に来なかった。→ GET_STATUS で止まっているかを聞き、
    // 止まっているときだけ解除する（仕様どおりの手順）。
    if ((len < ufi_data_len)) {
        ufi_check_halt(ep_addr);
        return;
    }
    ufi_send_status();
}

// 【BOT】CSW が届いた。[0..3] 署名 'USBS' / [4..7] タグ / [8..11] 残り / [12] 状態(0=成功)
static void bot_csw_done(xfer_result_t result) {
    const bool sig_ok = ((
        (((bot_csw[0] == 'U') && (bot_csw[1] == 'S')) && (bot_csw[2] == 'B')) &&
        (bot_csw[3] == 'S')));
    const bool ok =
        ((((result == XFER_RESULT_SUCCESS) && sig_ok) && (bot_csw[12] == 0)));
    if ((!ok)) {
        if ((result != XFER_RESULT_SUCCESS))
            printf("[ufi] command %02x: the CSW did not arrive\n", ufi_op);
        else if ((!sig_ok))
            printf(
                "[ufi] command %02x: bad CSW signature %02x %02x %02x %02x\n",
                ufi_op, bot_csw[0], bot_csw[1], bot_csw[2], bot_csw[3]);
        else
            printf("[ufi] command %02x -> CSW status %02x (residue %u)\n",
                   ufi_op, bot_csw[12],
                   (unsigned)((bot_csw[8] | (bot_csw[9] << 8)) |
                              (bot_csw[10] << 16)));
        // 【重要】BOT で失敗したら **REQUEST SENSE で理由を聞く**。
        // CSW の状態バイトは「失敗した」しか言わない。
        if ((ufi_op != UFI_REQUEST_SENSE)) {
            ufi_stall_op = ufi_op;
            ufi_state = ST_IDLE;
            ufi_start(UFI_REQUEST_SENSE, 18, 0);
            return;
        }
    }
    ufi_finish(ok);
}

// 【CBI】データ段と完了（割り込み IN の2バイト）
static void cbi_xfer(uint8_t ep_addr, xfer_result_t result, uint32_t len) {
    if (((ufi_state == ST_DATA) &&
         ((ep_addr == ufi.ep_in) || (ep_addr == ufi.ep_out)))) {
        if ((result != XFER_RESULT_SUCCESS)) {
            printf("[ufi] data stage on ep %02x failed (%s), %lu bytes\n",
                   ep_addr,
                   ((result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"),
                   (unsigned long)len);
            ufi_finish(false);
            return;
        }
        ufi_send_status();
        return;
    }
    if (((ufi_state == ST_STATUS) && (ep_addr == ufi.ep_int))) {
        // 【重要】**UFI 機器の割り込みデータは「状態バイト」ではなく `ASC` と `ASCQ`**。
        // 一般の CBI 機器（bStatus のビット）とは意味が違う（CBI 仕様）。
        // 成功は ASC=0 かつ ASCQ=0。ここを一般 CBI として読んでいたため、
        // 失敗を成功と誤認していた（実機で MODE SELECT が通ったように見えた）。
        const bool ok =
            ((((result == XFER_RESULT_SUCCESS) && (ufi_status[0] == 0)) &&
              (ufi_status[1] == 0)));
        if (((!ok) && (result == XFER_RESULT_SUCCESS)))
            printf("[ufi] command %02x -> asc %02x ascq %02x\n", ufi_op,
                   ufi_status[0], ufi_status[1]);
        ufi_finish(ok);
    }
}

bool usbufi_drv_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                        uint32_t len) {
    if ((!sel_addr(daddr)))
        return false;
    if ((!ufi_bot)) {
        cbi_xfer(ep_addr, result, len);
        return true;
    }
    if (((ufi_state == ST_CMD) && (ep_addr == ufi.ep_out)))
        bot_cbw_done(result);
    else if (((ufi_state == ST_DATA) &&
              ((ep_addr == ufi.ep_in) || (ep_addr == ufi.ep_out))))
        bot_data_done(ep_addr, result, len);
    else if (((ufi_state == ST_STATUS) && (ep_addr == ufi.ep_in)))
        bot_csw_done(result);
    return true;
}

void usbufi_drv_close(uint8_t daddr) {
    if ((!sel_addr(daddr)))
        return;
    printf("[ufi] drive removed (addr=%u)\n", daddr);
    if (ufi_blk) {
        ufi_blk = false;
        ufi_blk_done = NULL;
        bb_user = NULL;
    }
    usbfat_device_gone(daddr); // FAT の読み書きの途中なら取りやめる
    if (ufi_atapi)
        isofs_device_gone(); // ISO9660 の一覧・読み出しの途中なら取りやめる
    if (ufi_atapi)
        usbufi_play_stop(); // 再生していたら止める
    if ((ufi_atapi &&
         cd_free_pending)) { // 読み出しの完了はもう来ない: 残しておいたメモリを返す
        cd_free_pending = false;
        cd_free_now(cd_pend_buf, cd_pend_stage, cd_pend_jit);
        cd_pend_buf = ((cd_pend_stage = ((cd_pend_jit = NULL))));
    }
    memset((&ufi), 0, sizeof ufi);
    memset((&ufi_toc), 0, sizeof ufi_toc);
    ufi_state = ST_IDLE;
    ufi_reset_retry_at = 0;
    ufi_halt_retry_at = 0;
    usbufi_release(); // 最後の 1 台なら受け場を返す（2026-11-28）
}

// 【2026-11-28】アプリ側のクラスドライバの表（UFI / ECM / MIDI）と usbh_app_driver_get_cb は src/input/usbapp.c へ移した。
// この .c は常駐コードの区画（SPEC_dynload.md）で、表がここにあると TinyUSB からの呼び出しがいつもフラッシュの元へ行くため。
// 表から呼ばれる受け口は usbufi_drv_*（公開。外からの呼び出しは区画の跳び台を通る）

// ドライブの自動判別を迂回して「1.44MB の書式」を教える。
// パラメータは **ヘッダ8バイト + フレキシブルディスクのページ32バイト = 40バイト**。
// ページの中身（UFI 仕様の 05h）:
//   転送速度 500kbps、ヘッド2、18セクタ/トラック、512B/セクタ、80シリンダ、回転数300
// 書式を指定する。kind: 0=1.44MB(512B) 1=1.2MB(1024B/セクタ) 2=1.2MB(512B) 3=720KB
USBUFI_COLD void usbufi_force_format(uint8_t kind) {
    if ((!sel_kind(false))) {
        printf("[ufi] no floppy drive\n");
        return;
    }
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return;
    }
    uint8_t medium = UFI_MEDIUM_1440K;
    uint8_t heads = 2, spt = 18;
    uint16_t bps = 512, cyl = 80, rate = 500;
    uint32_t blocks = 2880;
    const char *name = "1.44MB";
    switch (kind) {
    case 1:
        medium = UFI_MEDIUM_1200K;
        spt = 8;
        bps = 1024;
        cyl = 77;
        rate = 500;
        blocks = 1232;
        name = "1.2MB (1024 B/sector, Japanese 2HD)";
        break;
    case 2:
        medium = UFI_MEDIUM_1200K;
        spt = 15;
        bps = 512;
        cyl = 80;
        rate = 500;
        blocks = 2400;
        name = "1.2MB (512 B/sector)";
        break;
    case 3:
        medium = UFI_MEDIUM_720K;
        spt = 9;
        bps = 512;
        cyl = 80;
        rate = 250;
        blocks = 1440;
        name = "720KB";
        break;
    default:
        break;
    }
    if (shared_busy()) {
        printf("[ufi] busy (the other drive)\n");
        return;
    }
    memset(ufi_data, 0, 40);
    ufi_data[2] = medium;
    uint8_t *pg = (&ufi_data[8]);
    pg[0] = UFI_PAGE_FLEXIBLE;
    pg[1] = 0x1E;
    pg[2] = (uint8_t)(rate >> 8);
    pg[3] = (uint8_t)rate;
    pg[4] = heads;
    pg[5] = spt;
    pg[6] = (uint8_t)(bps >> 8);
    pg[7] = (uint8_t)bps;
    pg[8] = (uint8_t)(cyl >> 8);
    pg[9] = (uint8_t)cyl;
    pg[30] = 0x01;
    pg[31] = 0x2C; // 300 rpm
    ufi_forced_blocks = blocks;
    ufi_forced_bps = bps;
    printf("[ufi] telling the drive this is %s\n", name);
    ufi_start(UFI_MODE_SELECT10, 40, 0);
}

USBUFI_COLD void usbufi_force_1440(void) {
    if ((!sel_kind(false))) {
        printf("[ufi] no floppy drive\n");
        return;
    }
    if (((ufi_state != ST_IDLE) || shared_busy())) {
        printf("[ufi] busy\n");
        return;
    }
    memset(ufi_data, 0, 40);
    // ヘッダ（送るときはデータ長 0、メディア種別だけ意味を持つ）
    ufi_data[2] = UFI_MEDIUM_1440K;
    // ページ
    uint8_t *pg = (&ufi_data[8]);
    pg[0] = UFI_PAGE_FLEXIBLE;
    pg[1] = 0x1E; // ページ長 30
    pg[2] = 0x01;
    pg[3] = 0xF4; // 転送速度 500 kbps
    pg[4] = 2;    // ヘッド数
    pg[5] = 18;   // セクタ/トラック
    pg[6] = 0x02;
    pg[7] = 0x00; // 512 B/セクタ
    pg[8] = 0x00;
    pg[9] = 80; // シリンダ数
    pg[30] = 0x01;
    pg[31] = 0x2C; // 回転数 300 rpm
    usbufi_force_format(0);
}

// いまドライブが認識している書式を聞く（読み取りのみ）
USBUFI_COLD void usbufi_mode_sense(void) {
    if ((!sel_kind(false))) {
        printf("[ufi] no floppy drive\n");
        return;
    }
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return;
    }
    ufi_start(UFI_MODE_SENSE10, 40, 0);
}

// 【切り分け用】準備状態を無視して、指定のコマンドを1つだけ出す。
// 「書式が読めない」の判定に関係なく、ドライブが何を返すかを直接見るため。
USBUFI_COLD void usbufi_force(uint8_t what, uint32_t lba) {
    // 10〜12 は光学ドライブ（ISO の入口・TOC・音声セクタ）、それ以外はフロッピーの操作
    const bool cd = (((what >= 10) && (what <= 12)));
    if ((!sel_kind(cd))) {
        printf("[ufi] no %s drive\n", (cd ? "optical" : "floppy"));
        return;
    }
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return;
    }
    ufi_stalls = 0;
    // 手で出す読み出しは結果を表示する。直前の ISO / FAT の解析の印が残っていると、
    // 読めたセクタが解析のほうへ渡って何も表示されなかった（2026-10-03 に気づいた、前からの不具合）
    ufi_iso = ((ufi_fat = false));
    switch (what) {
    case 0:
        printf("[ufi] REZERO UNIT\n");
        ufi_start(UFI_REZERO, 0, 0);
        break;
    case 8:
        printf("[ufi] PREVENT MEDIUM REMOVAL (lock) then read\n");
        ufi_spin = 1;
        ufi_start(UFI_PREVENT_ALLOW, 0, 0);
        break;
    case 9:
        printf("[ufi] ALLOW MEDIUM REMOVAL (unlock)\n");
        ufi_spin = 0;
        ufi_start(UFI_PREVENT_ALLOW, 0, 0);
        break;
    case 4:
        printf("[ufi] START STOP UNIT: spin up\n");
        ufi_spin = 1;
        ufi_start(UFI_START_STOP, 0, 0);
        break;
    case 5:
        printf("[ufi] START STOP UNIT: spin down\n");
        ufi_spin = 0;
        ufi_start(UFI_START_STOP, 0, 0);
        break;
    case 13:
        printf("[ufi] START STOP UNIT: eject\n");
        ufi_spin = 2;
        ufi_start(UFI_START_STOP, 0, 0);
        break;
    case 1:
        printf("[ufi] SEEK to LBA %lu\n", (unsigned long)lba);
        ufi_start(UFI_SEEK10, 0, lba);
        break;
    case 2:
        printf("[ufi] VERIFY LBA %lu\n", (unsigned long)lba);
        ufi_start(UFI_VERIFY10, 0, lba);
        break;
    case 12:
        printf("[cd] reading audio sector at LBA %lu\n", (unsigned long)lba);
        ufi_start(UFI_READ_CD, CDDA_SECTOR, lba);
        break;
    case 11:
        printf("[cd] reading the table of contents\n");
        ufi_start(UFI_READ_TOC, 512, 0);
        break;
    case 10:
        printf("[ufi] reading LBA 16 (the ISO9660 volume descriptor)\n");
        ufi_start(UFI_READ10,
                  (uint16_t)(ufi.block_size ? ufi.block_size : 2048), 16);
        break;
    case 7:
        // 【切り分け】READ を連打して、モーターが回り続ける状態を作る。
        // 耳で「回っているか」を確かめてもらうため。
        printf("[ufi] hammering READ for a while -- listen to the motor\n");
        ufi_hammer = 40;
        ufi_start(UFI_READ10, 512, 0);
        break;
    case 6:
        // モーターが回っている間に読み切る。待ちは一切挟まない
        printf(
            "[ufi] burst: TEST UNIT READY -> READ FORMAT CAPACITIES -> READ\n");
        ufi_burst = 1;
        ufi_start(UFI_READ_FORMAT_CAP, 252, 0);
        break;
    default:
        printf("[ufi] forced READ of LBA %lu (ignoring the format check)\n",
               (unsigned long)lba);
        ufi_start(UFI_READ10, (uint16_t)(ufi.block_size ? ufi.block_size : 512),
                  lba);
        break;
    }
}

// FAT 解析からの読み出し要求。読めたら `usbmsc_fat_sector_ready()` を呼ぶ
static bool ufi_fat_read(uint32_t lba) {
    if ((!sel_kind(false)))
        return false; // FAT はフロッピー
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return false;
    }
    ufi_fat = true;
    ufi_start(UFI_READ10, 512, lba);
    return true;
}

// フロッピーをまとめて読む・書く（usbfat から）。512 B/セクタのフロッピーで、何もしていないときだけ
bool usbufi_block_ready(uint8_t *daddr) {
    if ((((((!sel_kind(false)) || (!ufi.ready)) || (ufi.block_size != 512u)) ||
          (ufi_state != ST_IDLE)) ||
         (ufi_pending_op != 0xFF)))
        return false;
    if (daddr)
        *daddr = ufi.daddr;
    return true;
}

bool usbufi_block_io(bool write, uint32_t lba, uint32_t n, uint8_t *buf,
                     void (*done)(bool ok)) {
    if ((((((!n) || (n > 127u)) || (!sel_kind(false))) ||
          (ufi_state != ST_IDLE)) ||
         (ufi_pending_op != 0xFF)))
        return false; // データ長は 16 ビット
    ufi_iso = ((ufi_fat = false));
    ufi_blk = true;
    ufi_blk_done = done;
    blk_write = write;
    blk_lba = lba;
    blk_n = (uint16_t)n;
    blk_len = (uint16_t)(n * 512u);
    blk_buf = buf;
    blk_retry = 0;
    blk_dev = U;
    if (in_psram(buf)) {
        if ((!bounce_get(512u))) {
            ufi_blk = false;
            ufi_blk_done = NULL;
            return false;
        }
        bb_user = buf;
        bb_left = n;
        bb_ss = 512u;
        bb_issue();
        return true;
    }
    bb_user = NULL;
    ufi_next_dst = buf;
    ufi_next_blocks = (uint16_t)n;
    ufi_start((write ? UFI_WRITE10 : UFI_READ10), (uint16_t)(n * 512u), lba);
    return true;
}

// 光学ドライブのデータのセクタ（2048 B）をまとめて読む（2026-10-05、isofs から）。何もしていないときだけ。
// 音声トラックへは出さない（ドライブが固まる。ufi_start の見張りが断る）
bool usbufi_cd_ready(void) {
    return (((((sel_kind(true) && ufi.ready) && (ufi.block_size == 2048u)) &&
              (ufi_state == ST_IDLE)) &&
             (ufi_pending_op == 0xFF)));
}

bool usbufi_cd_io(uint32_t lba, uint32_t n, uint8_t *buf,
                  void (*done)(bool ok)) {
    if ((((!n) || (n > 31u)) || (!usbufi_cd_ready())))
        return false; // データ長は 16 ビット（2048 x 31）
    ufi_iso = ((ufi_fat = false));
    ufi_blk = true;
    ufi_blk_done = done;
    blk_write = false;
    blk_lba = lba;
    blk_n = (uint16_t)n;
    blk_len = (uint16_t)(n * 2048u);
    blk_buf = buf;
    blk_retry = 0;
    blk_dev = U;
    if (in_psram(buf)) {
        if ((!bounce_get(2048u))) {
            ufi_blk = false;
            ufi_blk_done = NULL;
            return false;
        }
        bb_user = buf;
        bb_left = n;
        bb_ss = 2048u;
        bb_issue();
        return true;
    }
    bb_user = NULL;
    ufi_next_dst = buf;
    ufi_next_blocks = (uint16_t)n;
    ufi_start(UFI_READ10, (uint16_t)(n * 2048u), lba);
    return true;
}

// フロッピーの FAT を読んで一覧する
USBUFI_COLD void usbufi_fat_open(void) {
    if ((!sel_kind(false))) {
        printf("[ufi] no floppy drive\n");
        return;
    }
    ufi_iso = false;
    ufi_fat = false;
    usbmsc_fat_open_with(ufi_fat_read);
}

// ISO9660 解析からの読み出し要求
static bool ufi_iso_read(uint32_t lba) {
    if ((!sel_kind(true)))
        return false; // ISO9660 は光学ドライブ
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return false;
    }
    ufi_iso = true;
    ufi_start(UFI_READ10, (uint16_t)(ufi.block_size ? ufi.block_size : 2048),
              lba);
    return true;
}

// 光学メディアの ISO9660 を読んで一覧する
USBUFI_COLD void usbufi_iso_open(void) {
    if ((!sel_kind(true))) {
        printf("[ufi] no optical drive\n");
        return;
    }
    if ((!ufi.ready)) {
        printf("[ufi] the drive is not ready yet\n");
        return;
    }
    ufi_fat = false;
    ufi_iso = false;
    usbiso_open(ufi_iso_read, ufi.block_size);
}

// 【2026-12-05、監査 M2-24】始められなかったとき、取った先読み（PSRAM 数 MB）と受け場を返す
// （残したままにしていた。次の再生でまた使うが、それまで PSRAM を塞いでいた）
static void cd_play_abort(void) {
    if (((cd_buf || cd_stage) || cd_jit))
        cd_free_now(cd_buf, cd_stage, cd_jit);
    cd_buf = NULL;
    cd_stage = NULL;
    cd_jit = NULL;
}

// オーディオCD のトラックを流す
USBUFI_COLD void usbufi_play(uint32_t lba, uint32_t sectors) {
    if ((!sel_kind(true))) {
        printf("[cd] no optical drive\n");
        return;
    }
    if ((ufi_state != ST_IDLE)) {
        printf("[cd] busy\n");
        return;
    }
    if ((!cd_buf)) {
        size_t largest = pmem_free_largest();
        if (cd_apptime) { // 4MiB の空きのうち、exFAT・NTFS がもう使っている分は引く（両方を一緒に使えるよう。2026-10-09）
            const unsigned long fsb = fs_psram_bytes();
            const size_t keep =
                (((fsb < CD_KEEP_FREE_APPTIME) ? (CD_KEEP_FREE_APPTIME - fsb)
                                               : 0u));
            largest = (((largest > keep) ? (largest - keep) : 0u));
        }
        cd_sectors = (uint32_t)(largest / CDDA_SECTOR);
        if ((cd_sectors > CD_BUF_MAX))
            cd_sectors = CD_BUF_MAX;
        if ((cd_sectors >= (cd_apptime ? CD_BUF_MIN_APPTIME : CD_BUF_MIN)))
            cd_buf = pmem_alloc(((size_t)cd_sectors * CDDA_SECTOR), 32,
                                VMEM_PLANE, "cd buffer");
        if ((cd_buf && (!cd_apptime)))
            printf("[cd] buffer: %lu sectors (%lu s)\n",
                   (unsigned long)cd_sectors,
                   (unsigned long)(cd_sectors / 75u));
    }
    if ((!cd_buf)) {
        printf("[cd] no room in PSRAM for the buffer\n");
        return;
    }
    if (ufi_lba_is_data(
            lba)) { // 【2026-10-05】データのトラックを音声として読むとドライブが固まる
        printf("[cd] LBA %lu is in a data track -- not playing it\n",
               (unsigned long)lba);
        cd_play_abort();
        return;
    }
    if ((!sectors)) { // 0 = ディスクの終わりまで（最初のデータトラックの手前か、リードアウト）
        if ((!ufi_toc.valid)) {
            printf("[cd] TOC unknown -- read the TOC first\n");
            cd_play_abort();
            return;
        }
        uint32_t end = ufi_toc.start[ufi_toc.n]; // リードアウト
        for (unsigned t = 0; (t < ufi_toc.n); (t++))
            if (((ufi_toc.start[t] > lba) &&
                 (!(ufi_toc.audio[(t / 8)] & (1u << (t % 8)))))) {
                end = ufi_toc.start[t];
                break;
            }
        if ((end <= lba)) {
            printf("[cd] nothing to play after LBA %lu\n", (unsigned long)lba);
            cd_play_abort();
            return;
        }
        sectors = ((end - lba));
    }
    ufi_play_lba = lba;
    ufi_play_end = ((lba + sectors));
    ufi_play_sectors = 0;
    ufi_play_report_sec = 0;
    ufi_play_report_frames = 0;
    cd_w = ((cd_r = ((cd_fill = 0))));
    cd_dry_warned = false;
    // 【重要・2026-09-26】ドライブから取れるのは **約64 KB/s** が上限
    //（TinyUSB の RP2040/RP2350 ホストはバルクをインタラプト EP のハードで実装しており、
    //  シングルバッファ・1フレーム1パケット = 64 B/ms）。CD の等速 176.4 KB/s には届かない。
    // そこで **先に PSRAM へ貯めてから鳴らす**。貯めるのに再生時間の約2.8倍かかる。
    // 【2026-10-04】epx で読めば約 830 KB/s で等速を上回るので、10秒分だけ貯めて鳴らし始め、あとは鳴らしながら読む
    uint32_t want = CD_BUF_SECTORS;
    if (((want > (CD_BUF_SECTORS / 2u)) && cd_apptime))
        want =
            ((CD_BUF_SECTORS / 2u)); // 先読みが小さいとき: 半分貯めたら鳴らす
    cd_target = (((sectors < want) ? sectors : want));
    cd_buffering = true;
    ufi_play_report_ms = to_ms_since_boot(get_absolute_time());
    ufi_play = true;
    if ((!cd_apptime))
        printf(
            "[cd] reading LBA %lu for %lu sectors (%lu:%02lu) -- buffering %lu sectors first\n",
            (unsigned long)lba, (unsigned long)sectors,
            (unsigned long)((sectors / 75) / 60),
            (unsigned long)((sectors / 75) % 60), (unsigned long)cd_target);
}

// ファイラーから: トラック（lba から sectors）を、PSRAM にアプリ時間にだけ触る作りで鳴らす。だめなら理由
const char *usbufi_play_track(uint32_t lba, uint32_t sectors) {
    if (ufi_play)
        return "already playing";
    if (cd_free_pending)
        return "the drive is busy"; // 前の再生の読み出しがまだ終わっていない
    if ((!sel_kind(true)))
        return "no optical drive";
    if ((ufi_state != ST_IDLE))
        return "the drive is busy";
    if (ufi_lba_is_data(lba))
        return "that is a data track";
    if ((audio_voice_count() == 0))
        return "no audio"; // F ボードなど音源の無い基板
    cd_stage = app_alloc((CD_STAGE_SECTORS * CDDA_SECTOR), 4, "cd stage");
    cd_jit = app_alloc((CD_JIT_SECTORS * CDDA_SECTOR), 4, "cd jitter");
    if (((!cd_stage) || (!cd_jit))) {
        // USB の機器が多い構成では SRAM のアプリ作業領域が断片化し、8 + 8 セクタ（37,632 B）の
        // 連続した空きが無いことがある（2026-12-01、CD の再生で「メモリが足りません」）。
        // ファイラーの一覧（約 36KB）を返してもらい、それでも足りなければコンパクションで
        // 連続した空きを作ってから取り直す。ファイラーは一覧をあとで読み直す。
        (void)app_sram_reclaim();
        if ((!cd_stage))
            cd_stage =
                app_alloc((CD_STAGE_SECTORS * CDDA_SECTOR), 4, "cd stage");
        if ((!cd_jit))
            cd_jit = app_alloc((CD_JIT_SECTORS * CDDA_SECTOR), 4, "cd jitter");
        if (((!cd_stage) || (!cd_jit))) {
            // 取れていない分だけを頼む（片方は取れていることがある。監査 M2-24）
            const size_t need =
                ((((!cd_stage) ? ((size_t)CD_STAGE_SECTORS * CDDA_SECTOR) : 0u) +
                  ((!cd_jit) ? ((size_t)CD_JIT_SECTORS * CDDA_SECTOR) : 0u)));
            // 【2026-12-04、監査 H2-17】ファイラーのタスクは usb_lock を持ったままここへ来る。
            // コンパクションはミューテックスを持っている間は断る（vmem.c）ので、一度手放して
            // 頼み、取り直したら、その間に状態が変わっていないか確かめる
            const unsigned held = usb_unlock_all();
            (void)vmem_compact_request(need);
            usb_relock(held);
            if (((((ufi_play || cd_free_pending) || (!sel_kind(true))) ||
                  (ufi_state != ST_IDLE)))) {
                if (cd_stage)
                    app_free(cd_stage);
                if (cd_jit)
                    app_free(cd_jit);
                cd_stage = ((cd_jit = NULL));
                return "the drive is busy";
            }
            if ((!cd_stage))
                cd_stage =
                    app_alloc((CD_STAGE_SECTORS * CDDA_SECTOR), 4, "cd stage");
            if ((!cd_jit))
                cd_jit =
                    app_alloc((CD_JIT_SECTORS * CDDA_SECTOR), 4, "cd jitter");
        }
    }
    if (((cd_stage && cd_jit) && (!cd_tap)))
        cd_tap = pmem_alloc((CD_TAP_FRAMES * 4u), 4, VMEM_PLANE, "cd tap");
    if (((!cd_stage) || (!cd_jit))) {
        if (cd_stage)
            app_free(cd_stage);
        if (cd_jit)
            app_free(cd_jit);
        cd_stage = ((cd_jit = NULL));
        return "no memory for the audio buffers";
    }
    cd_stage_n = 0;
    cd_stage_done = 0;
    cd_jit_r = 0;
    cd_jit_fill = 0;
    cd_tap_w = ((cd_tap_n = 0));
    cd_apptime = true;
    audio_log_quiet =
        true; // 音源のログも出さない（UART で約 1ms 待たされ、表示と取り合う）
    cd_play_start = lba;
    cd_play_total = sectors;
    usbufi_play(lba, sectors);
    if ((!ufi_play)) { // 始められなかった（PSRAM が無いなど）
        app_free(cd_stage);
        app_free(cd_jit);
        cd_stage = ((cd_jit = NULL));
        cd_apptime = false;
        audio_log_quiet = false;
        return "could not start (no PSRAM for the buffer?)";
    }
    return NULL;
}

// アプリ時間に毎フレーム（ファイラーから）: 受け場 -> PSRAM の先読み、PSRAM -> SRAM の溜め。残り時間を見ながら
void usbufi_play_app_time(void) {
    if (((!ufi_play) || (!cd_apptime)))
        return;
    // 1セクタ（2352 B、約 40µs）ずつ、残り時間を見ながら写す。写しきれなければ次のフレームの続きから
    // （8 セクタをまとめて写したら、残りぎりぎりのときに窓を越えて fifo_stall が出た）
    while ((((cd_stage_done < cd_stage_n) && (video_app_us_left() >= 150u)) &&
            (cd_fill < CD_BUF_SECTORS))) {
        memcpy((cd_buf + (cd_w * CDDA_SECTOR)),
               (cd_stage + (cd_stage_done * CDDA_SECTOR)), CDDA_SECTOR);
        cd_w = (((cd_w + 1u) % CD_BUF_SECTORS));
        cd_fill++;
        cd_stage_done++;
    }
    if ((cd_stage_n && (cd_stage_done >= cd_stage_n))) {
        cd_stage_n = 0;
        cd_stage_done = 0;
    } // 受け場が空いた: 次を読める
    while (((((!cd_buffering) && cd_fill) && (cd_jit_fill < CD_JIT_SECTORS)) &&
            (video_app_us_left() >= 150u))) {
        const uint32_t slot = (((cd_jit_r + cd_jit_fill) % CD_JIT_SECTORS));
        memcpy((cd_jit + (slot * CDDA_SECTOR)), (cd_buf + (cd_r * CDDA_SECTOR)),
               CDDA_SECTOR); // 約 45µs
        cd_r = (((cd_r + 1u) % CD_BUF_SECTORS));
        cd_fill--;
        cd_jit_fill++;
    }
}

// 再生の状態（ファイラーの表示のため）。再生していなければ false
bool usbufi_play_status(uint32_t *played, uint32_t *total, bool *buffering,
                        uint32_t *buffered) {
    if ((!ufi_play))
        return false;
    *played = ufi_play_sectors;
    *total = cd_play_total;
    *buffering = cd_buffering;
    *buffered = (((cd_fill + (cd_stage_n - cd_stage_done)) + cd_jit_fill));
    return true;
}

void usbufi_play_stop(void) {
    if ((!ufi_play))
        return;
    sel_kind(true); // 再生しているのは光学ドライブ
    ufi_play = false;
    const bool was_buffering = cd_buffering;
    cd_buffering = false;
    audio_stream_stop();
    // PSRAM の先読み・受け場・溜めを返す。READ CD が途中なら、終わってから（返したメモリへ残りが書き込まれるので）
    if (((ufi_state != ST_IDLE) && (ufi_op == UFI_READ_CD))) {
        cd_free_pending = true;
        cd_pend_buf = cd_buf;
        cd_pend_stage = cd_stage;
        cd_pend_jit = cd_jit;
    } else
        cd_free_now(cd_buf, cd_stage, cd_jit);
    cd_tap_w =
        ((cd_tap_n = 0)); // タップの置き場は次の再生でも使う（4KB の PSRAM）
    cd_buf = NULL;
    cd_stage = NULL;
    cd_jit = NULL;
    if (cd_apptime) {
        if ((!was_buffering))
            audio_mute_all(true); // ファイラーは消音に戻す
        cd_apptime = false;
        audio_log_quiet = false;
        return;
    }
    printf("[cd] stopped\n");
}

// 定期的に呼ぶ。出しそびれたコマンドを出し直す
// SET_INTERFACE(alt) の完了。成功したら UFI の問い合わせを始める（2026-11-05、光学ブリッジ）
static void ufi_alt_done(tuh_xfer_t *xfer) {
    if ((!sel_addr(xfer->daddr)))
        return;
    ufi_alt_sent = false;
    if ((xfer->result == XFER_RESULT_SUCCESS)) {
        ufi_alt_pending = false;
        ufi_probe_at_ms =
            ((to_ms_since_boot(get_absolute_time()) + UFI_SETTLE_MS));
        printf("[ufi] alt %u selected\n", ufi_alt);
    } else {
        ufi_alt_retry_at =
            ((to_ms_since_boot(get_absolute_time()) + UFI_BUSY_RETRY_MS));
    }
}

static void task_one(void);
void usbufi_task(void) { // 全機器を順に回す（5e）
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if (ufi_devs[i].info.connected) {
            U = (&ufi_devs[i]);
            task_one();
        }
}

// (1) 貯めた分を音源のリングへ移す。音源のリングは小さいので、1セクタ(588フレーム)ずつ、空きがある限り渡す
static void play_feed_audio(void) {
    if (cd_buffering)
        return;
    if (cd_apptime) { // SRAM の溜めから（いつ行ってもよい）
        while ((cd_jit_fill && (audio_stream_space() >= (CDDA_SECTOR / 4)))) {
            const int16_t *p =
                (const int16_t *)(const void *)(cd_jit +
                                                (cd_jit_r * CDDA_SECTOR));
            const unsigned n = audio_stream_write(p, (CDDA_SECTOR / 4));
            cd_tap_put(p, n);
            cd_jit_r = (((cd_jit_r + 1u) % CD_JIT_SECTORS));
            cd_jit_fill--;
            ufi_play_sectors++;
        }
        return;
    }
    while ((cd_fill && (audio_stream_space() >= (CDDA_SECTOR / 4)))) {
        const int16_t *p =
            (const int16_t *)(const void *)(cd_buf + (cd_r * CDDA_SECTOR));
        const unsigned n = audio_stream_write(p, (CDDA_SECTOR / 4));
        cd_tap_put(p, n);
        cd_r = (((cd_r + 1u) % CD_BUF_SECTORS));
        cd_fill--;
        ufi_play_sectors++;
    }
    if (((((!cd_fill) && (ufi_play_lba < ufi_play_end)) && (!cd_dry_warned)) &&
         (!cd_apptime))) {
        cd_dry_warned = true;
        printf(
            "[cd] the buffer ran dry -- the drive cannot keep up (64 KB/s vs 176 KB/s)\n");
    }
}

// (2) ドライブが空いていれば、次のまとめ読みを出す
static void play_read_ahead(void) {
    if (((ufi_state != ST_IDLE) || (ufi_play_lba >= ufi_play_end)))
        return;
    if (cd_apptime) { // 受け場が空で、先読みに入る余地があれば
        if (cd_stage_n)
            return;
        uint32_t n = CD_STAGE_SECTORS;
        if ((n > (CD_BUF_SECTORS - cd_fill)))
            n = ((CD_BUF_SECTORS - cd_fill));
        if ((n > (ufi_play_end - ufi_play_lba)))
            n = ((ufi_play_end - ufi_play_lba));
        if (((!n) || cd_free_pending))
            return; // 前の再生の読み出しが残っている間は受け場を使わない
        ufi_next_dst = cd_stage;
        ufi_next_blocks = (uint16_t)n;
        ufi_start(UFI_READ_CD, (uint16_t)(n * CDDA_SECTOR), ufi_play_lba);
        return;
    }
    uint32_t n = CD_READ_SECTORS;
    if ((n > (CD_BUF_SECTORS - cd_fill)))
        n = ((CD_BUF_SECTORS - cd_fill));
    if ((n > (CD_BUF_SECTORS - cd_w)))
        n = ((CD_BUF_SECTORS - cd_w)); // 端をまたがない
    if ((n > (ufi_play_end - ufi_play_lba)))
        n = ((ufi_play_end - ufi_play_lba));
    if (n) {
        ufi_next_dst = ((cd_buf + (cd_w * CDDA_SECTOR)));
        ufi_next_blocks = (uint16_t)n;
        ufi_start(UFI_READ_CD, (uint16_t)(n * CDDA_SECTOR), ufi_play_lba);
    }
}

// 毎秒の進み具合を出す
static void play_report(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (((int32_t)(now - ufi_play_report_ms) >= 1000)) {
        if (cd_buffering) {
            printf("[cd] buffering %lu/%lu sectors (%lu%%), %lu KB/s\n",
                   (unsigned long)cd_fill, (unsigned long)cd_target,
                   (unsigned long)((cd_fill * 100u) /
                                   (cd_target ? cd_target : 1u)),
                   (unsigned long)(((cd_fill - ufi_play_report_sec) *
                                    CDDA_SECTOR) /
                                   1024u));
            ufi_play_report_sec = cd_fill;
        } else {
            const uint32_t d = ((ufi_play_sectors - ufi_play_report_sec));
            printf(
                "[cd] %lu sectors/s played, %lu frames/s (want 44100), "
                "buffer %lu/%u sectors, underruns %lu\n",
                (unsigned long)d,
                (unsigned long)(audio_stream_consumed - ufi_play_report_frames),
                (unsigned long)cd_fill, (unsigned)CD_BUF_SECTORS,
                (unsigned long)audio_stream_underruns);
            ufi_play_report_sec = ufi_play_sectors;
        }
        ufi_play_report_frames = audio_stream_consumed;
        ufi_play_report_ms = now;
    }
}

// 【ストリーミング】音源のリングに1セクタぶんの空きができたら次を読む。
// 先に読みすぎると書き込み位置が読み出し位置を追い越すので、空きで律速する。
// 再生を終えたら true（その回の task はそこで終わる）
static bool play_pump(void) {
    audio_stream_poll();
    play_feed_audio();
    play_read_ahead();
    // (3) 貯め終わったら鳴らし始める
    if ((cd_buffering &&
         ((cd_fill >= cd_target) || (ufi_play_lba >= ufi_play_end)))) {
        cd_buffering = false;
        if ((!cd_apptime))
            printf(
                "[cd] buffered %lu sectors (%lu.%01lu s) -- starting playback\n",
                (unsigned long)cd_fill, (unsigned long)(cd_fill / 75),
                (unsigned long)(((cd_fill % 75) * 10) / 75));
        if ((!audio_stream_start(
                1,
                44100))) { // ボイス1を使う（2026-11-13 精査: 環が取れないまま鳴らしていた）
            printf("[cd] no memory for the audio stream -- stopping\n");
            usbufi_play_stop();
            return true;
        }
        if (cd_apptime)
            audio_mute_all(false); // ファイラーは消音している
        // 報告の基準を再生の側に替える（先読みの間は貯めたセクタ数だったので、そのままだと最初の報告が負になる）
        ufi_play_report_sec = ufi_play_sectors;
        ufi_play_report_frames = audio_stream_consumed;
    }

    // (4) 読み終わって貯めた分も出し切ったら終わり
    if ((((((!cd_buffering) && (ufi_play_lba >= ufi_play_end)) &&
           (cd_fill == 0)) &&
          (ufi_state == ST_IDLE)) &&
         ((!cd_apptime) || ((!cd_stage_n) && (!cd_jit_fill))))) {
        printf("[cd] end of track (%lu sectors, underruns %lu)\n",
               (unsigned long)ufi_play_sectors,
               (unsigned long)audio_stream_underruns);
        usbufi_play_stop();
        return true;
    }
    if ((!cd_apptime))
        play_report(); // アプリ時間モードは毎秒の報告を出さない（フラッシュの文字列を読むので）
    // 【重要】ここで true を返さない。データ段の時間切れ処理（watch_stages）を通す必要がある
    //（まとめ読みが返ってこないまま固まると、以後どのコマンドも出せなくなる）
    return false;
}

// 段の時間切れ・HALT 解除の出し直し・立て直しの進行を見る。コマンドの途中なら true（ほかは何もしない）
static bool watch_stages(void) {
    // 【重要】待ちには上限を設ける（プロジェクトの決まり）。返ってこないまま
    // 固まると、以後どのコマンドも出せなくなる。
    if (((ufi_halt_retry_at && (ufi_state == ST_DATA)) &&
         ((int32_t)(to_ms_since_boot(get_absolute_time()) -
                    ufi_halt_retry_at) >= 0))) {
        if (ufi_halt_checking)
            ufi_check_halt(ufi_halt_ep);
        else
            ufi_clear_halt(ufi_halt_ep);
    }
    // BOT のコマンド段（CBW）も見張る。ドライブが前のコマンドで固まっていると CBW も受け取らない
    if ((((ufi_state == ST_DATA) || (ufi_state == ST_STATUS)) ||
         (ufi_bot && (ufi_state == ST_CMD)))) {
        const uint32_t t = to_ms_since_boot(get_absolute_time());
        if (((int32_t)(t - ufi_stage_at_ms) > UFI_STAGE_LIMIT_MS)) {
            char why[96];
            snprintf(
                why, sizeof why,
                "the %s stage of %02x (LBA %lu x %u) did not return in %u ms",
                ((ufi_state == ST_CMD)
                     ? "command"
                     : ((ufi_state == ST_DATA) ? "data" : "status")),
                ufi_op, (unsigned long)ufi_lba, (unsigned)ufi_blocks,
                (unsigned)UFI_STAGE_LIMIT_MS);
            ufi_recover(why);
        }
        return true;
    }
    if ((ufi_state == ST_RESET)) {
        const uint32_t t = to_ms_since_boot(get_absolute_time());
        if ((ufi_reset_retry_at && ((int32_t)(t - ufi_reset_retry_at) >= 0))) {
            ufi_reset_next();
            return true;
        }
        if (((int32_t)(t - ufi_stage_at_ms) > UFI_STAGE_TIMEOUT_MS)) {
            // ドライブは制御転送にも答えない（実測: 数分たっても戻らない）。ホストを作り直すと
            // ポートのリセットからやり直すので戻る（実測で確認）。待っていても制御転送の詰まりの
            // 見張りが10秒後に同じことをするので、ここで頼む。
            printf(
                "[ufi] the drive does not answer the reset either -- restarting the USB host\n");
            ufi.ready = false;
            ufi_finish(false);
            if ((!usbkbd_request_restart("the optical/floppy drive hung")))
                printf(
                    "[ufi]  (refused for now -- the control-transfer watchdog will restart it)\n");
        }
        return true;
    }
    return false;
}

// 出しそびれたコマンドを出し直す（無ければ最初の問い合わせ INQUIRY）
static void issue_pending(void) {
    if ((!ufi_probe_at_ms))
        return;
    if ((ufi_state != ST_IDLE))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (((int32_t)(now - ufi_probe_at_ms) < 0))
        return;
    ufi_probe_at_ms = 0;
    if ((ufi_pending_op != 0xFF)) {
        const uint8_t op = ufi_pending_op;
        ufi_pending_op = 0xFF;
        ufi_next_dst = ufi_pending_dst;
        ufi_next_blocks = ufi_pending_blocks; // 預けた受け先を戻す
        ufi_pending_dst = NULL;
        ufi_pending_blocks = 0;
        ufi_start(op, ufi_pending_len, ufi_pending_lba);
    } else {
        // 【切り分け】最初は INQUIRY。メディアの有無に依存しないので、
        // これが通れば「転送の作法は正しい」と言える。
        printf("[ufi] asking the drive what it is (INQUIRY)\n");
        ufi_start(UFI_INQUIRY, 36, 0);
    }
}

static void task_one(void) {
    if (ufi_alt_pending) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if (ufi_alt_sent) {
            if (((int32_t)(now - ufi_stage_at_ms) >
                 3000)) { // 返らない: 出し直す
                ufi_alt_sent = false;
                ufi_alt_retry_at = ((now + UFI_BUSY_RETRY_MS));
            }
            return;
        }
        if ((ufi_alt_retry_at && ((int32_t)(now - ufi_alt_retry_at) < 0)))
            return;
        ufi_req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = TUSB_REQ_SET_INTERFACE,
            .wValue = tu_htole16(ufi_alt),
            .wIndex = tu_htole16(ufi.itf_num),
            .wLength = 0,
        };
        tuh_xfer_t xfer = {.daddr = ufi.daddr,
                           .ep_addr = 0,
                           .setup = (&ufi_req),
                           .buffer = NULL,
                           .complete_cb = ufi_alt_done,
                           .user_data = 0};
        ufi_stage_at_ms = now;
        if (tuh_control_xfer((&xfer)))
            ufi_alt_sent = true;
        else
            ufi_alt_retry_at = ((now + UFI_BUSY_RETRY_MS));
        return;
    }
    if (((ufi_play && ufi_atapi) && play_pump()))
        return; // 再生は光学ドライブだけ
    if (watch_stages())
        return;
    issue_pending();
}

// ---- 外向きの操作 ----
USBUFI_COLD void usbufi_read_sector(uint32_t lba) {
    if (((!sel_kind(false)) && (!sel_kind(true)))) {
        printf("[ufi] no drive\n");
        return;
    } // フロッピーを優先
    if ((!ufi.ready)) {
        printf("[ufi] the drive is not ready yet\n");
        return;
    }
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return;
    }
    ufi_iso = ((ufi_fat = false));
    ufi_start(UFI_READ10, (uint16_t)ufi.block_size, lba);
}

// 媒体を入れ替えたとき（ファイラーの F5、2026-10-09）: 準備できた・TOC を捨てて、準備の確認からやり直す。
// 媒体があれば 容量 -> TOC と進み、usbufi_drive() の ready と usbufi_toc() でまた見える。再生中・読み出し中は断る
// 媒体を取り出す（START STOP UNIT の LoEj、2026-10-11。ファイラーの J）。false = 出せなかった（塞がっている・再生中）
USBUFI_COLD bool usbufi_eject(unsigned idx) {
    if (((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected)))
        return false;
    U = (&ufi_devs[idx]);
    if (((ufi_state != ST_IDLE) ||
         (ufi_atapi && (ufi_play || cd_free_pending))))
        return false;
    ufi_stalls = 0;
    ufi_spin = 2;
    ufi_start(UFI_START_STOP, 0, 0);
    return true;
}

USBUFI_COLD bool usbufi_reprobe(unsigned idx) {
    if (((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected)))
        return false;
    U = (&ufi_devs[idx]);
    if (((ufi_state != ST_IDLE) ||
         (ufi_atapi && (ufi_play || cd_free_pending))))
        return false;
    ufi.ready = false;
    ufi_toc.valid = false;
    ufi_toc.n = 0;
    ufi_retry = 0;
    ufi_nomedia = 0;
    ufi_stalls = 0;
    ufi_start(UFI_TEST_UNIT_READY, 0, 0);
    return true;
}

// 光学ドライブへ 12 バイトのコマンドをそのまま送り、len バイトを buf（SRAM）へ読む。false = 出せなかった。
// 【決まり】len は機器が返す長さちょうどにする（短く終わるデータ段のあと GT50N は固まったことがある。先に頭を読んで長さを知る）
bool usbufi_scsi_in(unsigned idx, const uint8_t *cdb, uint8_t *buf,
                    uint16_t len, const char **why) {
    if (((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected))) {
        *why = "no such drive";
        return false;
    }
    U = (&ufi_devs[idx]);
    if ((!ufi_atapi)) {
        *why = "not an optical drive";
        return false;
    }
    if ((!ufi_bot)) {
        *why = "not a Bulk-Only drive";
        return false;
    }
    if (((((ufi_state != ST_IDLE) || (ufi_pending_op != 0xFF)) || ufi_play) ||
         cd_free_pending)) {
        *why = "the drive is busy";
        return false;
    }
    memset(buf, 0, len);
    memcpy(ufi_raw_cdb, cdb, sizeof ufi_raw_cdb);
    ufi_raw_result = 0;
    ufi_raw_sensed = false;
    ufi_raw_got = 0;
    ufi_got = 0;
    ufi_next_dst = buf;
    ufi_start(UFI_RAW, len, 0);
    return true;
}

// 0 = 待ち、1 = 読めた（*got に読めたバイト数）、-1 = 読めなかった（sensed なら key / asc / ascq に理由）
int usbufi_scsi_poll(bool *sensed, uint8_t *key, uint8_t *asc, uint8_t *ascq,
                     uint16_t *got) {
    *sensed = ufi_raw_sensed;
    *key = ufi_raw_key;
    *asc = ufi_raw_asc;
    *ascq = ufi_raw_ascq;
    *got = ufi_raw_got;
    return ufi_raw_result;
}

USBUFI_COLD void usbufi_probe(void) {
    if (((!sel_kind(false)) && (!sel_kind(true)))) {
        printf("[ufi] no drive\n");
        return;
    } // フロッピーを優先
    if ((ufi_state != ST_IDLE)) {
        printf("[ufi] busy\n");
        return;
    }
    ufi.ready = false;
    ufi_retry = 0;
    ufi_start(UFI_TEST_UNIT_READY, 0, 0);
}

static void print_one(void) {
    printf(
        "[ufi] %s VID=%04X PID=%04X itf=%u ep in=%02x out=%02x int=%02x  %s\n",
        (ufi_atapi ? "optical" : "floppy "), ufi.vid, ufi.pid, ufi.itf_num,
        ufi.ep_in, ufi.ep_out, ufi.ep_int, (ufi.ready ? "ready" : "not ready"));
    if (ufi.ready)
        printf("[ufi]  %lu blocks x %lu B = %lu KB, reads ok=%lu fail=%lu\n",
               (unsigned long)ufi.block_count, (unsigned long)ufi.block_size,
               (unsigned long)(((uint64_t)ufi.block_count * ufi.block_size) /
                               1024),
               (unsigned long)ufi.reads_ok, (unsigned long)ufi.reads_fail);
    static const char *const st[] = {"idle", "command", "data", "status",
                                     "reset"};
    printf("[ufi]  state %s, resets %lu, TOC %s (%u tracks)\n",
           ((ufi_state < 5) ? st[ufi_state] : "?"), (unsigned long)ufi_resets,
           (ufi_toc.valid ? "known" : "unknown"), ufi_toc.n);
}

USBUFI_COLD void usbufi_print_info(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if (ufi_devs[i].info.connected) {
            U = (&ufi_devs[i]);
            print_one();
            n++;
        }
    if ((!n))
        printf("[ufi] no drive\n");
    printf(
        "[ufi] shared buffer: commands put off while the other drive used it %lu\n",
        (unsigned long)shared_waits);
}

// 画面のステータス行用（2026-10-03）
bool usbufi_drive(unsigned idx, usbufi_drive_t *out) {
    if (((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected)))
        return false;
    const ufi_dev_t *d = (&ufi_devs[idx]);
    out->optical = d->atapi;
    out->ready = d->info.ready;
    out->blocks = d->info.block_count;
    out->block_size = d->info.block_size;
    out->vid = d->info.vid;
    out->pid = d->info.pid;
    out->daddr = d->info.daddr;
    return true;
}

unsigned usbufi_toc(unsigned idx, uint32_t *start, uint8_t *audio) {
    if (((((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected)) ||
          (!ufi_devs[idx].atapi)) ||
         (!ufi_devs[idx].toc.valid)))
        return 0;
    const ufi_dev_t *d = (&ufi_devs[idx]);
    memcpy(start, d->toc.start, ((d->toc.n + 1u) * sizeof start[0]));
    memcpy(audio, d->toc.audio, sizeof d->toc.audio);
    return d->toc.n;
}

USBUFI_COLD void usbufi_describe(unsigned idx, char *buf, unsigned n) {
    if ((!n))
        return;
    if (((idx >= UFI_MAX) || (!ufi_devs[idx].info.connected))) {
        snprintf(buf, n, "drive%u --", idx);
        return;
    }
    U = (&ufi_devs[idx]);
    static const char *const st[] = {"idle", "cmd", "data", "status", "reset"};
    int k = snprintf(buf, n, "%s %04X:%04X %s", (ufi_atapi ? "cd " : "fdd"),
                     ufi.vid, ufi.pid, (ufi.ready ? "ready" : "not ready"));
    if ((k < 0))
        k = 0;
    if (((unsigned)k >= n))
        return;
    if (ufi.ready)
        k += snprintf(
            (buf + k), (n - (unsigned)k), " %luKB",
            (unsigned long)(((uint64_t)ufi.block_count * ufi.block_size) /
                            1024u));
    if (((((unsigned)k < n) && ufi_atapi) && ufi_toc.valid)) {
        unsigned na = 0;
        for (unsigned i = 0; (i < ufi_toc.n); (i++))
            na += (((ufi_toc.audio[(i / 8)] >> (i % 8)) & 1u));
        k += snprintf((buf + k), (n - (unsigned)k), " toc %u(%ua)", ufi_toc.n,
                      na);
    }
    if (((unsigned)k < n))
        snprintf((buf + k), (n - (unsigned)k), " %s rd %lu/%lu rs %lu",
                 ((ufi_state < 5) ? st[ufi_state] : "?"),
                 (unsigned long)ufi.reads_ok, (unsigned long)ufi.reads_fail,
                 (unsigned long)ufi_resets);
}

static bool any_connected(void) {
    for (unsigned i = 0; (i < UFI_MAX); (i++))
        if (ufi_devs[i].info.connected)
            return true;
    return false;
}
// 使っていないときは受け場を SRAM へ返す（Python のローレゾ面のため。2026-10-30）。光学・FDD がつながっている間は持つ
// （2026-11-28: 起動時の取り置きをやめた代わりに、つながっている間は返さない。返すと SRAM が細ったとき読めなくなる）
void usbufi_release(void) {
    if ((((!ufi_blk) && ufi_bounce) && (!any_connected()))) {
        app_free(ufi_bounce);
        ufi_bounce = NULL;
        ufi_bounce_bytes = 0;
    }
}
