// USB ストレージの ATA パススルーで IDENTIFY DEVICE を読む（2026-10-09）。usbata.h を参照。
//
// 【重要】対応しない機器は、BOT の決まり（仕様 6.7.2、ホストが読みたい長さ > 機器の出す長さ）でデータ段の bulk IN を
// STALL してよい。TinyUSB の MSC は STALL を受けても**停止を解かずに** CSW を読みに行き、同じ EP がまた STALL して、
// 古い CSW のまま完了を返す（成功に見える）うえ、EP は止まったまま残る。そこで MSC の転送完了（msch_xfer_cb）を
// --wrap で包み、このコマンドを出している間だけ STALL を拾って、CLEAR_FEATURE(ENDPOINT_HALT) で解いてから続ける
// （データ段の STALL -> 解いて CSW へ、CSW の STALL -> 解いて CSW を自分で読み直す。仕様 5.3.3 / 図 2）。
// hcd_edpt_clear_stall() は RP2040/RP2350 の HCD では panic するだけなので呼ばない（usbufi.c と同じ）。
#include "input/usbata.h"
#include "input/usbata_int.h"
#include "input/usbmsc.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "host/usbh_pvt.h"

#define ATA_IDENTIFY 0xECu
#define SAT_PT16 0x85u
#define SAT_PT12 0xA1u
#define ATA_TIMEOUT_MS 3000u

enum {
    S_IDLE,
    S_CMD,
    S_DATA,
    S_CLEAR_DATA,
    S_STATUS,
    S_CLEAR_STATUS,
    S_STATUS_AGAIN,
    S_SENSE,
    S_DONE,
    S_RESET,
    S_RESET_IN,
    S_RESET_OUT,
    S_SHORT
};
#define HALT_CHECK_MS                                                          \
    300u // データ段・CSW の待ちがこれを超えたら、bulk IN が止まっていないかを機器に聞く
enum { R_WAIT, R_OK, R_FAIL, R_INFO };
// variant（段）: 2 = 標準の INQUIRY、0 / 1 = VPD 00h の頭 / 全部、3 / 4 = VPD 80h の頭 / 全部、16 / 12 = ATA PASS-THROUGH
enum {
    V_VPD0_HEAD = 0,
    V_VPD0 = 1,
    V_INQ = 2,
    V_VPD80_HEAD = 3,
    V_VPD80 = 4,
    V_RC16 = 5
};
// 読めなかった理由（文字列にするのはアプリ時間の usbata_poll で）
enum { W_NONE, W_REFUSED, W_EMPTY, W_TIMEOUT, W_SEND, W_SENSE_FAIL, W_GONE };

static struct {
    uint8_t lun, ep_in, stage, msc;
    uint8_t
        variant; // 0 = 対応ページの問い合わせ（INQUIRY EVPD）、16 / 12 = ATA PASS-THROUGH
    uint8_t vpd_len; // VPD 00h の一覧の長さ（VPD 80h では頭で知った長さ）
    usbata_info_t *info;
    bool rc16_sent;
    bool
        has89; // VPD 89h（ATA Information）を一覧に出した（表示用。JMS578 は出さないが素通しする）
    uint16_t short_n; // 短く終わったデータ段のバイト数
    bool data_stalled, own_csw, clear_pending;
    volatile uint8_t result, why;
    uint8_t sense_key, asc, ascq, csw_status;
    uint32_t started_ms;
    uint8_t *buf;
    msc_cbw_t cbw;
    msc_csw_t csw; // CSW を読み直したとき（S_STATUS_AGAIN）
    uint8_t sense[18];
    tusb_control_request_t req;
    // 転送完了の記録（時間切れのときの理由に出す。段・EP・結果・バイト数）
    uint8_t stuck_stage; // 時間切れのときの段
    bool checking;       // GET_STATUS（EP が止まっているか）を聞いている
    uint32_t stage_ms;   // いまの段に入った時刻
    uint8_t ep_status[2];
    uint8_t halts_found; // GET_STATUS で見つけた停止の数（ログ用）
    uint8_t ntrace;
    struct {
        uint8_t stage, ep, ev;
        uint16_t n;
    } trace[8];
} A;

static void send_variant(void);
static void finish(uint8_t result, uint8_t why) {
    usbata_on = false;
    A.stage = S_DONE;
    A.why = why;
    A.result = result;
}

