// USB ゲームパッド。詳細は usbpad.h を参照。

#include "input/usbpad.h"
#include "input/hid_report.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "host/hcd.h"
#include "host/hub.h"
#include "input/usbkbd.h"
#include "input/usblog.h"

// キー・診断からしか呼ばない関数はフラッシュに置く（2026-10-10、SRAM を空ける。USB の完了からは呼ばれない。CLAUDE.md の置き場所の決まり）
#define USBPAD_COLD __attribute__((section(".text.flashcold.usbpad"), noinline))

#define HID_UP_GENERIC_DESKTOP 0x01
#define HID_UP_BUTTON 0x09
#define HID_GD_JOYSTICK 0x04
#define HID_GD_GAMEPAD 0x05
#define HID_GD_X 0x30
#define HID_GD_HAT 0x39

// 解釈したフィールドの位置
typedef struct {
    uint8_t report_id; // 0 = レポートIDなし
    uint16_t bytes;    // レポート全体のバイト数（IDを含む）
    struct {
        uint16_t bit;
        uint8_t size;
        bool sign;
        int32_t lmin, lmax;
    } axis[USBPAD_AXES];
    struct {
        uint16_t bit;
        uint8_t size;
        int32_t lmin;
    } hat;
    struct {
        uint16_t bit;
        uint8_t count;
    } btn;
} padmap_t;

static usbpad_t pads[USBPAD_MAX];
static padmap_t maps[USBPAD_MAX];
static uint32_t
    pad_last_ms[USBPAD_MAX]; // 最後にレポートが来た時刻（幽霊の掃除用）

static const char *axis_name[USBPAD_AXES] = {"X", "Y", "Z", "Rx", "Ry", "Rz"};
const char *usbpad_axis_name(unsigned a) {
    return (((a < USBPAD_AXES) ? axis_name[a] : "?"));
}

// レポート記述子を走査して、軸・ハット・ボタンの位置を求める。
// マウス側（usbmouse.c）と同じ考え方だが、こちらは論理範囲も覚えて正規化に使う。
static bool parse_pad(const uint8_t *d, uint16_t len, padmap_t *m,
                      bool *is_pad) {
    memset(m, 0, sizeof *m);
    *is_pad = false;

    uint16_t usage[24];
    uint8_t usage_n = 0;
    uint32_t usage_page = 0, usage_min = 0, usage_max = 0;
    uint32_t rep_size = 0, rep_count = 0;
    int32_t lmin = 0, lmax = 0;
    uint8_t rep_id = 0;
    uint16_t bit = 0;
    bool got = false;

    for (uint16_t i = 0; (i < len);) {
        const uint8_t head = d[(i++)];
        if ((head == 0xFE)) { // ロングアイテムは読み飛ばす
            if (((i + 1) >= len))
                break;
            i = (uint16_t)((i + 2) + d[i]);
            continue;
        }
        uint8_t size = ((head & 0x03));
        if ((size == 3))
            size = 4;
        if (((i + size) > len))
            break;
        uint32_t val = 0;
        for (uint8_t k = 0; (k < size); (k++))
            val |= (((uint32_t)d[(i + k)] << (8 * k)));
        i = (uint16_t)(i + size);
        // 論理値は符号つきで読む必要がある（-1 などが入る）
        int32_t sval = (int32_t)val;
        if (((size == 1) && (val & 0x80)))
            sval = (int32_t)(val | 0xFFFFFF00u);
        else if (((size == 2) && (val & 0x8000)))
            sval = (int32_t)(val | 0xFFFF0000u);
        const uint8_t type = (((head >> 2) & 0x03));
        const uint8_t tag = (((head >> 4) & 0x0F));

        if ((type == 1)) { // グローバル
            switch (tag) {
            case 0x0:
                usage_page = val;
                break;
            case 0x1:
                lmin = sval;
                break;
            case 0x2:
                lmax = sval;
                break;
            case 0x7:
                rep_size = val;
                break;
            case 0x8: // Report ID
                if ((rep_id != (uint8_t)val)) {
                    if (got)
                        goto done; // 目的のレポートは読み終わった
                    rep_id = (uint8_t)val;
                    bit = 0;
                }
                break;
            case 0x9:
                rep_count = val;
                break;
            default:
                break;
            }
        } else if ((type == 2)) { // ローカル
            switch (tag) {
            case 0x0:
                if ((usage_n < count_of(usage)))
                    usage[(usage_n++)] = (uint16_t)val;
                break;
            case 0x1:
                usage_min = val;
                break;
            case 0x2:
                usage_max = val;
                break;
            default:
                break;
            }
        } else if ((type == 0)) { // メイン
            if ((tag == 0xA)) {   // Collection
                // Application コレクションの用途で、パッドかどうかを見分ける
                if ((((usage_page == HID_UP_GENERIC_DESKTOP) && usage_n) &&
                     ((usage[0] == HID_GD_JOYSTICK) ||
                      (usage[0] == HID_GD_GAMEPAD))))
                    *is_pad = true;
            } else if ((tag == 0x8)) { // Input
                const bool constant = (((val & 0x01) != 0));
                for (uint32_t f = 0; (f < rep_count); (f++)) {
                    uint32_t u = 0;
                    if (usage_n)
                        u = usage[((f < usage_n) ? f
                                                 : (uint32_t)(usage_n - 1))];
                    else if ((usage_max >= usage_min))
                        u = ((usage_min + f));
                    if ((!constant)) {
                        if (((usage_page == HID_UP_BUTTON) &&
                             (!m->btn.count))) {
                            m->btn.bit = bit;
                            m->btn.count =
                                (uint8_t)((rep_count > 32) ? 32 : rep_count);
                            got = true;
                        } else if ((usage_page == HID_UP_GENERIC_DESKTOP)) {
                            if (((u >= HID_GD_X) &&
                                 (u < (HID_GD_X + USBPAD_AXES)))) {
                                const unsigned a = ((u - HID_GD_X));
                                if ((!m->axis[a].size)) {
                                    m->axis[a].bit = bit;
                                    m->axis[a].size = (uint8_t)rep_size;
                                    m->axis[a].sign = ((lmin < 0));
                                    m->axis[a].lmin = lmin;
                                    m->axis[a].lmax = lmax;
                                    got = true;
                                }
                            } else if (((u == HID_GD_HAT) && (!m->hat.size))) {
                                m->hat.bit = bit;
                                m->hat.size = (uint8_t)rep_size;
                                m->hat.lmin = lmin;
                                got = true;
                            }
                        }
                    }
                    bit = (uint16_t)(bit + rep_size);
                }
            }
            usage_n = 0;
            usage_min = ((usage_max = 0)); // ローカルはメインごとに捨てる
        }
    }
done:
    if ((!got))
        return false;
    m->report_id = rep_id;
    m->bytes = (uint16_t)(((bit + 7) / 8) + (rep_id ? 1 : 0));
    return true;
}

// ---- DualShock 3（054C:0268）専用の初期化（2026-09-25） ----
//
// DS3 は**有効化コマンドを受け取るまで入力レポートを一切出さない**。
// Linux の hid-sony も同じことをしている。USB では:
//   SET_REPORT(Feature, レポートID 0xF4, {0x42, 0x0C, 0x00, 0x00})
// これで「動作モード」に入り、49バイトのレポート（ID 1）を送り始める。
// レポートの並び自体は記述子どおりなので、解析結果をそのまま使える。
//
// あわせて出力レポート（ID 0x01、48バイト）で**振動を止めて LED を1番だけ点ける**。
// 初期化しないと振動モーターが回りっぱなしになることがある（実機で発生した）。
#define PAD_STALE_MS 2000 // これだけレポートが来なければ「もう居ない」とみなす
#define DS3_VID 0x054C
#define DS3_PID 0x0268

static void ds3_demo_tick(uint32_t now); // 前方宣言
static void ds3_send_out(void);          // 前方宣言
static void ds3_resume_in(void);         // 前方宣言
static bool ds3_out_pending; // 出力レポートを出せなかった（あとで出し直す）
static bool ds3_in_parked;   // 入力転送を取り下げてある（送信後に張り直す）
// 【重要・2026-09-25 実測】既定は **false（制御転送）**。
// 割り込み OUT を1回使っただけで、**同じ機器の割り込み IN が永久に止まる**
// （毎秒100件流れていた入力が、送信直後から13秒まったく増えない）。
// RP2350 のホストは、1台の機器に対して割り込み IN と OUT を同時に扱えないらしい。
// Linux の hid-sony も USB Host Shield 2.0 も制御転送（SET_REPORT）で送っている。
// `;` キーで切り替えられる（切り分け用。入れると入力が死ぬので戻すには R が要る）。
static bool ds3_use_int_out;

// ---- Nintendo Switch Pro コントローラ（2026-09-25） ----
//
// 【重要】USB でつないだ Pro コントローラは、**ハンドシェイクを受け取らないと自分で
// 接続し直す**（バスパワーのハブでは24秒に3回、別アドレスで現れて枠を食い潰した。
// セルフパワーにしたら止まった）。入力レポートも出さない。
//
// 【重要・記述子から判明】出力レポートは**番号つきで、いずれも63バイト固定**:
//   85 01 ... 95 3f 91 83   レポートID 0x01（副命令つき）
//   85 10 ...               レポートID 0x10
//   85 80 ...               レポートID 0x80（ハンドシェイク）
//   85 82 ...               レポートID 0x82
// したがって送るのは**先頭にレポートID を置いた64バイト**。
// 2バイトの短いパケットで送っていたときは、割り込み OUT が永久に完了しなかった。
//
// 手順（レポートID 0x80 のペイロード1バイト目）:
//   01 … 状態の問い合わせ / 02 … ハンドシェイク / 03 … ボーレート /
//   02 … もう一度ハンドシェイク / 04 … **USB を強制**（これが無いと時間切れで接続し直す）
// そのあと レポートID 0x01 の副命令で入力レポート形式を 0x30（フル）にする。
#define SW_VID 0x057E
#define SW_PID_PRO 0x2009
#define SW_PID_JOY_L 0x2006
#define SW_PID_JOY_R 0x2007

#define SW_REPORT_LEN 64 // レポートID 1 + ペイロード 63
static const uint8_t sw_cmd[] = {0x01, 0x02, 0x03, 0x02, 0x04};
#define SW_STEP_MS 60 // 各段階の間隔。詰めると取りこぼす

static uint8_t sw_daddr, sw_inst;
static uint8_t sw_step; // 次に送る段階（count_of(sw_cmd) を超えたら副命令）
static uint32_t sw_next_ms;
static uint8_t sw_counter; // 副命令の連番（下位4bit）
static uint8_t sw_buf[SW_REPORT_LEN];
static uint8_t sw_report_id; // いま送っているレポートID
static bool sw_ready;        // 手順を送り終えた

#define SW_SEND_TIMEOUT_MS 400 // 完了を待つ上限
#define SW_MAX_TRIES 3         // 1段階あたりの試行回数
#define SW_BLOCKED_MS 2000     // これだけ出せないままなら経路を変える／出直す
#define SW_GIVEUP_WAIT_MS 5000 // 出直すまでの間
#define SW_GIVEUP_MAX 6        // これだけ出直しても駄目なら止める

static bool sw_in_flight;
static uint32_t sw_sent_ms;
static uint8_t sw_tries;
static bool sw_use_ctrl;       // 割り込み OUT が駄目なら制御転送へ
static uint32_t sw_blocked_ms; // 「出せない」が続き始めた時刻（0 = 出せている）
static uint8_t sw_giveups;

// 【診断・2026-11-29】2 段目ハブの先で、パッドがいつ・何を返したか。
// OUT の完了が来ないのか、パッドが 0x81 を返しているのかを分ける。
static uint8_t sw_depth; // 親ハブの段数（直結=0）
static uint32_t sw_mount_ms;
static uint32_t sw_first_in_ms; // 最初の入力レポートの時刻（0 = まだ）
static uint32_t sw_last_in_ms;
static uint16_t sw_in_count;  // ハンドシェイク前後の入力レポート数
static uint8_t sw_last_in_id; // 最後の入力レポートの先頭バイト

static bool sw_is(uint16_t vid, uint16_t pid) {
    return (
        ((vid == SW_VID) && (((pid == SW_PID_PRO) || (pid == SW_PID_JOY_L)) ||
                             (pid == SW_PID_JOY_R))));
}

// ルートから何段目のハブの先にいるか（直結=0、1段目=1、2段目=2）。
// 2 段目だけ症状が変わるので、切り分けのログに残す（2026-11-29）。
static unsigned pad_hub_depth(uint8_t daddr) {
    unsigned depth = 0;
    uint8_t child = daddr;
    for (unsigned i = 0; (i < 4); (i++)) {
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(child, (&ti));
        if ((!ti.hub_addr))
            break;
        depth++;
        child = ti.hub_addr;
    }
    return depth;
}

// いまの段階の中身を sw_buf に作る（先頭がレポートID、全体で64バイト）
static void sw_build(void) {
    memset(sw_buf, 0, sizeof sw_buf);
    if ((sw_step < count_of(sw_cmd))) {
        sw_report_id = 0x80;
        sw_buf[0] = 0x80;
        sw_buf[1] = sw_cmd[sw_step];
        return;
    }
    sw_report_id = 0x01;
    sw_buf[0] = 0x01; // 副命令つきの出力レポート
    sw_buf[1] = (((sw_counter++) & 0x0F));
    sw_buf[10] = 0x03; // 副命令: 入力レポート形式の設定
    sw_buf[11] = 0x30; // 0x30 = フル（ボタン + スティック + 加速度）
}

/*
 * SET_REPORT を制御転送で送る。以前は生の `tuh_control_xfer` で wIndex=0 にしていたが、
 * HID の SET_REPORT の wIndex は**インタフェース番号**で、0 ではない（Switch Pro は
 * HID のインスタンスが 2）。`tuh_hid_set_report()` に任せると、その機器の itf_num を
 * 使ってくれる。データはレポート ID を除いた 63 バイト（ID は wValue に入る）。
 */
static bool sw_send_ctrl(void) {
    /*
     * 制御の SET_REPORT は、レポート ID を wValue に入れ、データは
     * レポート ID を除いた 63 バイト（HID の決まり）。
     * このパッドは制御の SET_REPORT に応答しないので、実際は interrupt が主。
     */
    return tuh_hid_set_report(sw_daddr, sw_inst, sw_report_id,
                              HID_REPORT_TYPE_OUTPUT, (sw_buf + 1),
                              (SW_REPORT_LEN - 1u));
}

static void sw_advance(uint32_t now) {
    sw_in_flight = false;
    sw_tries = 0;
    if ((sw_step < count_of(sw_cmd))) {
        sw_step++;
        sw_next_ms = ((now + SW_STEP_MS));
    } else {
        printf("[pad] Switch Pro: handshake done (input report mode 0x30)\n");
        sw_ready = true;
    }
}

// 定期的に呼ぶ。1段階ずつ間隔をあけて送る
static void sw_tick(uint32_t now) {
    if (((!sw_daddr) || sw_ready))
        return;

    if (sw_in_flight) { // 完了待ち
        if (((int32_t)(now - sw_sent_ms) < SW_SEND_TIMEOUT_MS))
            return;
        sw_in_flight = false;
        printf("[pad] Switch Pro: step %u got no reply in %u ms"
               " (%s, depth=%u, inputs=%u, last=%02x, since=%u ms)\n",
               sw_step, (unsigned)SW_SEND_TIMEOUT_MS,
               (sw_use_ctrl ? "control" : "interrupt"), (unsigned)sw_depth,
               (unsigned)sw_in_count, (unsigned)sw_last_in_id,
               (unsigned)(sw_last_in_ms ? (now - sw_last_in_ms) : 0xFFFFu));
        // 【外れ・2026-09-25】ここで `tuh_edpt_abort_xfer(sw_daddr, 0x01)` を呼んで
        // 詰まった割り込み OUT を取り下げる、を試したが**システムごと停止した**
        // （ウォッチドッグが毎回再起動した）。RP2350 の HCD の中止処理は、
        // 割り込みで駆動されるエンドポイントには使えないらしい。**呼ばないこと。**
        if (((++sw_tries) >= SW_MAX_TRIES)) {
            sw_tries = 0;
            if ((!sw_use_ctrl)) {
                sw_use_ctrl = true;
                printf("[pad] Switch Pro: the interrupt OUT never completes"
                       " -- switching to control transfers\n");
            } else {
                printf(
                    "[pad] Switch Pro: step %u fails on both paths -- stopping\n",
                    sw_step);
                sw_daddr = 0;
                return;
            }
        }
        sw_next_ms = now;
        return;
    }
    if (((int32_t)(now - sw_next_ms) < 0))
        return;

    sw_build();

    /*
     * 【重要・2026-11-29】完了コールバックは送信の直後に来る。以前は送信を始めて
     * `printf` した後に `sw_in_flight` を立てていたため、UART の出力中に完了が来ると
     * 取りこぼし、400ms の時間切れに見えていた（パッドは実際に 0x81 を返している）。
     * 送信の前に印を立て、started が false のときだけ戻す。
     */
    sw_in_flight = true;
    sw_sent_ms = now;

    const bool started =
        ((sw_use_ctrl ? sw_send_ctrl()
                      : (tuh_hid_send_ready(sw_daddr, sw_inst) &&
                         tuh_hid_send_report(sw_daddr, sw_inst, 0, sw_buf,
                                             SW_REPORT_LEN))));
    if ((!started)) {
        sw_in_flight = false;
        // 【重要】出せないまま黙って回り続けてはいけない。時間切れの判定にも入らないので
        // **永久に無言で待つ**（実測で26秒無反応）。「始められない」側にも上限が要る。
        if ((!sw_blocked_ms))
            sw_blocked_ms = now;
        else if (((int32_t)(now - sw_blocked_ms) > SW_BLOCKED_MS)) {
            sw_blocked_ms = 0;
            if ((!sw_use_ctrl)) {
                sw_use_ctrl = true;
                printf(
                    "[pad] Switch Pro: cannot start on the interrupt endpoint"
                    " -- switching to control transfers\n");
            } else if (((++sw_giveups) >= SW_GIVEUP_MAX)) {
                printf(
                    "[pad] Switch Pro: the control pipe stays busy -- stopping\n");
                sw_daddr = 0;
            } else {
                printf("[pad] Switch Pro: the control pipe is busy"
                       " -- retrying in %u ms (%u/%u)\n",
                       (unsigned)SW_GIVEUP_WAIT_MS, (unsigned)sw_giveups,
                       (unsigned)SW_GIVEUP_MAX);
                sw_step = 0;
                sw_use_ctrl = false; // 割り込み OUT からやり直す
                sw_next_ms = ((now + SW_GIVEUP_WAIT_MS));
            }
        }
        sw_next_ms = ((now + 20));
        return;
    }
    sw_blocked_ms = 0;
    printf("[pad] Switch Pro: sent id=%02x cmd=%02x (%u bytes, %s,"
           " depth=%u, inputs=%u, last=%02x)\n",
           sw_buf[0], sw_buf[1], (unsigned)SW_REPORT_LEN,
           (sw_use_ctrl ? "control" : "interrupt"), (unsigned)sw_depth,
           (unsigned)sw_in_count, (unsigned)sw_last_in_id);
}