// ATA PASS-THROUGH で固まった機器の VID:PID（2026-10-10）。二度と送らない（電源を切るまで。ホストの作り直しでは消えない）
#define HUNG_MAX 8u
static uint32_t hung[HUNG_MAX];
static uint8_t nhung;
static uint32_t vidpid(void) {
    const usbmsc_t *d = usbmsc_get(A.msc);
    return ((d ? (((uint32_t)d->vid << 16) | d->pid) : 0u));
}
static void remember_hang(void) {
    if ((A.variant < 12))
        return; // 素性の問い合わせ（標準のコマンド）は数えない
    const uint32_t v = vidpid();
    for (unsigned i = 0; (i < nhung); (i++))
        if ((hung[i] == v))
            return;
    hung[((nhung < HUNG_MAX) ? (nhung++) : (HUNG_MAX - 1u))] = v;
}
static bool is_hung(void) {
    const uint32_t v = vidpid();
    for (unsigned i = 0; (i < nhung); (i++))
        if ((hung[i] == v))
            return true;
    return false;
}

// 素性を集め終えた: ATA を送るかを決める（2026-10-10）。送らないなら素性だけで終える
static void decide(void) {
    usbata_info_t *f = A.info;
    const uint8_t type = ((f->inq[0] & 0x1Fu));
    // READ CAPACITY(16): 論理セクタと物理セクタ（4K か）。標準のコマンドだが、念のため固定のディスク（RMB=0）にだけ送る
    if (((((!A.rc16_sent) && f->inq_ok) &&
          ((type == 0x00u) || (type == 0x0Eu))) &&
         (!(f->inq[1] & 0x80u)))) {
        A.rc16_sent = true;
        A.variant = V_RC16;
        send_variant();
        return;
    }
    if ((!f->inq_ok))
        f->ata = USBATA_SKIP_INQUIRY;
    else if (((type != 0x00u) && (type != 0x0Eu)))
        f->ata = USBATA_SKIP_TYPE; // ディスク（00h）・簡易ディスク（0Eh）だけ
    else if ((f->inq[1] & 0x80u))
        f->ata =
            USBATA_SKIP_REMOVABLE; // RMB: 取り外せる媒体（USB メモリ。13FE:3600 が固まった）
    else if (is_hung())
        f->ata = USBATA_SKIP_HUNG;
    else
        f->ata = USBATA_SENT;
    if ((f->ata != USBATA_SENT)) {
        finish(R_INFO, W_NONE);
        return;
    }
    A.variant = 16;
    send_variant();
}

// ---- 停止を解く（CLEAR_FEATURE(ENDPOINT_HALT)）----
static void clear_done(tuh_xfer_t *xfer) {
    (void)xfer; // 解けなくても先へ（CSW が読めなければ時間切れで終わる）
    if ((!usbata_on))
        return;
    if ((A.stage ==
         S_CLEAR_DATA)) { // データ段の STALL を解いた: TinyUSB の続き（CSW を読む）へ
        A.stage = S_STATUS;
        A.stage_ms = to_ms_since_boot(get_absolute_time());
        __real_msch_xfer_cb(usbata_daddr, A.ep_in, XFER_RESULT_SUCCESS, 0);
    } else if (
        (A.stage ==
         S_CLEAR_STATUS)) { // CSW の STALL を解いた: CSW を自分で読み直す
        A.stage = S_STATUS_AGAIN;
        if ((!usbh_edpt_xfer(usbata_daddr, A.ep_in, (uint8_t *)(&A.csw),
                             sizeof A.csw)))
            finish(R_FAIL, W_SEND);
    }
}

static void clear_halt(void) {
    A.req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_OUT},
        .bRequest = TUSB_REQ_CLEAR_FEATURE,
        .wValue = 0, // ENDPOINT_HALT
        .wIndex = tu_htole16(A.ep_in),
        .wLength = 0,
    };
    tuh_xfer_t x = {.daddr = usbata_daddr,
                    .ep_addr = 0,
                    .setup = (&A.req),
                    .buffer = NULL,
                    .complete_cb = clear_done,
                    .user_data = 0};
    A.clear_pending = (!tuh_control_xfer(
        (&x))); // 塞がっていたら usbata_poll から出し直す（失敗に数えない）
}

static void check_halt(void);

// ---- 時間切れからの立て直し（BOT の Reset Recovery、仕様 5.3.4）----
// 【実測 2026-10-09】USB メモリ（13FE:3600）は ATA PASS-THROUGH(16) にデータ段を 0 バイトで返したあと、CSW を返さなくなった。
// 放っておくと見張りが「制御転送が詰まった」としてホストごと作り直し、ほかの機器も外れた。
// 手順: CSW の読み出しを取り下げる -> Mass Storage Reset（クラス要求 FFh）-> bulk IN の停止を解く -> bulk OUT の停止を解く。
// TinyUSB の MSC は EP が使用中でなければ次のコマンドを受けるので（tuh_msc_ready）、取り下げれば元に戻る
static void reset_step(tuh_xfer_t *xfer);