static const uint8_t ds3_enable[4] = {0x42, 0x0C, 0x00, 0x00};
// DS3 の出力レポート（ID 0x01、48バイト）の並び（Linux の hid-sony と同じ）:
//   [0]       予約（Linux は 0x01 を入れるが、実機では 0x00 のときだけ振動した）
//   [1]       小さいモーター（右）の継続時間  0xFF = 連続（常に 0xFF でよい）
//   [2]       小さいモーター（右）のオン/オフ  0 または 1
//   [3]       大きいモーター（左）の継続時間  0xFF = 連続
//   [4]       大きいモーター（左）の強さ       0..255
//   [5]-[8]   予約
//   [9]       LED のビットマスク（bit1 = LED1）
//   [10]-[29] LED 4本ぶんの点灯パターン（5バイトずつ）
#define DS3_OUT_RIGHT_DUR 1
#define DS3_OUT_RIGHT_ON 2
#define DS3_OUT_LEFT_DUR 3
#define DS3_OUT_LEFT_FORCE 4
#define DS3_OUT_LEDS 9

// 【重要】Linux の hid-sony の既定レポートに合わせてある。
// `[0]` は 0x01、継続時間（`[1]` `[3]`）は**常に 0xFF**。
// ここを 0 にすると LED は効くのに振動だけ来なかった（実機で確認）。
static const uint8_t ds3_out[48] = {
    0x00, 0xFF, 0x00, 0xFF, 0x00, // 予約=0x00、小: 時間0xFF/停止、大: 時間0xFF/強さ0
    0x00, 0x00, 0x00, 0x00,
    0x02,                         // LED のビットマスク（0x02 = LED1）
    0xFF, 0x27, 0x10, 0x00, 0x32, // LED4 の点灯パターン
    0xFF, 0x27, 0x10, 0x00, 0x32, // LED3
    0xFF, 0x27, 0x10, 0x00, 0x32, // LED2
    0xFF, 0x27, 0x10, 0x00, 0x32, // LED1
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static uint8_t ds3_buf[48]; // 転送中も生きている必要がある
static uint8_t ds3_stage; // 0=なし 1=有効化の返事待ち 2=出力レポートの返事待ち
static uint8_t ds3_daddr, ds3_inst;
static uint8_t ds3_tries;       // 有効化を試した回数
static bool ds3_enabled;        // 有効化が通った（通ったらもう送らない）
static uint32_t ds3_started_ms; // いまの段階を始めた時刻（時間切れ判定用）
static uint32_t ds3_retry_ms;   // 次に試してよい時刻

// 【重要】応答しない機器（DS3 の ID を名乗る PS2 変換アダプタ等）に当たると、
// 制御転送が返ってこないままになる。上限と時間切れを設けて、
// 「詰まり検出 -> ホスト作り直し -> 再マウント -> また送る」の堂々巡りを避ける。
#define DS3_MAX_TRIES 3       // 実際に出せた回数の上限
#define DS3_TIMEOUT_MS 2000   // 返事を待つ時間
#define DS3_RETRY_MS 3000     // 返事が来なかったときの間隔
#define DS3_BUSY_RETRY_MS 200 // 制御転送が塞がっていたときの間隔（数えない）
#define DS3_SETTLE_MS 500     // マウント直後、列挙が落ち着くのを待つ

static void ds3_send_enable(void) {
    memcpy(ds3_buf, ds3_enable, sizeof ds3_enable);
    ds3_stage = 1;
    ds3_started_ms = to_ms_since_boot(get_absolute_time());
    if ((!tuh_hid_set_report(ds3_daddr, ds3_inst, 0xF4, HID_REPORT_TYPE_FEATURE,
                             ds3_buf, sizeof ds3_enable))) {
        // 【重要】列挙の直後は制御転送が塞がっているのが普通。
        // これを「試行」に数えると、相手が応答する前に上限を使い切ってしまう
        // （実測で発生した）。数えず、短い間隔で出し直す。
        ds3_stage = 0;
        ds3_resume_in();
        ds3_retry_ms = ((ds3_started_ms + DS3_BUSY_RETRY_MS));
        return;
    }
    ds3_tries++; // 実際に出せたものだけ数える
    sgnano_usb_log(
        "[pad] DualShock 3: enable command (feature 0xF4), try %u/%u\n",
        ds3_tries, (unsigned)DS3_MAX_TRIES);
}

// 定期的に呼ぶ。返事が来ないまま時間が過ぎたら打ち切り、必要なら試し直す
void usbpad_task(void) {
    const uint32_t now_sw = to_ms_since_boot(get_absolute_time());
    sw_tick(now_sw); // Switch Pro のハンドシェイク

    if ((!ds3_daddr))
        return;
    const uint32_t now = now_sw;
    ds3_demo_tick(now);

    if (((!ds3_stage) && ds3_out_pending))
        ds3_send_out(); // 出せなかったぶんを出し直す

    if (ds3_stage) { // 返事待ち
        if (((int32_t)(now - ds3_started_ms) < DS3_TIMEOUT_MS))
            return;
        sgnano_usb_log(
            "[pad] DualShock 3: no reply in %u ms -- giving up this try\n",
            (unsigned)DS3_TIMEOUT_MS);
        // 中身を見たいときは `-DSGNANO_USB_LOG_RAM=ON` でビルドして `u` キーで吐く。
        // ここで毎回吐くと UART を塞いで測定そのものが乱れる。
        ds3_stage = 0;
        ds3_retry_ms = ((now + DS3_RETRY_MS));
        return;
    }
    if (ds3_enabled)
        return; // もう有効化できている
    if ((!SGNANO_PAD_DS3_AUTO))
        return; // 自動送信が無効
    if ((ds3_tries >= DS3_MAX_TRIES))
        return; // 上限
    // 【重要・2026-09-25】**この DS3 自身**のレポートだけを見ること。
    // 「どれか1台でも流れていれば不要」にしていたため、F310 を同時につなぐと
    // そちらの数件で止まってしまい、**DS3 の有効化が一度も送られなかった**（実測）。
    // 台数が増えて初めて出る不具合。
    if (usbpad_has_reports(ds3_daddr))
        return; // もう流れているので不要
    if ((ds3_retry_ms && ((int32_t)(now - ds3_retry_ms) < 0)))
        return;
    ds3_send_enable();
}

// いまの振動の設定（次に出力レポートを送るときに反映する）
static uint8_t ds3_right_on, ds3_left_force;

static uint8_t ds3_sent_right,
    ds3_sent_left;              // 実際に送った値（完了時の表示用）
static uint8_t ds3_leds = 0x02; // 点灯させる LED（bit1=LED1 … bit4=LED4）

// 継続時間と並びは掃引で変えられるようにしてある（既定は Host Shield 流・0xFF）
static uint8_t ds3_dur = 0xFF; // モーターの継続時間（0xFF = 連続）
static uint8_t
    ds3_layout; // 0 = Host Shield 流、1 = Linux hid-sony 流（1バイトずれる）
static uint8_t
    ds3_raw_small; // 小モーターに書く生の値（0 なら on/off の 0x01 を使う）

static void ds3_send_out(void) {
    ds3_sent_right = ds3_right_on;
    ds3_sent_left = ds3_left_force;

    const uint8_t small =
        ((ds3_raw_small ? (ds3_right_on ? ds3_raw_small : 0x00)
                        : (ds3_right_on ? 0x01 : 0x00)));
    if ((ds3_layout == 0)) {
        // Host Shield 流: [0]=0x00、[1..4]=右時間/右強さ/左時間/左強さ、[9]=LED
        memcpy(ds3_buf, ds3_out, sizeof ds3_out);
        ds3_buf[DS3_OUT_RIGHT_DUR] = ds3_dur;
        ds3_buf[DS3_OUT_RIGHT_ON] = small;
        ds3_buf[DS3_OUT_LEFT_DUR] = ds3_dur;
        ds3_buf[DS3_OUT_LEFT_FORCE] = ds3_left_force;
        ds3_buf[DS3_OUT_LEDS] = ds3_leds;
    } else {
        // Linux 流: 先頭にレポートID 0x01 が入るぶん、全体が1バイト後ろへずれる
        memcpy((ds3_buf + 1), ds3_out, (sizeof ds3_out - 1));
        ds3_buf[0] = 0x01; // レポートID（データにも入れる）
        ds3_buf[1] = 0x01; // rumble.padding
        ds3_buf[2] = ds3_dur;
        ds3_buf[3] = small;
        ds3_buf[4] = ds3_dur;
        ds3_buf[5] = ds3_left_force;
        ds3_buf[(DS3_OUT_LEDS + 1)] = ds3_leds;
    }
    ds3_stage = 2;
    // 【重要・2026-09-25 実測】出力レポートを送ると、入力も出力も同時に止まる。
    // **割り込み OUT でも制御転送でもまったく同じ**なので、経路の問題ではなく
    // 「割り込み IN が走っている機器へ別の転送を重ねられない」ということらしい。
    // そこで、送信の前に入力転送を**ドライバに知らせたうえで**取り下げ、
    // 送信が終わったら張り直す。
    // （レジスタを直接叩いて止めるのは外れだった。ドライバが転送中だと思ったままになり、
    //   戻しても再開しない。取り下げは `tuh_edpt_abort_xfer()` で正式に行うこと。）
    // 【外れ・2026-09-25】ここで `tuh_edpt_abort_xfer(ds3_daddr, 0x81)` を呼んで
    // 入力転送を取り下げてから送る、も試したが**さらに悪化した**（入力が最初から0件で、
    // 張り直しても戻らない）。列挙の直後はまだ入力転送が張られていないので、
    // そこで取り下げるとドライバの状態が合わなくなるらしい。**呼ばないこと。**
    if (ds3_use_int_out) {
        // 【重要】塞がっていても**制御転送に落とさない**。落とすと、そこで詰まって
        // 以後すべての制御転送が返らなくなり、パッドの入力まで止まる（実測）。
        // 出せるようになるまで印を立てて待つ。
        // 【重要】`ds3_stage` は**制御転送の返事待ち**を表すものなので、こちらでは使わない。
        // 使うと、割り込み OUT の完了が来るまでの間に制御転送の時間切れ（2秒）が働いて
        // 「返事が来ない」と誤って報告する（実測で毎段階出た）。
        ds3_stage = 0;
        ds3_resume_in();
        ds3_out_pending = (!(tuh_hid_send_ready(ds3_daddr, ds3_inst) &&
                             tuh_hid_send_report(ds3_daddr, ds3_inst, 0x01,
                                                 ds3_buf, sizeof ds3_out)));
        return;
    }
    if ((!tuh_hid_set_report(ds3_daddr, ds3_inst, 0x01, HID_REPORT_TYPE_OUTPUT,
                             ds3_buf, sizeof ds3_out))) {
        // 【重要・2026-09-25】ここで諦めてはいけない。制御転送が塞がっているだけなので、
        // 印を立てて `usbpad_task()` から出し直す。**無言で捨てていたせいで、
        // 掃引の14段階のうち9段階が機器に届いていなかった**（実測）。
        ds3_stage = 0;
        ds3_resume_in();
        ds3_out_pending = true;
    } else {
        ds3_out_pending = false;
    }
}

// HID の SET_PROTOCOL(report) を生の制御転送で送る。
// `tuh_hid_set_protocol()` は protocol=none のインタフェースを拒むので、自前で組む。
// 仕様上、非 boot 機器には無効な要求だが、TinyUSB が boot 機器にだけ送っている唯一の
// 違いなので、試す価値がある。
static void set_proto_done(tuh_xfer_t *xfer) {
    printf(
        "[pad] set_protocol: %s\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")));
}

void usbpad_set_protocol_report(unsigned idx) {
    {
        const unsigned i = idx;
        if (((i >= USBPAD_MAX) || (!pads[i].connected))) {
            printf("[pad] %u: no gamepad\n", i);
            return;
        }
        static tusb_control_request_t req;
        req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_CLASS,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0x0B,        // SET_PROTOCOL
            .wValue = tu_htole16(1), // 1 = report protocol
            .wIndex = 0,             // インタフェース番号
            .wLength = 0,
        };
        tuh_xfer_t xfer = {.daddr = pads[i].daddr,
                           .ep_addr = 0,
                           .setup = (&req),
                           .buffer = NULL,
                           .complete_cb = set_proto_done,
                           .user_data = 0};
        printf("[pad] %u: SET_PROTOCOL(report)\n", i);
        if ((!tuh_control_xfer((&xfer))))
            printf("[pad] set_protocol: could not start\n");
    }
}

// 機器に「いまどの設定で動いているか」を聞く（GET_CONFIGURATION）。
// 0 が返れば**未設定**で、エンドポイントへの問い合わせを無視するのは当然ということになる。
static uint8_t cfg_buf[1];
static void get_cfg_done(tuh_xfer_t *xfer) {
    printf(
        "[pad] GET_CONFIGURATION: %s value=%u (%u bytes)\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")),
        (unsigned)cfg_buf[0], (unsigned)xfer->actual_len);
}

// 【切り分け】成功実績のある GET_DESCRIPTOR(device) を、**要求長だけ変えて**投げる。
// 18バイトは確実に成功するのに GET_CONFIGURATION(1バイト) や GET_REPORT が
// 0バイトになる、という観測から「短い制御 IN が壊れているのでは」を確かめる。
static uint8_t len_buf[32];
static uint16_t len_want;
static void len_done(tuh_xfer_t *xfer) {
    unsigned untouched = 0;
    for (unsigned i = 0; ((i < len_want) && (i < sizeof len_buf)); (i++))
        if ((len_buf[i] == 0xAA))
            untouched++;
    printf(
        "[pad] ctrl IN wLength=%u: %s actual=%u %s:", (unsigned)len_want,
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")),
        (unsigned)xfer->actual_len,
        ((untouched == len_want) ? "NOTHING WRITTEN" : "data"));
    for (unsigned i = 0; ((i < len_want) && (i < 18)); (i++))
        printf(" %02x", len_buf[i]);
    printf("\n");
}

// 要求長を巡回して投げる（1, 2, 4, 8, 18）
void usbpad_ctrl_in_len(void) {
    static const uint16_t pat[] = {1, 2, 4, 8, 18};
    static unsigned k;
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        if ((!pads[i].connected))
            continue;
        len_want = pat[k];
        k = (((k + 1u) % count_of(pat)));
        memset(len_buf, 0xAA, sizeof len_buf);
        static tusb_control_request_t req;
        req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_IN},
            .bRequest = 0x06,             // GET_DESCRIPTOR
            .wValue = tu_htole16(0x0100), // Device descriptor
            .wIndex = 0,
            .wLength = tu_htole16(len_want),
        };
        tuh_xfer_t xfer = {.daddr = pads[i].daddr,
                           .ep_addr = 0,
                           .setup = (&req),
                           .buffer = len_buf,
                           .complete_cb = len_done,
                           .user_data = 0};
        if ((!tuh_control_xfer((&xfer))))
            printf("[pad] ctrl IN: could not start\n");
        return;
    }
    printf("[pad] no gamepad\n");
}

// 【仮説・2026-09-25】epx（制御用 EP）は全機器で共用なのに、`hcd_setup_send()` は
// `ep->wMaxPacketSize` に**前回の機器の値**を使い回す。パッドの EP0 は 8 バイト、
// キーボードは 64 バイトなので、キーボードの列挙後はパッドへの制御転送が
// 64 バイト設定のまま行われている可能性がある。
// 正しいサイズで開き直してから制御転送を試す。
USBPAD_COLD void usbpad_reopen_ep0(unsigned size) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        if ((!pads[i].connected))
            continue;
        printf("[pad] %u: re-opening EP0 with size %u\n", i, size);
        // usbh_edpt_control_open() は static なので、同じ内容を公開 API で作る
        tusb_desc_endpoint_t ep0 = {
            .bLength = sizeof(tusb_desc_endpoint_t),
            .bDescriptorType = TUSB_DESC_ENDPOINT,
            .bEndpointAddress = 0,
            .bmAttributes = {.xfer = TUSB_XFER_CONTROL},
            .wMaxPacketSize = (uint16_t)size,
            .bInterval = 0,
        };
        if ((!tuh_edpt_open(pads[i].daddr, (&ep0))))
            printf("[pad] %u: tuh_edpt_open(EP0) failed\n", i);
        return;
    }
    printf("[pad] no gamepad\n");
}

void usbpad_get_configuration(void) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        if ((!pads[i].connected))
            continue;
        static tusb_control_request_t req;
        cfg_buf[0] = 0xAA;
        req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_IN},
            .bRequest = 0x08, // GET_CONFIGURATION
            .wValue = 0,
            .wIndex = 0,
            .wLength = tu_htole16(1),
        };
        tuh_xfer_t xfer = {.daddr = pads[i].daddr,
                           .ep_addr = 0,
                           .setup = (&req),
                           .buffer = cfg_buf,
                           .complete_cb = get_cfg_done,
                           .user_data = 0};
        if ((!tuh_control_xfer((&xfer))))
            printf("[pad] GET_CONFIGURATION: could not start\n");
        return;
    }
    printf("[pad] no gamepad\n");
}

// 設定を入れ直す（SET_CONFIGURATION 1）
static void set_cfg_done(tuh_xfer_t *xfer) {
    printf(
        "[pad] SET_CONFIGURATION(1): %s\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")));
}

void usbpad_set_configuration(void) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        if ((!pads[i].connected))
            continue;
        static tusb_control_request_t req;
        req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE,
                                  .type = TUSB_REQ_TYPE_STANDARD,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0x09, // SET_CONFIGURATION
            .wValue = tu_htole16(1),
            .wIndex = 0,
            .wLength = 0,
        };
        tuh_xfer_t xfer = {.daddr = pads[i].daddr,
                           .ep_addr = 0,
                           .setup = (&req),
                           .buffer = NULL,
                           .complete_cb = set_cfg_done,
                           .user_data = 0};
        if ((!tuh_control_xfer((&xfer))))
            printf("[pad] SET_CONFIGURATION: could not start\n");
        return;
    }
    printf("[pad] no gamepad\n");
}

// LED を切り替える（出力レポートが本当に反映されているかの確認用）。
// bit1=LED1, bit2=LED2, bit3=LED3, bit4=LED4
USBPAD_COLD void usbpad_ds3_leds(uint8_t mask) {
    if ((!ds3_daddr)) {
        printf("[pad] no DualShock 3\n");
        return;
    }
    ds3_leds = mask;
    printf("[pad] DualShock 3: LEDs -> %02x\n", mask);
    if ((!ds3_stage))
        ds3_send_out();
}

// 振動を設定する。right は小さいモーター（オン/オフ）、left は大きいモーター（0..255）
USBPAD_COLD void usbpad_ds3_rumble(uint8_t right_on, uint8_t left_force) {
    if ((!ds3_daddr)) {
        printf("[pad] no DualShock 3\n");
        return;
    }
    ds3_right_on = ((right_on ? 1 : 0));
    ds3_left_force = left_force;
    printf("[pad] DualShock 3: rumble right=%u left=%u\n", ds3_right_on,
           ds3_left_force);
    if (ds3_stage) {
        printf("[pad] DualShock 3: busy, will apply later\n");
        return;
    }
    ds3_send_out();
}