static void reset_send(void) {
    const uint8_t a = (((usbata_daddr < USBATA_ADDR_MAX) ? usbata_daddr : 0));
    if ((A.stage == S_RESET)) {
        A.req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_CLASS,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0xFF,
            .wValue = 0,
            .wIndex = tu_htole16(usbata_bot[a].itf),
            .wLength = 0};
    } else {
        const uint8_t ep = (((A.stage == S_RESET_IN) ? usbata_bot[a].ep_in
                                                     : usbata_bot[a].ep_out));
        A.req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = TUSB_REQ_CLEAR_FEATURE,
            .wValue = 0,
            .wIndex = tu_htole16(ep),
            .wLength = 0};
    }
    tuh_xfer_t x = {.daddr = usbata_daddr,
                    .ep_addr = 0,
                    .setup = (&A.req),
                    .buffer = NULL,
                    .complete_cb = reset_step,
                    .user_data = 0};
    A.clear_pending =
        (!tuh_control_xfer((&x))); // 塞がっていたら usbata_poll から出し直す
}

static void reset_step(tuh_xfer_t *xfer) {
    (void)xfer; // 失敗しても次の段へ（できることはやる）
    if ((A.stage == S_RESET)) {
        A.stage = S_RESET_IN;
        reset_send();
    } else if ((A.stage == S_RESET_IN)) {
        A.stage = S_RESET_OUT;
        reset_send();
    } else if ((A.stage == S_RESET_OUT))
        finish(R_FAIL, W_TIMEOUT);
}

static void start_reset(void) {
    A.stuck_stage = A.stage;
    const uint8_t a = (((usbata_daddr < USBATA_ADDR_MAX) ? usbata_daddr : 0));
    if (usbata_bot[a].ep_in)
        tuh_edpt_abort_xfer(
            usbata_daddr,
            usbata_bot[a]
                .ep_in); // 待っている CSW（またはデータ段）を取り下げる
    if (usbata_bot[a].ep_out)
        tuh_edpt_abort_xfer(usbata_daddr, usbata_bot[a].ep_out);
    A.stage = S_RESET;
    remember_hang();
    A.started_ms = to_ms_since_boot(get_absolute_time()); // 立て直しにも上限
    reset_send();
}

// ---- どの機器にも使える立て直し（2026-10-09、usbfat の時間切れから）----
// 出している転送を取り下げ、Mass Storage Reset -> bulk IN / OUT の停止を解く。返事は待たない（できることをやるだけ）。
// 中の HDD の電源を切った USB-SATA 変換器はつながったまま NAK を返し続け、コマンドが永遠に終わらなかった
// 【2026-10-17】立て直しの前に、bulk IN / OUT の停止の印を GET_STATUS で読んでログに出す（段 10・11）。MO が答えなくなったとき、
// 機器がエンドポイントを STALL させたのか（RP2350 の HCD は通常の経路のバルクの STALL を知らせない）を見分けるため
static struct {
    uint8_t daddr, step;
    tusb_control_request_t req;
    uint8_t st[2];
    uint8_t halted_in, halted_out;
} R;
volatile uint32_t
    usbata_reset_halts; // 立て直しのとき止まっていたエンドポイントの数（調べ用）