// ---- 振動の掃引（`.` キー） ----
// 【重要・2026-09-25】LED（`[9]`）は効くのに振動だけ来ない、という状態が続いている。
// 並びそのものは LED で裏が取れているので、疑うべきは**継続時間の値と強さの与え方**。
// 流儀が2つあるので、両方と、継続時間の候補をまとめて順に試す:
//   - Host Shield 流: [0]=0x00 / [1..4]=右時間・右強さ・左時間・左強さ / [9]=LED、継続時間 0xFE
//   - Linux hid-sony 流: 先頭にレポートID が入り全体が1バイトずれる / [10]=LED、継続時間 0xFF
// どの段階で振動が来たかを申告してもらえば、正しい流儀が1回で決まる。
// アプリのループを止めないよう、時刻で進める状態機械にしてある。
// 【重要・2026-09-25】強さを小さい順に上げて、**どこで機器が応答しなくなるか**を見る。
// 入力レポートが止まるかどうかがそのまま測定器になるので、振動を感じなくても判定できる。
//  - 小さい強さでも止まる  -> 電流の問題ではない（機器が振動を実装していない等）
//  - 大きい強さだけ止まる  -> **電流不足**（バスパワーのハブが電圧降下している）
static const struct {
    uint8_t right, left, dur, layout, raw_small;
    uint16_t ms;
    const char *what;
} ds3_demo[] = {
    {0, 1, 0xFF, 0, 0, 2500, "force 1"},
    {0, 0, 0xFF, 0, 0, 1200, "off"},
    {0, 8, 0xFF, 0, 0, 2500, "force 8"},
    {0, 0, 0xFF, 0, 0, 1200, "off"},
    {0, 32, 0xFF, 0, 0, 2500, "force 32"},
    {0, 0, 0xFF, 0, 0, 1200, "off"},
    {0, 64, 0xFF, 0, 0, 2500, "force 64"},
    {0, 0, 0xFF, 0, 0, 1200, "off"},
    {0, 128, 0xFF, 0, 0, 2500, "force 128"},
    {0, 0, 0xFF, 0, 0, 1200, "off"},
    {0, 255, 0xFF, 0, 0, 2500, "force 255"},
    {0, 0, 0xFF, 0, 0, 0, "off (done)"},
};
static unsigned ds3_demo_step = (unsigned)-1; // -1 = 動いていない
static uint32_t ds3_demo_next_ms;

// いまの振動の設定と、デモの段階を外から見せる（画面表示用）
void usbpad_ds3_rumble_get(uint8_t *right, uint8_t *left) {
    if (right)
        *right = ds3_right_on;
    if (left)
        *left = ds3_left_force;
}

const char *usbpad_ds3_demo_what(void) {
    if (((ds3_demo_step == (unsigned)-1) || (ds3_demo_step == 0)))
        return NULL;
    return ds3_demo[(ds3_demo_step - 1)].what; // いま鳴らしている段階
}

bool usbpad_ds3_present(void) {
    return ((ds3_daddr != 0));
}

USBPAD_COLD void usbpad_ds3_rumble_demo(void) {
    if ((!ds3_daddr)) {
        printf("[pad] no DualShock 3\n");
        return;
    }
    ds3_demo_step = 0;
    ds3_demo_next_ms = to_ms_since_boot(get_absolute_time());
    printf("[pad] DualShock 3: rumble sweep start (7 steps)\n");
}

static void ds3_demo_tick(uint32_t now) {
    if ((ds3_demo_step == (unsigned)-1))
        return;
    if (((int32_t)(now - ds3_demo_next_ms) < 0))
        return;
    // 【重要】送信中なら**段階を進めない**。進めてしまうと送信を飛ばし、
    // その段階の設定が機器に届かない（実測で 10段階のうち3回しか送れていなかった）。
    if (ds3_stage)
        return;
    if ((ds3_demo_step >= count_of(ds3_demo))) {
        ds3_demo_step = (unsigned)-1;
        return;
    }
    const unsigned k = (ds3_demo_step++);
    sgnano_usb_log(
        "[pad] rumble sweep %2u/%u: %-12s (pad reports so far = %u)\n", (k + 1),
        (unsigned)count_of(ds3_demo), ds3_demo[k].what,
        (unsigned)pads[0].reports);
    ds3_right_on = ds3_demo[k].right;
    ds3_left_force = ds3_demo[k].left;
    ds3_dur = ds3_demo[k].dur;
    ds3_layout = ds3_demo[k].layout;
    ds3_raw_small = ds3_demo[k].raw_small;
    ds3_send_out();
    if ((!ds3_demo[k].ms)) {
        ds3_demo_step = (unsigned)-1;
        return;
    }
    ds3_demo_next_ms = ((now + ds3_demo[k].ms));
}

// 有効化をやり直す / 振動を止める（`J` キー）
USBPAD_COLD void usbpad_ds3_init(void) {
    if ((!ds3_daddr)) {
        printf("[pad] no DualShock 3\n");
        return;
    }
    ds3_right_on = 0; // `J` は「振動を止める」手段でもある
    ds3_left_force = 0;
    ds3_demo_step = (unsigned)-1; // デモも止める
    ds3_tries = 0;                // 手動なら上限をやり直す
    ds3_enabled = false;
    ds3_stage = 0;
    ds3_retry_ms = 0;
    ds3_send_enable();
}

// 取り下げてあった入力転送を張り直す。送信が終わったら必ず通ること
static void ds3_resume_in(void) {
    if ((!ds3_in_parked))
        return;
    ds3_in_parked = false;
    if ((!tuh_hid_receive_report(ds3_daddr, ds3_inst)))
        sgnano_usb_log(
            "[pad] DualShock 3: could not ask for the next input report\n");
}

// 割り込み OUT で出したレポートの完了。制御転送と違い、待ち段階を使わない
void tuh_hid_report_sent_cb(uint8_t daddr, uint8_t idx, uint8_t const *report,
                            uint16_t len) {
    (void)report;
    if ((((daddr == sw_daddr) && (idx == sw_inst)) && sw_in_flight)) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        printf("[pad] Switch Pro: OUT complete step=%u (%u bytes, depth=%u)\n",
               sw_step, (unsigned)len, (unsigned)sw_depth);
        sw_advance(now);
        return;
    }
    if (((daddr != ds3_daddr) || (idx != ds3_inst)))
        return;
    ds3_resume_in();
    sgnano_usb_log(
        "[pad] DualShock 3: output report sent on the interrupt endpoint"
        " (%u bytes, rumble right=%u left=%u)\n",
        (unsigned)len, ds3_sent_right, ds3_sent_left);
}

// 出力レポートの経路を切り替える（`n` キー）。切り分け用
USBPAD_COLD bool usbpad_toggle_int_out(void) {
    ds3_use_int_out = (!ds3_use_int_out);
    printf("[pad] DualShock 3: output reports go over %s\n",
           (ds3_use_int_out ? "the interrupt endpoint" : "the control pipe"));
    return ds3_use_int_out;
}

void usbpad_set_report_done(uint8_t daddr, uint8_t idx, uint16_t len) {
    if ((((daddr == sw_daddr) && (idx == sw_inst)) && sw_in_flight)) {
        if (len)
            sw_advance(to_ms_since_boot(get_absolute_time()));
        return;
    }
    if ((((!ds3_stage) || (daddr != ds3_daddr)) || (idx != ds3_inst)))
        return;
    const uint8_t stage = ds3_stage;
    ds3_stage = 0;
    ds3_resume_in();
    if ((stage == 1)) {
        sgnano_usb_log("[pad] DualShock 3: enable %s\n",
                       (len ? "OK" : "FAILED"));
        if (len) {
            // 【重要・2026-09-25】通ったらもう送らない。以前は「レポートが流れ始めたか」で
            // 判定していたので、入力が止まっていると有効化を3回まで叩き続けていた。
            // DS3 に短い間隔で何度も送ると、機器のほうが列挙し直す（別アドレスで2台目として
            // 現れる）ので、余計に話がこじれる。
            ds3_enabled = true;
            ds3_send_out(); // 続けて振動停止と LED 設定を送る
        }
    } else {
        sgnano_usb_log(
            "[pad] DualShock 3: output report %s (rumble right=%u left=%u)\n",
            (len ? "OK" : "FAILED"), ds3_sent_right, ds3_sent_left);
    }
}

// この機器は DualShock 3 か（張り直しを入れてはいけない相手）
bool usbpad_is_ds3(uint8_t daddr) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if ((((pads[i].connected && (pads[i].daddr == daddr)) &&
              (pads[i].vid == DS3_VID)) &&
             (pads[i].pid == DS3_PID)))
            return true;
    return false;
}

// 【重要・2026-09-25】**手順（有効化・ハンドシェイク）を踏まないと喋らない機器**には、
// 張り直しを入れてはいけない。「黙っている = 壊れている」ではなく、手順待ちなのが正常。
// 入れると PID を毎秒100回反転することになり、**機器の制御転送まで巻き込んで止める**
// （実測: Switch Pro に入れた状態では、ハンドシェイクの直後から `control busy` になった）。
// 張り直しが要るのは F310 のような「トグルがずれて始まる」機器だけ。
bool usbpad_needs_setup(uint8_t daddr) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        if (((!pads[i].connected) || (pads[i].daddr != daddr)))
            continue;
        if (((pads[i].vid == DS3_VID) && (pads[i].pid == DS3_PID)))
            return true;
        if (sw_is(pads[i].vid, pads[i].pid))
            return true;
    }
    return false;
}

// この DS3 はまだ有効化されていない（= レポートが0件なのが正常）
bool usbpad_waiting_for_enable(uint8_t daddr) {
    return (((ds3_daddr && (daddr == ds3_daddr)) && (!ds3_enabled)));
}

// このアドレス・インスタンスがパッドとして登録されているか
bool usbpad_rumble(unsigned i, uint8_t weak, uint8_t strong) {
    const usbpad_t *p = usbpad_get(i);
    if (((!p) || (!p->connected)))
        return false;
    if (((p->vid == DS3_VID) && (p->pid == DS3_PID))) {
        usbpad_ds3_rumble((weak ? 1 : 0), strong);
        return true;
    }
    return false;
}
// ---- パッドのハブポート（2026-11-20、F310 がハブ越しで黙る件の切り分け）----
// パッドの親ハブとポートを引く。ルートポートなら false。
static bool pad_parent(unsigned i, uint8_t *hub, uint8_t *port) {
    if (((i >= USBPAD_MAX) || (!pads[i].connected)))
        return false;
    hcd_devtree_info_t ti;
    hcd_devtree_get_info(pads[i].daddr, (&ti));
    if (((!ti.hub_addr) || (!ti.hub_port)))
        return false;
    *hub = ti.hub_addr;
    *port = ti.hub_port;
    return true;
}
static void pad_status_done(tuh_xfer_t *xfer) {
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[pad] port status: %s\n",
               ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"));
        return;
    }
    hub_port_status_response_t st;
    memcpy((&st), xfer->buffer, sizeof st);
    printf(
        "[pad] port status: %04x change=%04x%s%s%s%s%s%s power=%u low=%u high=%u\n",
        st.status.value, st.change.value,
        (st.status.connection ? " CONNECTED" : ""),
        (st.status.port_enable ? " ENABLED" : ""),
        (st.status.suspend ? " SUSPENDED" : ""),
        (st.status.reset ? " RESET" : ""),
        (st.status.over_current ? " OVERCURRENT" : ""),
        (st.status.port_power ? " POWERED" : ""), st.status.port_power,
        st.status.low_speed, st.status.high_speed);
}
bool usbpad_port_status(unsigned i) {
    uint8_t hub = 0, port = 0;
    if ((!pad_parent(i, (&hub), (&port)))) {
        printf("[pad] %u: no parent hub\n", i);
        return false;
    }
    static hub_port_status_response_t st;
    printf("[pad] %u: hub %u port %u status...\n", i, hub, port);
    return hub_port_get_status(hub, port, (&st), pad_status_done, 0);
}
static void pad_port_reset_done(tuh_xfer_t *xfer) {
    printf(
        "[pad] port reset: %s\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")));
}
bool usbpad_reset_port(unsigned i) {
    uint8_t hub = 0, port = 0;
    if ((!pad_parent(i, (&hub), (&port)))) {
        printf("[pad] %u: no parent hub\n", i);
        return false;
    }
    printf("[pad] %u: resetting hub %u port %u\n", i, hub, port);
    return hub_port_reset(hub, port, pad_port_reset_done, 0);
}
bool usbpad_is_pad(uint8_t daddr, uint8_t inst) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if (((pads[i].connected && (pads[i].daddr == daddr)) &&
             (pads[i].inst == inst)))
            return true;
    return false;
}

// パッドの入力レポートの長さ（張り直しで要求し直す長さ）。不明なら 0
uint16_t usbpad_report_len(uint8_t daddr) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if ((pads[i].connected && (pads[i].daddr == daddr)))
            return maps[i].bytes;
    return 0;
}

// 指定したアドレスのパッドのレポート数（増えているかを見て張り直しの要否を決める）
uint32_t usbpad_reports_of(uint8_t daddr) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if ((pads[i].connected && (pads[i].daddr == daddr)))
            return pads[i].reports;
    return 0;
}

// 指定したアドレスのパッドがレポートを受け取っているか（張り直しの要否の判断用）
bool usbpad_has_reports(uint8_t daddr) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if (((pads[i].connected && (pads[i].daddr == daddr)) &&
             pads[i].reports))
            return true;
    return false;
}

static int find_pad(uint8_t daddr, uint8_t inst) {
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if (((pads[i].connected && (pads[i].daddr == daddr)) &&
             (pads[i].inst == inst)))
            return (int)i;
    return -1;
}

void usbpad_reset(void) {
    memset(pads, 0, sizeof pads);
    memset(maps, 0, sizeof maps);
    ds3_daddr = 0;
    ds3_stage = 0;
    ds3_tries = 0;
    ds3_retry_ms = 0;
}

bool usbpad_mount(uint8_t daddr, uint8_t instance, const uint8_t *desc_report,
                  uint16_t desc_len) {
    if (((!desc_report) || (!desc_len))) {
        // 記述子が取れていない。TinyUSB は長すぎる場合や取得に失敗した場合に
        // NULL のままマウントする。独自形式の機器（DualShock 等）でも起きる。
        printf("[pad] addr=%u inst=%u: mounted without a report descriptor\n",
               daddr, instance);
        return false;
    }

    padmap_t m;
    bool is_pad = false;
    const bool ok = parse_pad(desc_report, desc_len, (&m), (&is_pad));
    if ((!is_pad))
        return false; // パッドでないインタフェースは黙って見送る
    (void)0;

    // パッドなら記述子をそのまま出しておく（独自形式の機器を後から調べられるように）
    printf("[pad] report descriptor (%u bytes) addr=%u inst=%u:",
           (unsigned)desc_len, daddr, instance);
    /* 長いダンプは UART ではなく RAM の USB ログへ（usb_lock を持ったまま待たない） */
    for (uint16_t i = 0; (i < desc_len); (i++)) {
        if (((i & 15) == 0))
            sgnano_usb_log("\n[pad]  ");
        sgnano_usb_log(" %02x", desc_report[i]);
    }
    sgnano_usb_log("\n");
    if ((!ok)) {
        printf(
            "[pad] addr=%u inst=%u: a gamepad, but no field could be parsed\n",
            daddr, instance);
        return false;
    }

    // 【重要・2026-09-25】**同じ機器の古い枠を先に掃除する**。Switch Pro は時々自分で
    // 接続し直すが、取り下げの通知は来ないので、前のアドレスの枠が「つながったまま
    // 固まった」状態で残る。実測で同じパッドが3枠を占めた（addr=1/5/6）。
    // 同じ VID/PID で、しばらくレポートが来ていない枠は、もう居ないものとして外す。
    {
        uint16_t vid = 0, pid = 0;
        tuh_vid_pid_get(daddr, (&vid), (&pid));
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
            if (((!pads[i].connected) || (pads[i].daddr == daddr)))
                continue;
            if (((pads[i].vid != vid) || (pads[i].pid != pid)))
                continue;
            if (((int32_t)(now - pad_last_ms[i]) < PAD_STALE_MS))
                continue;
            printf(
                "[pad] %u: addr=%u went quiet -- the same device came back as addr=%u\n",
                i, pads[i].daddr, daddr);
            pads[i].connected = false;
        }
    }

    int slot = -1;
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if ((!pads[i].connected)) {
            slot = (int)i;
            break;
        }
    if ((slot < 0)) {
        // 【重要・2026-09-25】もう居ないアドレスの枠を掃除してから諦めること。
        // Switch Pro コントローラはハンドシェイクを受け取らないと**自分で接続し直す**ので、
        // 取り下げの通知が来ないまま新しいアドレスで現れ、枠を食い潰す（実測で3枠）。
        for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
            if ((pads[i].connected && (!tuh_mounted(pads[i].daddr)))) {
                printf("[pad] %u: addr=%u is gone -- reusing the slot\n", i,
                       pads[i].daddr);
                pads[i].connected = false;
                slot = (int)i;
                break;
            }
        }
    }
    if ((slot < 0)) {
        printf("[pad] no free slot (max %u)\n", (unsigned)USBPAD_MAX);
        return false;
    }

    usbpad_t *p = (&pads[slot]);
    memset(p, 0, sizeof *p);
    pad_last_ms[slot] = to_ms_since_boot(get_absolute_time());
    p->connected = true;
    p->daddr = daddr;
    p->inst = instance;
    tuh_vid_pid_get(daddr, (&p->vid), (&p->pid));
    // 【2026-11-20】ハットは中立（8）で始める。memset の 0 は「上」なので、レポートが 1 つも届かない機器（Elecom の
    // ハブの先の F310、reports=0）が上を押したままに見えた
    p->hat = 8;
    p->layout = USBPAD_LAYOUT_GENERIC;
    if (((p->vid == 0x046D) && ((p->pid == 0xC216) || (p->pid == 0xC21D))))
        p->layout = USBPAD_LAYOUT_F310;
    else if (((p->vid == DS3_VID) && (p->pid == DS3_PID)))
        p->layout = USBPAD_LAYOUT_DS3;
    else if (sw_is(p->vid, p->pid))
        p->layout = USBPAD_LAYOUT_SWITCH;
    for (unsigned a = 0; (a < USBPAD_AXES); (a++))
        p->has_axis[a] = ((m.axis[a].size != 0));
    p->has_hat = ((m.hat.size != 0));
    p->buttons_n = m.btn.count;
    maps[slot] = m;

    printf(
        "[pad] %u: VID=%04X PID=%04X %u bytes id=%u buttons=%u@%u hat=%s axes:",
        (unsigned)slot, p->vid, p->pid, m.bytes, m.report_id, m.btn.count,
        m.btn.bit, (p->has_hat ? "yes" : "no"));
    for (unsigned a = 0; (a < USBPAD_AXES); (a++))
        if (p->has_axis[a])
            printf(" %s@%u/%u(%ld..%ld)", axis_name[a], m.axis[a].bit,
                   m.axis[a].size, (long)m.axis[a].lmin, (long)m.axis[a].lmax);
    printf("\n");

    // DualShock 3 は有効化しないと1レポートも出さない。
    // 【重要・2026-09-25】ただし**自動では送らない**。手元の PS2 変換アダプタ
    // （DS3 の ID を名乗る 054C:0268）はこの要求に応答せず、**制御転送が詰まる**。
    // すると「詰まり検出 -> ホスト作り直し -> 再マウント -> また送る」の堂々巡りになった。
    // 本物の DS3 でだけ必要なので、`J` キーで手動で送る。
    if (sw_is(p->vid, p->pid)) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        sw_daddr = daddr;
        sw_inst = instance;
        sw_step = 0;
        sw_ready = false;
        sw_tries = 0;
        sw_in_flight = false;
        sw_blocked_ms = 0;
        sw_giveups = 0;
        sw_depth = (uint8_t)pad_hub_depth(daddr);
        sw_mount_ms = now;
        sw_first_in_ms = 0;
        sw_last_in_ms = 0;
        sw_in_count = 0;
        sw_last_in_id = 0;
        /*
         * 【2026-11-29】2 段目ハブの先では interrupt OUT の完了がホストに届かず
         * （`intep9` が avail=1 のまま）、ハンドシェイクが 400ms で時間切れになる。
         * このパッドは制御の SET_REPORT に応答しないため、interrupt を先に試す。
         */
        sw_use_ctrl = false;
        sw_next_ms = ((now + DS3_SETTLE_MS));
        printf(
            "[pad] %u: Switch Pro controller detected -- sending the handshake"
            " (depth=%u, first handshake in %u ms)\n",
            (unsigned)slot, (unsigned)sw_depth, (unsigned)DS3_SETTLE_MS);
    }
    if (((p->vid == DS3_VID) && (p->pid == DS3_PID))) {
        ds3_daddr = daddr;
        ds3_inst = instance;
        ds3_tries = 0;
        ds3_stage = 0;
        ds3_retry_ms =
            ((to_ms_since_boot(get_absolute_time()) + DS3_SETTLE_MS));
        printf("[pad] %u: DualShock 3 detected%s\n", (unsigned)slot,
               (SGNANO_PAD_DS3_AUTO
                    ? " -- sending the enable command"
                    : " -- press 'J' to send the enable command"));
    }
    return true;
}