static void any_reset_step(tuh_xfer_t *xfer);
static void any_reset_send(void) {
    const uint8_t a = (((R.daddr < USBATA_ADDR_MAX) ? R.daddr : 0));
    if (((R.step == 10) || (R.step == 11))) {
        R.req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_IN},
            .bRequest = TUSB_REQ_GET_STATUS,
            .wValue = 0,
            .wIndex = tu_htole16(
                ((R.step == 10) ? usbata_bot[a].ep_in : usbata_bot[a].ep_out)),
            .wLength = tu_htole16(2)};
        R.st[0] = ((R.st[1] = 0xEE));
        tuh_xfer_t x = {.daddr = R.daddr,
                        .ep_addr = 0,
                        .setup = (&R.req),
                        .buffer = R.st,
                        .complete_cb = any_reset_step,
                        .user_data = 0};
        if ((!tuh_control_xfer((&x)))) {
            R.step = 0;
            any_reset_send();
        } // 塞がっていた: 調べずに立て直しへ
        return;
    }
    if ((R.step == 0)) {
        R.req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_CLASS,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0xFF,
            .wValue = 0,
            .wIndex = tu_htole16(usbata_bot[a].itf),
            .wLength = 0};
    } else {
        const uint8_t ep =
            (((R.step == 1) ? usbata_bot[a].ep_in : usbata_bot[a].ep_out));
        R.req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = TUSB_REQ_CLEAR_FEATURE,
            .wValue = 0,
            .wIndex = tu_htole16(ep),
            .wLength = 0};
    }
    tuh_xfer_t x = {.daddr = R.daddr,
                    .ep_addr = 0,
                    .setup = (&R.req),
                    .buffer = NULL,
                    .complete_cb = any_reset_step,
                    .user_data = 0};
    if ((!tuh_control_xfer((&x))))
        R.step = 3; // 塞がっていた: そこまで（取り下げは済んでいる）
}
static void any_reset_step(tuh_xfer_t *xfer) {
    if (((R.step == 10) || (R.step == 11))) {
        const uint8_t h =
            ((((xfer->result == XFER_RESULT_SUCCESS) && (R.st[0] != 0xEE))
                  ? (uint8_t)(R.st[0] & 1u)
                  : 0xFFu)); // 0xFF = 読めなかった
        if ((R.step == 10)) {
            R.halted_in = h;
            R.step = 11;
            any_reset_send();
            return;
        }
        R.halted_out = h;
        if ((R.halted_in == 1u))
            usbata_reset_halts++;
        if ((R.halted_out == 1u))
            usbata_reset_halts++;
        printf("[msc] reset recovery for addr %u: bulk IN %s, bulk OUT %s\n",
               R.daddr,
               ((R.halted_in == 1u) ? "HALTED" : (R.halted_in ? "?" : "ok")),
               ((R.halted_out == 1u) ? "HALTED" : (R.halted_out ? "?" : "ok")));
        R.step = 0;
        any_reset_send();
        return;
    }
    // 【2026-10-24】停止の印を読めて止まっていなかった EP には CLEAR_FEATURE を出さない。CLEAR_FEATURE(ENDPOINT_HALT) は止まっていなくても機器の
    // データの順番（DATA0 / DATA1）を DATA0 に戻すが、RP2350 の HCD は自分の側の順番を外から戻せない。ホストが DATA1 の番だと以後のパケットを
    // 機器が重複として捨て、USB メモリが答えなくなった（Doom でスイッチを押したところで止まった。立て直しのあと CBW・データ段が返らない）。
    // Mass Storage Reset は順番を変えない（BOT の決まり）
    for ((++R.step); (R.step < 3); (R.step++)) {
        const uint8_t h = (((R.step == 1) ? R.halted_in : R.halted_out));
        if ((h != 0u)) {
            any_reset_send();
            return;
        } // 止まっている・読めなかった: 解く
    }
}
void usbata_bot_reset(uint8_t daddr) {
    if ((usbata_on && (usbata_daddr == daddr)))
        return; // IDENTIFY が自分で立て直す
    const uint8_t a = (((daddr < USBATA_ADDR_MAX) ? daddr : 0));
    if (usbata_bot[a].ep_in)
        tuh_edpt_abort_xfer(daddr, usbata_bot[a].ep_in);
    if (usbata_bot[a].ep_out)
        tuh_edpt_abort_xfer(daddr, usbata_bot[a].ep_out);
    R.daddr = daddr;
    R.step = 10; // 停止の印を読んでから立て直す
    R.halted_in =
        ((R.halted_out = 0xFFu)); // 読めなければ解く（any_reset_step）
    any_reset_send();
}

// ---- 止まった bulk IN を見つける（2026-10-09）----
// 【実測】HDD（JMS578）に INQUIRY（64 バイトを求めて 11 バイトが返る）を送ると、データ段は終わるが CSW がいつまでも
// 返らなかった。USB メモリの ATA PASS-THROUGH でも同じ形（データ段 0 バイトのあと CSW が来ない）。BOT では求めた長さより
// 短いとき機器は bulk IN を STALL してよい。RP2040/RP2350 の HCD は bulk を割り込み EP の仕組みで回していて、STALL を
// 報告せずに止まった EP を回し続けるらしい（完了が来ない）。そこで待ちが長ければ GET_STATUS で EP の停止を機器に聞き、
// 止まっていれば取り下げて停止を解き、続ける
static void check_done(tuh_xfer_t *xfer) {
    A.checking = false;
    if ((usbata_on &&
         (A.stage ==
          S_SHORT))) { // 短いデータ段のあと: 止まっていれば解いてから、でなければそのまま CSW へ
        if (((xfer->result == XFER_RESULT_SUCCESS) &&
             (A.ep_status[0] & 0x01u))) {
            A.data_stalled = true;
            A.stage = S_CLEAR_DATA;
            clear_halt();
            return;
        }
        A.stage = S_STATUS;
        A.stage_ms = to_ms_since_boot(get_absolute_time());
        __real_msch_xfer_cb(usbata_daddr, A.ep_in, XFER_RESULT_SUCCESS,
                            A.short_n);
        return;
    }
    if ((A.ntrace < 8)) {
        A.trace[A.ntrace].stage = ((0xC0u | A.stage));
        A.trace[A.ntrace].ep = A.ep_status[0]; // GET_STATUS の応答も記録
        A.trace[A.ntrace].ev = (uint8_t)xfer->result;
        A.trace[A.ntrace].n = A.ep_in;
        A.ntrace++;
    }
    if (((!usbata_on) || ((A.stage != S_DATA) && (A.stage != S_STATUS))))
        return;
    if (((xfer->result != XFER_RESULT_SUCCESS) ||
         (!(A.ep_status[0] & 0x01u)))) { // 止まっていない: もう少し待つ
        A.stage_ms = to_ms_since_boot(get_absolute_time());
        return;
    }
    A.halts_found++;
    tuh_edpt_abort_xfer(usbata_daddr,
                        A.ep_in); // 回り続けている読み出しを取り下げる
    if ((A.stage == S_DATA)) {
        A.data_stalled = true;
        A.stage = S_CLEAR_DATA;
        // 解いたら CSW へ（clear_done）
    } else
        A.stage = S_CLEAR_STATUS; // 解いたら CSW を読み直す（clear_done）
    clear_halt();
}

static void check_halt(void) {
    A.req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_ENDPOINT,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_IN},
        .bRequest = TUSB_REQ_GET_STATUS,
        .wValue = 0,
        .wIndex = tu_htole16(A.ep_in),
        .wLength = tu_htole16(2)};
    A.ep_status[0] = ((A.ep_status[1] = 0));
    tuh_xfer_t x = {.daddr = usbata_daddr,
                    .ep_addr = 0,
                    .setup = (&A.req),
                    .buffer = A.ep_status,
                    .complete_cb = check_done,
                    .user_data = 0};
    A.checking = tuh_control_xfer((&x)); // 塞がっていたら次の usbata_poll で
}

// ---- TinyUSB の MSC の転送完了を包む（このコマンドの間だけ口を出す）----
// TinyUSB の MSC の転送完了（IDENTIFY を出している間だけ。usbata_hook.c の __wrap_msch_xfer_cb から）
bool usbata_hook_xfer(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t event,
                      uint32_t xferred_bytes) {
    if ((A.stage >= S_RESET))
        return true; // 立て直し中: 取り下げた転送の残りは捨てる
    if ((A.stage == S_SENSE))
        return __real_msch_xfer_cb(dev_addr, ep_addr, event, xferred_bytes);
    if ((A.ntrace < 8)) {
        A.trace[A.ntrace].stage = A.stage;
        A.trace[A.ntrace].ep = ep_addr;
        A.trace[A.ntrace].ev = (uint8_t)event;
        A.trace[A.ntrace].n = (uint16_t)xferred_bytes;
        A.ntrace++;
    }
    switch (A.stage) {
    case S_CMD:
        A.stage = S_DATA;
        A.stage_ms = to_ms_since_boot(get_absolute_time());
        break;
    case S_DATA:
        A.ep_in = ep_addr; // データ段は bulk IN（この EP が止まる）
        if ((event != XFER_RESULT_SUCCESS)) {
            A.data_stalled = true;
            A.stage = S_CLEAR_DATA;
            clear_halt();
            return true;
        }
        if ((xferred_bytes <
             A.cbw
                 .total_bytes)) { // 短く終わった: 同じ EP をすぐ張り直さず、GET_STATUS をはさむ
            A.short_n = (uint16_t)xferred_bytes;
            A.stage = S_SHORT;
            check_halt();
            return true;
        }
        A.stage = S_STATUS;
        A.stage_ms = to_ms_since_boot(get_absolute_time());
        break;
    case S_STATUS:
        A.ep_in = ep_addr; // CSW も bulk IN
        if ((event != XFER_RESULT_SUCCESS)) {
            A.stage = S_CLEAR_STATUS;
            clear_halt();
            return true;
        }
        break;
    case S_STATUS_AGAIN: // 自分で読み直した CSW: TinyUSB には「CSW が届いた」として渡す
        A.own_csw = true;
        event = XFER_RESULT_SUCCESS;
        break;
    default:
        break;
    }
    return __real_msch_xfer_cb(dev_addr, ep_addr, event, xferred_bytes);
}

// ---- 結果 ----
// 中身が IDENTIFY らしいか: 語0 の bit15 が 0（ATA 機器）で、モデル名（語27〜46）に印字できる文字がある
static bool looks_like_identify(const uint8_t *b) {
    if ((b[1] & 0x80u))
        return false;
    unsigned printable = 0;
    for (unsigned i = 54; (i < 94); (i++)) {
        if (((b[i] >= 0x21u) && (b[i] < 0x7Fu)))
            printable++;
        else if (((b[i] != ' ') && (b[i] != 0)))
            return false;
    }
    return ((printable > 0));
}

static bool sense_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((cb->csw->status == 0)) {
        A.sense_key = ((A.sense[2] & 0x0Fu));
        A.asc = A.sense[12];
        A.ascq = A.sense[13];
        finish(R_FAIL, W_REFUSED);
    } else
        finish(R_FAIL, W_SENSE_FAIL);
    return true;
}