void usbpad_umount(uint8_t daddr, uint8_t instance) {
    ds3_enabled = false;
    if (((daddr == sw_daddr) && (instance == sw_inst))) {
        sw_daddr = 0;
        sw_ready = false;
        sw_in_flight = false;
        sw_use_ctrl = false;
        sw_blocked_ms = 0;
        sw_giveups = 0;
    }
    const int i = find_pad(daddr, instance);
    if ((i < 0))
        return;
    printf("[pad] %d removed (addr=%u inst=%u)\n", i, daddr, instance);
    pads[i].connected = false;
    if (((daddr == ds3_daddr) && (instance == ds3_inst))) {
        ds3_daddr = 0;
        ds3_stage = 0;
        ds3_tries = 0;
        ds3_retry_ms = 0;
    }
}

// ---- Switch Pro のレポートを解読する（記述子の解析では読めない） ----
//
// 【重要】記述子の解析結果（`64 bytes id=48 buttons=10@0`）は当てにならない。
// 実際に来るのは 0x30（フル）で、並びはこう:
//   [0] レポートID 0x30 / [1] タイマ / [2] 電池と接続
//   [3] ボタン右 (bit0=Y 1=X 2=B 3=A 4=SR 5=SL 6=R 7=ZR)
//   [4] ボタン共通 (bit0=- 1=+ 2=右スティック 3=左スティック 4=HOME 5=キャプチャ)
//   [5] ボタン左 (bit0=下 1=上 2=右 3=左 4=SR 5=SL 6=L 7=ZL)
//   [6..8] 左スティック（12bit x 2 の詰め込み） / [9..11] 右スティック
// 実測: `30 a8 91 00 80 00 00 f8 7f 00 f8 7f ...`（両スティック中央 = 0x800/0x7FF）
//
// ハンドシェイクが通らなくてもこの形式で流れてくる。ボタンの並びは使いやすい順に詰め直す:
//   bit0=B 1=A 2=Y 3=X 4=L 5=R 6=ZL 7=ZR 8=- 9=+ 10=左スティック 11=右スティック
//   12=HOME 13=キャプチャ
#define SW_BTN_N 14

// 12bit を -127..127 にする（中央 2048）。Y は上が大きいので反転して他の機種に揃える
static int16_t sw_axis(uint16_t v, bool invert) {
    int32_t c = (((int32_t)v - 2048));
    if (invert)
        c = (-c);
    c = (((c * 127) / 2048));
    if ((c > 127))
        c = 127;
    if ((c < -127))
        c = -127;
    return (int16_t)c;
}

static bool sw_decode(usbpad_t *p, const uint8_t *r, uint16_t len) {
    if (((len < 12) || (r[0] != 0x30)))
        return false;
    const uint8_t br = r[3], bc = r[4], bl = r[5];

    // The Machine API's PAD_* order is the F310 D-mode order:
    //   X A B Y LB RB LT RT BACK START LS RS.
    // Switch's physical buttons are B A Y X (bottom/right/left/top), so map them
    // to the same physical positions as the F310.  Keep the native order in
    // buttons_raw for programs that care about the report itself.
    uint32_t raw = 0, b = 0;
    if ((br & 0x04)) {
        raw |= ((1u << 0));
        b |= ((1u << 1));
    } // B (bottom) -> A
    if ((br & 0x08)) {
        raw |= ((1u << 1));
        b |= ((1u << 2));
    } // A (right)  -> B
    if ((br & 0x01)) {
        raw |= ((1u << 2));
        b |= ((1u << 0));
    } // Y (left)   -> X
    if ((br & 0x02)) {
        raw |= ((1u << 3));
        b |= ((1u << 3));
    } // X (top)    -> Y
    if ((bl & 0x40)) {
        raw |= ((1u << 4));
        b |= ((1u << 4));
    } // L  -> LB
    if ((br & 0x40)) {
        raw |= ((1u << 5));
        b |= ((1u << 5));
    } // R  -> RB
    if ((bl & 0x80)) {
        raw |= ((1u << 6));
        b |= ((1u << 6));
    } // ZL -> LT
    if ((br & 0x80)) {
        raw |= ((1u << 7));
        b |= ((1u << 7));
    } // ZR -> RT
    if ((bc & 0x01)) {
        raw |= ((1u << 8));
        b |= ((1u << 8));
    } // -  -> BACK
    if ((bc & 0x02)) {
        raw |= ((1u << 9));
        b |= ((1u << 9));
    } // +  -> START
    if ((bc & 0x08)) {
        raw |= ((1u << 10));
        b |= ((1u << 10));
    } // 左スティック押し込み
    if ((bc & 0x04)) {
        raw |= ((1u << 11));
        b |= ((1u << 11));
    } // 右スティック押し込み
    if ((bc & 0x10)) {
        raw |= ((1u << 12));
        b |= ((1u << 12));
    } // HOME（API の 12 個の外）
    if ((bc & 0x20)) {
        raw |= ((1u << 13));
        b |= ((1u << 13));
    } // キャプチャ（API の 12 個の外）
    p->buttons = b;
    p->buttons_raw = raw;
    p->buttons_n = 12;

    // 十字キーはボタンとして来るので、ハット（0=上、時計回り、8=中立）に直す
    const bool down = ((bl & 0x01)), up = ((bl & 0x02)), right = ((bl & 0x04)),
               left = ((bl & 0x08));
    uint8_t h = 8;
    if ((up && right))
        h = 1;
    else if ((down && right))
        h = 3;
    else if ((down && left))
        h = 5;
    else if ((up && left))
        h = 7;
    else if (up)
        h = 0;
    else if (right)
        h = 2;
    else if (down)
        h = 4;
    else if (left)
        h = 6;
    p->hat = h;
    p->has_hat = true;

    const uint16_t lx = (uint16_t)(r[6] | ((r[7] & 0x0F) << 8));
    const uint16_t ly = (uint16_t)((r[7] >> 4) | (r[8] << 4));
    const uint16_t rx = (uint16_t)(r[9] | ((r[10] & 0x0F) << 8));
    const uint16_t ry = (uint16_t)((r[10] >> 4) | (r[11] << 4));
    p->axis[0] = sw_axis(lx, false); // X
    p->axis[1] = sw_axis(ly, true);  // Y（上が負になるよう反転）
    p->axis[2] = sw_axis(rx, false); // Z  = 右スティック X
    p->axis[3] = sw_axis(ry, true);  // Rz = 右スティック Y
    p->has_axis[0] =
        ((p->has_axis[1] = ((p->has_axis[2] = ((p->has_axis[3] = true))))));
    return true;
}