static bool cmd_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    const msc_csw_t *csw = ((A.own_csw ? (&A.csw) : cb->csw));
    const bool csw_ok =
        (((csw->signature == MSC_CSW_SIGNATURE) && (csw->status == 0)));
    A.csw_status =
        (((csw->signature == MSC_CSW_SIGNATURE) ? csw->status : 0xFFu));
    usbata_info_t *f = A.info;
    if ((A.variant == V_INQ)) { // 標準の INQUIRY（36 バイト）
        f->inq_ok = ((csw_ok && (!A.data_stalled)));
        if (f->inq_ok)
            memcpy(f->inq, A.buf, sizeof f->inq);
        A.variant = V_VPD0_HEAD;
        send_variant();
        return true;
    }
    if ((A.variant ==
         V_RC16)) { // 最後の LBA（8）・論理セクタ（4）・[13] bit0-3 = 論理あたり物理の指数
        if ((csw_ok && (!A.data_stalled))) {
            const uint8_t *b = A.buf;
            uint64_t last = 0;
            for (unsigned i = 0; (i < 8u); (i++))
                last = (((last << 8) | b[i]));
            f->rc16_blocks = ((last + 1u));
            f->rc16_lbs = ((((((uint32_t)b[8] << 24) | ((uint32_t)b[9] << 16)) |
                             ((uint32_t)b[10] << 8)) |
                            b[11]));
            f->rc16_exp = ((b[13] & 0x0Fu));
            f->rc16_ok = ((f->rc16_lbs != 0));
        }
        decide();
        return true;
    }
    if ((A.variant ==
         V_VPD80_HEAD)) { // VPD 80h の頭: 長さが分かったら、ちょうどの長さで読み直す
        if ((((csw_ok && (!A.data_stalled)) && (A.buf[1] == 0x80u)) &&
             A.buf[3])) {
            A.vpd_len = (((A.buf[3] > 40u) ? 40u : A.buf[3]));
            A.variant = V_VPD80;
            send_variant();
            return true;
        }
        decide();
        return true;
    }
    if ((A.variant ==
         V_VPD80)) { // Unit Serial Number（ASCII、前後の空白を落とす）
        if (((csw_ok && (!A.data_stalled)) && (A.buf[1] == 0x80u))) {
            unsigned k = 0, s = 4u, e = ((4u + A.vpd_len));
            while (((s < e) && (A.buf[s] == ' ')))
                s++;
            while (((e > s) &&
                    ((A.buf[(e - 1u)] == ' ') || (A.buf[(e - 1u)] == 0))))
                e--;
            for (unsigned i = s; ((i < e) && (k < (sizeof f->serial - 1u)));
                 (i++))
                f->serial[(k++)] = ((((A.buf[i] >= 0x20u) && (A.buf[i] < 0x7Fu))
                                         ? (char)A.buf[i]
                                         : '?'));
            f->serial[k] = 0;
        }
        decide();
        return true;
    }
    if ((A.variant ==
         0)) { // VPD 00h の頭（4 バイト）: 一覧の長さが分かったら、ちょうどの長さで読み直す
        if ((((csw_ok && (!A.data_stalled)) && (A.buf[1] == 0x00u)) &&
             A.buf[3])) {
            A.vpd_len = (((A.buf[3] > 60u) ? 60u : A.buf[3]));
            A.variant = 1;
            send_variant();
            return true;
        }
        A.has89 = false;
        decide();
        return true;
    }
    if ((A.variant ==
         1)) { // 対応ページの一覧（VPD 00h）に 89h（ATA Information、SAT の印）があるか
        bool has89 = false, has80 = false;
        if (((csw_ok && (!A.data_stalled)) && (A.buf[1] == 0x00u))) {
            f->vpd_ok = true;
            f->vpd_n = A.vpd_len;
            memcpy(f->vpd, (A.buf + 4), A.vpd_len);
            for (unsigned i = 0; (i < A.vpd_len); (i++)) {
                if ((A.buf[(4u + i)] == 0x89u))
                    has89 = true;
                if ((A.buf[(4u + i)] == 0x80u))
                    has80 = true;
            }
        }
        A.has89 = has89;
        if (has80) {
            A.variant = V_VPD80_HEAD;
            send_variant();
            // 一覧に出ているページだけ聞く
        } else
            decide();
        return true;
    }
    if ((csw_ok && (!A.data_stalled))) {
        if (looks_like_identify(A.buf)) {
            finish(R_OK, W_NONE);
            return true;
        }
        if ((A.variant == 16)) {
            A.variant = 12;
            send_variant();
            return true;
        }
        finish(R_FAIL,
               W_EMPTY); // 成功と返したのに中身が空（素通ししない変換器）
        return true;
    }
    if ((A.variant == 16)) {
        A.variant = 12;
        send_variant();
        return true;
    } // 12 バイトの形しか知らない変換器もある
    // 両方とも断られた: 理由を聞く
    A.stage = S_SENSE;
    memset(A.sense, 0, sizeof A.sense);
    if ((!tuh_msc_request_sense(daddr, A.lun, A.sense, sense_done, 0)))
        finish(R_FAIL, W_SENSE_FAIL);
    return true;
}

static void send_variant(void) {
    memset(A.buf, 0, 512);
    memset((&A.cbw), 0, sizeof A.cbw);
    A.cbw.signature = MSC_CBW_SIGNATURE;
    A.cbw.tag = 0x41544149u; // "IATA"
    A.cbw.total_bytes = 512;
    A.cbw.dir = TUSB_DIR_IN_MASK;
    A.cbw.lun = A.lun;
    uint8_t *c = A.cbw.command;
    if ((A.variant ==
         V_RC16)) { // READ CAPACITY(16) = SERVICE ACTION IN(16) 9Eh / 10h、32 バイトちょうど
        A.cbw.total_bytes = 32;
        A.cbw.cmd_len = 16;
        c[0] = 0x9E;
        c[1] = 0x10;
        c[13] = 32;
        A.data_stalled = ((A.own_csw = false));
        A.checking = false;
        A.stage = S_CMD;
        A.started_ms = to_ms_since_boot(get_absolute_time());
        if ((!tuh_msc_scsi_command(usbata_daddr, (&A.cbw), A.buf, cmd_done, 0)))
            finish(R_FAIL, W_SEND);
        return;
    }
    if ((A.variant <=
         V_VPD80)) { // INQUIRY（標準 / EVPD=1 ページ 00h・80h）。標準のコマンドなので USB メモリにも安全
        // 【2026-10-09】求めた長さより短いデータ段（64 を求めて 11 が返る）のあと、CSW が届かなかった（機器の EP は止まって
        // いない。ホストのトグルがずれて CSW を捨て続けたと見ている）。頭の 4 バイトで長さを知り、ちょうどの長さで読む。
        // 標準の INQUIRY は 36 バイト（TinyUSB もマウントのときに 36 で聞いている）
        const uint8_t len =
            (((A.variant == V_INQ)
                  ? 36u
                  : (((A.variant == V_VPD0_HEAD) || (A.variant == V_VPD80_HEAD))
                         ? 4u
                         : (uint8_t)(4u + A.vpd_len))));
        A.cbw.total_bytes = len;
        A.cbw.cmd_len = 6;
        c[0] = 0x12;
        c[4] = len;
        if ((A.variant != V_INQ)) {
            c[1] = 0x01;
            c[2] = (((A.variant >= V_VPD80_HEAD) ? 0x80u : 0x00u));
        }
        A.data_stalled = ((A.own_csw = false));
        A.checking = false;
        A.stage = S_CMD;
        A.started_ms = to_ms_since_boot(get_absolute_time());
        if ((!tuh_msc_scsi_command(usbata_daddr, (&A.cbw), A.buf, cmd_done, 0)))
            finish(R_FAIL, W_SEND);
        return;
    }
    // 共通: プロトコル 4 = PIO Data-In、T_DIR=1（機器から）・BYT_BLOK=1（ブロック単位）・T_LENGTH=2（数はセクタ数の欄）
    if ((A.variant == 16)) {
        A.cbw.cmd_len = 16;
        c[0] = SAT_PT16;
        c[1] = ((4u << 1));
        c[2] = 0x0Eu;
        c[6] = 1;      // セクタ数 1
        c[13] = 0xA0u; // デバイスレジスタ（古い IDE はマスターの印を見る）
        c[14] = ATA_IDENTIFY;
    } else {
        A.cbw.cmd_len = 12;
        c[0] = SAT_PT12;
        c[1] = ((4u << 1));
        c[2] = 0x0Eu;
        c[4] = 1;
        c[8] = 0xA0u;
        c[9] = ATA_IDENTIFY;
    }
    A.data_stalled = ((A.own_csw = false));
    A.checking = false;
    A.stage = S_CMD;
    A.started_ms = to_ms_since_boot(get_absolute_time());
    if ((!tuh_msc_scsi_command(usbata_daddr, (&A.cbw), A.buf, cmd_done, 0)))
        finish(R_FAIL, W_SEND);
}

bool usbata_busy(void) {
    return usbata_on;
}
bool usbata_has_vpd89(void) {
    return A.has89;
}