bool usbpad_report(uint8_t daddr, uint8_t instance, const uint8_t *report,
                   uint16_t len) {
    const int i = find_pad(daddr, instance);
    if ((i < 0))
        return false;
    usbpad_t *p = (&pads[i]);
    const padmap_t *m = (&maps[i]);

    pad_last_ms[i] = to_ms_since_boot(get_absolute_time());

    if (sw_is(p->vid, p->pid)) { // Switch は専用の解読
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((!sw_in_count)) {
            sw_first_in_ms = now;
            printf("[pad] %u: first input after mount: id=%02x len=%u"
                   " (%u ms after mount, depth=%u)\n",
                   (unsigned)i, (unsigned)(len ? report[0] : 0), (unsigned)len,
                   (unsigned)(now - sw_mount_ms), (unsigned)sw_depth);
        }
        if ((sw_in_count < 4)) {
            printf("[pad] %u: input %u: id=%02x len=%u", (unsigned)i,
                   (unsigned)sw_in_count, (unsigned)(len ? report[0] : 0),
                   (unsigned)len);
            // 【2026-11-30 診断】0x30 以外（ハンドシェイク前の 0x81 など）の中身を見る。
            // 並びが 0x30 と同じなら、解読を 0x81 にも広げれば深い段でも使える。
            // 最初の 1 本は全バイト、2 本目以降は先頭 16 バイトだけ出す。
            const unsigned n = (((sw_in_count == 0u) ? len : 16u));
            for (unsigned b = 0; ((b < n) && (b < len)); (b++))
                printf(" %02x", report[b]);
            printf("\n");
        }
        sw_in_count++;
        sw_last_in_ms = now;
        sw_last_in_id = ((len ? report[0] : 0));
        p->raw_n = (uint8_t)((len > sizeof p->raw) ? sizeof p->raw : len);
        memcpy(p->raw, report, p->raw_n);
        if (sw_decode(p, report, len))
            p->reports++;
        return true;
    }

    // レポートIDがあるなら先頭で選り分ける（別の種類のレポートは無視する）
    uint16_t off = 0;
    if (m->report_id) {
        if (((!len) || (report[0] != m->report_id)))
            return true; // 別レポート。引き受けたことにする
        off = 8;
    }
    p->reports++;
    p->raw_n = (uint8_t)((len > sizeof p->raw) ? sizeof p->raw : len);
    memcpy(p->raw, report, p->raw_n);

    for (unsigned a = 0; (a < USBPAD_AXES); (a++)) {
        if ((!m->axis[a].size))
            continue;
        const int32_t v =
            hid_field(report, len, (uint16_t)(m->axis[a].bit + off),
                      m->axis[a].size, m->axis[a].sign);
        // 論理範囲を -127..127 に直す（範囲が取れない機器はそのまま）
        const int32_t lo = m->axis[a].lmin, hi = m->axis[a].lmax;
        p->axis[a] =
            (((hi > lo) ? (int16_t)((((v - lo) * 254) / (hi - lo)) - 127)
                        : (int16_t)v));
    }
    if (m->hat.size) {
        const int32_t h = hid_field(report, len, (uint16_t)(m->hat.bit + off),
                                    m->hat.size, false);
        p->hat =
            (uint8_t)(h - m->hat.lmin); // 0 が「上」になるよう論理最小を引く
    }
    if (m->btn.count) {
        p->buttons = (uint32_t)hid_field(
            report, len, (uint16_t)(m->btn.bit + off), m->btn.count, false);
        // DualShock 3 の PS ボタンは記述子が宣言する19ボタンの**範囲外**（データ部のビット32、
        // つまりレポートのバイト4のビット0）にある。機種固有なのでここで足す。
        if ((((p->vid == DS3_VID) && (p->pid == DS3_PID)) &&
             (m->btn.count < 32))) {
            if (hid_field(report, len, (uint16_t)(32 + off), 1, false))
                p->buttons |= ((1u << m->btn.count));
        }
    }
    p->buttons_raw = p->buttons; // generic: the descriptor's button order

    // DualShock 3: use the descriptor's own layout.
    //   report[0] = 0x01 (report ID)
    //   report[1] = 1 const byte (data[0]); the descriptor has a 1-byte
    //               "Pointer" input before the buttons
    //   report[2..3] = 19 button bits (data[1..3]); usage order is the PS3 order
    //   report[4] = the last 3 button bits (PS at bit 0)
    //   report[6..9] = X, Y, Z, Rz (data[5..8])
    // Reading report[1..2] shifted every button by one byte: d-pad right
    // became Circle (B), Select became L2 (LT), Start became R1 (RB), and the
    // face buttons (report[3]) were not decoded at all (2026-11-20).
    if (((p->vid == DS3_VID) && (p->pid == DS3_PID))) {
        if ((len >= 10u)) {
            const uint16_t raw =
                (uint16_t)(report[2] | ((uint16_t)report[3] << 8));
            uint32_t btn = 0;
            if ((raw & 0x0001))
                btn |= ((1u << 8)); // Select -> BACK
            if ((raw & 0x0002))
                btn |= ((1u << 10)); // L3 -> LS
            if ((raw & 0x0004))
                btn |= ((1u << 11)); // R3 -> RS
            if ((raw & 0x0008))
                btn |= ((1u << 9)); // Start -> START
            if ((raw & 0x0100))
                btn |= ((1u << 6)); // L2 -> LT
            if ((raw & 0x0200))
                btn |= ((1u << 7)); // R2 -> RT
            if ((raw & 0x0400))
                btn |= ((1u << 4)); // L1 -> LB
            if ((raw & 0x0800))
                btn |= ((1u << 5)); // R1 -> RB
            if ((raw & 0x1000))
                btn |= ((1u << 3)); // Triangle (top) -> Y
            if ((raw & 0x2000))
                btn |= ((1u << 2)); // Circle (right) -> B
            if ((raw & 0x4000))
                btn |= ((1u << 1)); // Cross (bottom) -> A
            if ((raw & 0x8000))
                btn |= ((1u << 0)); // Square (left) -> X
            p->buttons = btn;
            p->buttons_raw = raw; // DS3 の生の 16 ビット
            p->buttons_n = 12;
            const bool up = (((raw & 0x0010) != 0)),
                       right = (((raw & 0x0020) != 0));
            const bool down = (((raw & 0x0040) != 0)),
                       left = (((raw & 0x0080) != 0));
            uint8_t h = 8;
            if ((up && right))
                h = 1;
            else if ((down && right))
                h = 3;
            else if ((down && left))
                h = 5;
            else if ((up && left))
                h = 7;
            else if (up)
                h = 0;
            else if (right)
                h = 2;
            else if (down)
                h = 4;
            else if (left)
                h = 6;
            p->hat = h;
            p->has_hat = true;
            // Sticks: X, Y, Z (right X), Rz (right Y) at report[6..9].
            p->axis[0] = (int16_t)((int)report[6] - 128);
            p->axis[1] = (int16_t)((int)report[7] - 128);
            p->axis[2] = (int16_t)((int)report[8] - 128);
            p->axis[5] = (int16_t)((int)report[9] - 128);
            p->axis[3] = ((p->axis[4] = 0));
            for (unsigned a = 0; (a < USBPAD_AXES); (a++))
                p->has_axis[a] =
                    (((((a == 0) || (a == 1)) || (a == 2)) || (a == 5)));
        }
    }
    return true;
}

// 制御転送で「いまの状態」を1回読む。インタラプト転送が黙っているとき、
// 機器が本当に何も出していないのか、割り込み経路だけが死んでいるのかを見分けるため。
static uint8_t once_buf[32];
static uint8_t once_slot = 0xFF;

USBPAD_COLD void usbpad_get_report_once(unsigned idx) {
    {
        const unsigned i = idx;
        if (((i >= USBPAD_MAX) || (!pads[i].connected))) {
            printf("[pad] %u: no gamepad\n", i);
            return;
        }
        once_slot = (uint8_t)i;
        const uint16_t want = ((maps[i].bytes ? maps[i].bytes : 8));
        // 目印を入れておく。返ってきても目印のままなら「実際には何も書かれていない」
        memset(once_buf, 0xAA, sizeof once_buf);
        if ((!tuh_hid_get_report(pads[i].daddr, pads[i].inst, 0,
                                 HID_REPORT_TYPE_INPUT, once_buf, want)))
            printf("[pad] %u: get_report could not start (control busy)\n", i);
    }
}

void usbpad_get_report_done(uint8_t daddr, uint8_t idx, uint16_t len) {
    (void)daddr;
    (void)idx;
    if ((once_slot == 0xFF))
        return;
    const uint8_t i = once_slot;
    once_slot = 0xFF;
    if ((!len)) {
        printf("[pad] %u: get_report FAILED (stall or error)\n", i);
        return;
    }
    unsigned untouched = 0;
    for (unsigned b = 0; ((b < len) && (b < sizeof once_buf)); (b++))
        if ((once_buf[b] == 0xAA))
            untouched++;
    printf("[pad] %u: get_report OK %u bytes (%s):", i, (unsigned)len,
           ((untouched == len) ? "NOTHING WRITTEN" : "data written"));
    for (unsigned b = 0; ((b < len) && (b < sizeof once_buf)); (b++))
        printf(" %02x", once_buf[b]);
    printf("\n");
    if ((untouched == len))
        return; // 中身が無いので反映しない
    usbpad_report(pads[i].daddr, pads[i].inst, once_buf,
                  len); // 値も反映しておく
}

static void set_idle_done(tuh_xfer_t *xfer) {
    printf(
        "[pad] set_idle: %s\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")));
}

// duration の単位は 4ms。0 = 変化したときだけ
void usbpad_set_idle(unsigned idx, uint8_t duration) {
    {
        const unsigned i = idx;
        if (((i >= USBPAD_MAX) || (!pads[i].connected))) {
            printf("[pad] %u: no gamepad\n", i);
            return;
        }
        static tusb_control_request_t req;
        req = (tusb_control_request_t){
            .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE,
                                  .type = TUSB_REQ_TYPE_CLASS,
                                  .direction = TUSB_DIR_OUT},
            .bRequest = 0x0A, // SET_IDLE
            .wValue = tu_htole16((uint16_t)(duration << 8)),
            .wIndex = 0, // インタフェース番号（このパッドは 0）
            .wLength = 0,
        };
        tuh_xfer_t xfer = {.daddr = pads[i].daddr,
                           .ep_addr = 0,
                           .setup = (&req),
                           .buffer = NULL,
                           .complete_cb = set_idle_done,
                           .user_data = 0};
        printf("[pad] %u: SET_IDLE duration=%u (%u ms)\n", i, duration,
               (duration * 4u));
        if ((!tuh_control_xfer((&xfer))))
            printf("[pad] set_idle: could not start\n");
    }
}

unsigned usbpad_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < USBPAD_MAX); (i++))
        if (pads[i].connected)
            n++;
    return n;
}

const usbpad_t *usbpad_get(unsigned i) {
    return (((i < USBPAD_MAX) ? (&pads[i]) : NULL));
}

USBPAD_COLD void usbpad_print_info(void) {
    if ((!usbpad_count())) {
        printf("[pad] no gamepad\n");
        return;
    }
    for (unsigned i = 0; (i < USBPAD_MAX); (i++)) {
        const usbpad_t *p = (&pads[i]);
        if ((!p->connected))
            continue;
        printf(
            "[pad] %u: VID=%04X PID=%04X layout=%s reports=%u buttons=%08lx raw=%08lx hat=%u axes",
            i, p->vid, p->pid,
            ((p->layout == USBPAD_LAYOUT_F310)
                 ? "F310"
                 : ((p->layout == USBPAD_LAYOUT_DS3)
                        ? "DS3"
                        : ((p->layout == USBPAD_LAYOUT_SWITCH) ? "SWITCH"
                                                               : "GENERIC"))),
            (unsigned)p->reports, (unsigned long)p->buttons,
            (unsigned long)p->buttons_raw, p->hat);
        for (unsigned a = 0; (a < USBPAD_AXES); (a++))
            if (p->has_axis[a])
                printf(" %s=%+d", axis_name[a], p->axis[a]);
        printf("\n[pad] %u: last report:", i);
        for (unsigned b = 0; (b < p->raw_n); (b++))
            printf(" %02x", p->raw[b]);
        printf("\n");
    }
}