bool usbata_identify(unsigned msc, uint8_t *buf, usbata_info_t *info,
                     const char **why) {
    const usbmsc_t *d = usbmsc_get(msc);
    if (((!d) || (!d->connected))) {
        *why = "no such drive";
        return false;
    }
    if (usbata_on) {
        *why = "busy";
        return false;
    }
    if ((!tuh_msc_ready(d->daddr))) {
        *why = "the drive is busy";
        return false;
    }
    A.ep_in =
        0; // bulk IN の番号はデータ段の完了で分かる（msch_xfer_cb の ep_addr）
    usbata_daddr = d->daddr;
    A.lun = d->lun;
    A.buf = buf;
    A.msc = (uint8_t)msc;
    A.result = R_WAIT;
    A.why = W_NONE;
    A.sense_key = ((A.asc = ((A.ascq = 0))));
    A.csw_status = 0;
    A.clear_pending = false;
    A.ntrace = 0;
    A.halts_found = 0;
    A.info = info;
    memset(info, 0, sizeof *info);
    A.rc16_sent = false;
    A.variant =
        V_INQ; // まず標準の INQUIRY（機器の種類・取り外せるか）、次に VPD の一覧
    A.has89 = false;
    usbata_on = true;
    send_variant();
    if (((!usbata_on) && (A.result == R_FAIL))) {
        *why = "could not send the command";
        return false;
    }
    return true;
}

int usbata_poll(char *text, unsigned n, unsigned *variant) {
    if (usbata_on) {
        const usbmsc_t *d = usbmsc_get(A.msc);
        if ((((!d) || (!d->connected)) || (d->daddr != usbata_daddr))) {
            A.stuck_stage = A.stage;
            remember_hang();
            finish(R_FAIL, W_GONE);
        } // 外れた（ホストの作り直しなど）
    }
    if (usbata_on) {
        if (A.clear_pending) {
            if ((A.stage >= S_RESET))
                reset_send();
            else
                clear_halt();
        } // 制御転送が塞がっていた: 出し直す
        const uint32_t waited =
            ((to_ms_since_boot(get_absolute_time()) - A.started_ms));
        if ((A.stage >= S_RESET)) {
            if ((waited > ATA_TIMEOUT_MS))
                finish(R_FAIL, W_TIMEOUT);
            else
                return 0;
        } // 立て直しも返らない
        if (((A.stage == S_SHORT) && (!A.checking)))
            check_halt(); // 塞がっていた: 出し直す
        if ((((((A.stage == S_DATA) || (A.stage == S_STATUS)) &&
               (!A.checking)) &&
              (!A.clear_pending)) &&
             ((to_ms_since_boot(get_absolute_time()) - A.stage_ms) >
              HALT_CHECK_MS))) {
            if ((!A.ep_in)) {
                const uint8_t a =
                    (((usbata_daddr < USBATA_ADDR_MAX) ? usbata_daddr : 0));
                A.ep_in = usbata_bot[a].ep_in;
            }
            if (A.ep_in)
                check_halt();
        } else if ((waited > ATA_TIMEOUT_MS)) {
            start_reset();
            return 0;
        } else
            return 0;
    }
    if ((A.result == R_OK)) {
        *variant = A.variant;
        return 1;
    }
    if ((A.result == R_INFO))
        return 2;
    if ((A.result != R_FAIL))
        return 0;
    switch (A.why) {
    case W_REFUSED:
        snprintf(
            text, n,
            "the drive refused ATA PASS-THROUGH (16 and 12): sense key %02X asc %02X ascq %02X%s",
            A.sense_key, A.asc, A.ascq,
            (((A.sense_key == 5) && (A.asc == 0x20))
                 ? " (no such command)"
                 : (((A.sense_key == 5) && (A.asc == 0x24)) ? " (invalid field)"
                                                            : "")));
        break;
    case W_EMPTY:
        snprintf(
            text, n,
            "the drive said OK but sent no IDENTIFY data (not passed through)");
        break;
    case W_TIMEOUT:
    case W_GONE: {
        // step = 0/1 は VPD の問い合わせ、16/12 は ATA PASS-THROUGH。events は 段/EP/結果/バイト数（GET_STATUS は段に C0h を足す）
        int k = ((
            (A.why == W_GONE)
                ? snprintf(text, n,
                           "the drive went away (step %u, stage %u, events:",
                           A.variant, A.stuck_stage)
                : snprintf(
                      text, n,
                      "no answer in %u ms, reset the drive (step %u, stage %u, events:",
                      ATA_TIMEOUT_MS, A.variant, A.stuck_stage)));
        for (unsigned i = 0; (((i < A.ntrace) && (k > 0)) && ((unsigned)k < n));
             (i++))
            k += snprintf((text + k), (n - (unsigned)k), " %u/%02x/%u/%u",
                          A.trace[i].stage, A.trace[i].ep, A.trace[i].ev,
                          A.trace[i].n);
        if (((k > 0) && ((unsigned)k < n)))
            snprintf((text + k), (n - (unsigned)k), ")");
        break;
    }
    case W_SEND:
        snprintf(text, n, "could not send the command");
        break;
    case W_SENSE_FAIL:
        snprintf(text, n, "refused (CSW status %u), and REQUEST SENSE failed",
                 A.csw_status);
        break;
    default:
        snprintf(text, n, "failed");
        break;
    }
    return -1;
}
