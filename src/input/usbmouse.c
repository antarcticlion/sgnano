// USB HID マウス。詳細は usbmouse.h を参照。

#include "input/usbtablet.h"
#include "input/usbmouse.h"
#include "input/hid_report.h"
#include "input/usblog.h"

#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "mem/appmem.h"

// ---- レポート記述子から、マウスのフィールド位置を読み取る ----
//
// 【なぜ要るか】ブートプロトコルのマウスレポートは仕様で3バイト {ボタン, X, Y} と決まっており、
// **ホイールが入らない**。実機のマウス(093A:2510)も、ブートでは3バイトしか返さなかった
// （TinyUSB のログで `on EP 81 with 3 bytes` を確認）。
// ホイールを取るにはレポートプロトコルで受けるしかなく、そちらの並びは機器ごとに違うので、
// レポート記述子を読んで位置を求める。
//
// 対応する範囲は「よくあるマウス」に絞る: Generic Desktop の X(0x30)/Y(0x31)/Wheel(0x38) と
// Button ページ(0x09)のボタン。多段コレクションやレポートIDありにも耐える。
// 解釈できなければ `valid=false` を返し、呼び出し側はブートの並びに戻る。

#define HID_USAGE_PAGE_GENERIC_DESKTOP 0x01
#define HID_USAGE_PAGE_BUTTON 0x09
#define HID_USAGE_GD_X 0x30
#define HID_USAGE_GD_Y 0x31
#define HID_USAGE_GD_WHEEL 0x38

typedef struct {
    bool valid;
    uint8_t report_id; // 0 = レポートIDなし（先頭にIDバイトが付かない）
    uint16_t bytes;    // レポート全体のバイト数（IDバイトを含む）
    uint16_t btn_bit;
    uint8_t btn_count;
    uint16_t x_bit, y_bit, w_bit;
    uint8_t x_size, y_size, w_size;
} mouse_map_t;

static mouse_map_t map;

// レポート記述子を走査してマウスのフィールド位置を求める
static bool parse_mouse_report(const uint8_t *d, uint16_t len) {
    mouse_map_t m = {0};
    uint16_t usage[16];
    uint8_t usage_n = 0;
    uint32_t usage_page = 0, usage_min = 0, usage_max = 0;
    uint32_t rep_size = 0, rep_count = 0;
    uint8_t rep_id = 0;
    uint16_t bit = 0; // いま見ているレポート内のビット位置
    bool got_xy = false;

    for (uint16_t i = 0; (i < len);) {
        const uint8_t head = d[(i++)];
        if ((head == 0xFE)) { // ロングアイテム（使わないので読み飛ばす）
            if (((i + 1) >= len))
                break;
            const uint8_t sz = d[i];
            i = (uint16_t)((i + 2) + sz);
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
        const uint8_t type = (((head >> 2) & 0x03));
        const uint8_t tag = (((head >> 4) & 0x0F));

        if ((type == 1)) { // グローバル
            switch (tag) {
            case 0x0:
                usage_page = val;
                break; // Usage Page
            case 0x7:
                rep_size = val;
                break; // Report Size
            case 0x8:  // Report ID
                if ((rep_id !=
                     (uint8_t)val)) { // レポートが変わるので位置を戻す
                    if (got_xy)
                        goto done; // 目的のレポートは読み終わっている
                    rep_id = (uint8_t)val;
                    bit = 0;
                }
                break;
            case 0x9:
                rep_count = val;
                break; // Report Count
            default:
                break;
            }
        } else if ((type == 2)) { // ローカル
            switch (tag) {
            case 0x0:
                if ((usage_n < 16))
                    usage[(usage_n++)] = (uint16_t)val;
                break; // Usage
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
            if ((tag == 0x8)) {   // Input
                const bool constant = (((val & 0x01) != 0));
                for (uint32_t f = 0; (f < rep_count); (f++)) {
                    uint32_t u = 0;
                    if (usage_n)
                        u = usage[((f < usage_n) ? f
                                                 : (uint32_t)(usage_n - 1))];
                    else if ((usage_max >= usage_min))
                        u = ((usage_min + f));
                    if ((!constant)) {
                        if ((((usage_page == HID_USAGE_PAGE_BUTTON) &&
                              (u == 1)) &&
                             (!m.btn_count))) {
                            m.btn_bit = bit;
                            m.btn_count =
                                (uint8_t)((rep_count > 8) ? 8 : rep_count);
                        } else if ((usage_page ==
                                    HID_USAGE_PAGE_GENERIC_DESKTOP)) {
                            if (((u == HID_USAGE_GD_X) && (!m.x_size))) {
                                m.x_bit = bit;
                                m.x_size = (uint8_t)rep_size;
                            }
                            if (((u == HID_USAGE_GD_Y) && (!m.y_size))) {
                                m.y_bit = bit;
                                m.y_size = (uint8_t)rep_size;
                            }
                            if (((u == HID_USAGE_GD_WHEEL) && (!m.w_size))) {
                                m.w_bit = bit;
                                m.w_size = (uint8_t)rep_size;
                            }
                        }
                    }
                    bit = (uint16_t)(bit + rep_size);
                }
                if ((m.x_size && m.y_size))
                    got_xy = true;
            }
            usage_n = 0;
            usage_min = ((usage_max = 0)); // ローカルはメインごとに捨てる
        }
    }
done:
    if ((!(m.x_size && m.y_size)))
        return false;
    m.report_id = rep_id;
    m.bytes = (uint16_t)(((bit + 7) / 8) + (rep_id ? 1 : 0));
    m.valid = true;
    map = m;
    return true;
}

static usbmouse_state_t st;
static uint8_t dev_addr_mouse =
    0xFF; // 使っているマウスのアドレス（0xFF = 無し）
static uint8_t inst_mouse;

void usbmouse_reset(void) {
    memset((&st), 0, sizeof st);
    dev_addr_mouse = 0xFF;
}

// ---- ハブ越しのロースピード機器を、制御転送で読む（2026-09-25） ----
//
// 【なぜ】ロースピードのマウスをハブの先につなぐと、インタラプト転送が1〜4レポートで
// 永久に止まる（エンドポイントは avail=1 のまま polling し続けるがデータが返らない）。
// ポーリングをマウス1本に絞っても再現するので、他のインタラプト転送とは無関係。
// 一方で**制御転送は PRE 付きでも確実に通る**（列挙もプロトコル切替も成功している）。
// そこで、この条件のときだけ HID の GET_REPORT(Input) を定期的に投げて読む。
//
// 【実測の結果】手持ちのマウス(093A:2510)は **GET_REPORT(Input) を実装していない**
// （落ち着いた状態で投げても必ず失敗する。一方 GET_DESCRIPTOR は停止後でも成功する＝機器は生きている）。
// そういう機器は 10 回続けて失敗するとこの経路をやめる（POLL_FAIL_MAX）。
// 【2026-11-07】既定 ON（`-DSGNANO_MOUSE_CTRL_POLL`）。Microsoft 045E:0083 は GET_REPORT に「まだ送っていない動きの累計」を返す
// （止めても値が変わらない）ので、前回の値との差を動きとして足す（usbmouse_get_report_done。Y の向きは割り込みのレポートと逆）。
#define POLL_INTERVAL_MS 8  // 約125Hz
#define POLL_TIMEOUT_MS 200 // 返ってこないときの打ち切り
#define POLL_FAIL_MAX 10    // 連続でこれだけ失敗したら諦める

static bool poll_busy;
static uint32_t poll_next_ms, poll_started_ms;
static uint8_t poll_buf[16];
// GET_REPORT の生のレポートの環（切り分け用、2026-11-07）。usbmouse_raw_dump が出して空にする
// 【2026-11-28】環（2KB）はマウスがつながったときに PSRAM で取り、外れたら返す（SPEC_dynload.md §6.2。書くのは USB のタスクだけ）
#define RAW_N 256u
typedef struct {
    uint32_t ms;
    uint8_t b[4];
} raw_t;
static raw_t *raw;
static uint32_t raw_head, raw_tail;
void usbmouse_raw_dump(void) {
    if ((!raw)) {
        printf("[mouse] raw GET_REPORT: no buffer (no mouse)\n");
        return;
    }
    if (((raw_head - raw_tail) > RAW_N))
        raw_tail = ((raw_head - RAW_N));
    printf("[mouse] raw GET_REPORT: %lu reports\n",
           (unsigned long)(raw_head - raw_tail));
    for (; (raw_tail != raw_head); (raw_tail++)) {
        const unsigned k = ((raw_tail % RAW_N));
        printf("[mouse] raw %lu %02x %d %d %d\n", (unsigned long)raw[k].ms,
               raw[k].b[0], (int8_t)raw[k].b[1], (int8_t)raw[k].b[2],
               (int8_t)raw[k].b[3]);
    }
}
static uint8_t poll_len;
// GET_REPORT で読む道の基準（usbmouse_get_report_done の説明。2026-11-07）: 前回読んだ x / y / ホイールの値
static bool poll_base_ok;
static int32_t poll_base_x, poll_base_y, poll_base_w;
static bool decode(const uint8_t *report, uint16_t len, uint8_t *btn,
                   int32_t *x, int32_t *y, int32_t *w);
static int32_t wrap_diff(int32_t now, int32_t before, unsigned bits);
static void apply(uint8_t btn, int32_t dx, int32_t dy, int32_t dw,
                  const uint8_t *report, uint16_t len);

void usbmouse_task(void) {
    if (((!st.poll_ctrl) || (dev_addr_mouse == 0xFF)))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());

    if (poll_busy) {
        if (((int32_t)(now - poll_started_ms) < POLL_TIMEOUT_MS))
            return;
        poll_busy = false; // 返ってこない -> 取り下げる
        st.poll_fail++;
    }
    if (((int32_t)(now - poll_next_ms) < 0))
        return;
    poll_next_ms = ((now + POLL_INTERVAL_MS));

    if ((st.poll_fail >= POLL_FAIL_MAX)) {
        st.poll_ctrl = false;
        printf("[mouse] GET_REPORT polling failed %u times -- giving up\n",
               (unsigned)st.poll_fail);
        return;
    }
    poll_started_ms = now;
    poll_busy = true;
    if ((!tuh_hid_get_report(dev_addr_mouse, inst_mouse, 0,
                             HID_REPORT_TYPE_INPUT, poll_buf, poll_len)))
        poll_busy = false; // 他の制御転送が使用中。次の機会に
}

// GET_REPORT(Input) を1回だけ投げて、結果と中身を出す（制御転送で読めるかの確認）
static uint8_t once_buf[16];
static void once_done(uint8_t daddr, uint8_t idx, uint8_t rid, uint8_t rtype,
                      uint16_t len) {
    (void)daddr;
    (void)idx;
    (void)rid;
    (void)rtype;
    if ((!len)) {
        printf("[mouse] get_report: FAILED (stall or error)\n");
        return;
    }
    printf("[mouse] get_report: OK %u bytes: %02x %02x %02x %02x\n",
           (unsigned)len, once_buf[0], once_buf[1], once_buf[2], once_buf[3]);
}
static bool once_hooked;
void usbmouse_get_report_once(void) {
    if ((dev_addr_mouse == 0xFF)) {
        printf("[mouse] get_report: no mouse\n");
        return;
    }
    once_hooked = true;
    if ((!tuh_hid_get_report(dev_addr_mouse, inst_mouse, 0,
                             HID_REPORT_TYPE_INPUT, once_buf,
                             (uint16_t)(poll_len ? poll_len : 4))))
        printf("[mouse] get_report: could not start (busy?)\n");
}

void usbmouse_get_report_done(uint8_t daddr, uint8_t idx, uint8_t report_id,
                              uint8_t report_type, uint16_t len) {
    (void)report_id;
    (void)report_type;
    if (once_hooked) {
        once_hooked = false;
        once_done(daddr, idx, report_id, report_type, len);
        return;
    }
    if (((daddr != dev_addr_mouse) || (idx != inst_mouse)))
        return;
    poll_busy = false;
    if ((!len)) {
        st.poll_fail++;
        return;
    }
    st.poll_fail = 0;
    st.poll_ok++;
    if (raw) { // 生のレポートを時刻つきで残す（切り分け用、遠隔コマンド MOUSEDUMP。2026-11-07）
        const unsigned k = (((raw_head++) % RAW_N));
        raw[k].ms = to_ms_since_boot(get_absolute_time());
        for (unsigned i = 0; (i < 4); (i++))
            raw[k].b[i] = (((i < len) ? poll_buf[i] : 0));
    }
    // GET_REPORT(Input) に「直前のレポート」を返し続ける機器がある（2026-11-07）。そのまま足すと止めても動き続け、ホイールも回り続ける。
    // - ホイールは値が変わったときだけ 1 刻み足し、0 に戻ったら覚えを消す
    // - 動きは、直前と同じ中身（ホイールを除く）なら捨てる。同じ速さで動かし続けたときの同じレポートも捨てるが、止めたのに動き続けるよりよい
    // - 割り込みの道がまだレポートを届けている（50ms 以内）なら、同じ動きを 2 度足さない
    // 【2026-11-07】ハブの先のロースピードのマウス（045E:0083 で実測）は、GET_REPORT(Input) に「まだ送っていない動きを足し込んだ累計」を
    // 返す。割り込みの転送で読まれないので 0 に戻らず、止めると最後の値のまま、動かすとなめらかに増減する（-125 -> -113 -> ... -> -63）。
    // そこで前回の値との差（フィールドの幅で折り返す）を動きとして足す。止めれば差は 0 なので動き続けない。
    // 以前の版は「同じ中身のレポートは捨てる」「8ms ごとに半分ずつ足す」で、ゆっくり動かすと同じ値が続いて捨てられ、カーソルがとびとびになった
    uint8_t btn;
    int32_t x, y, w;
    if ((!decode(poll_buf, len, (&btn), (&x), (&y), (&w))))
        return; // 形の違うレポート（埋め草のビットが立っている）は捨て、基準も動かさない
    if ((!poll_base_ok)) { // 初めて（マウントの直後・割り込みのレポートのあと）: 基準を取るだけ
        poll_base_ok = true;
        poll_base_x = x;
        poll_base_y = y;
        poll_base_w = w;
        st.buttons = btn;
        return;
    }
    const int32_t dx = wrap_diff(x, poll_base_x, (map.valid ? map.x_size : 8u));
    // GET_REPORT の累計は Y の向きが割り込みのレポートと逆（上が正）。045E:0083 でユーザーが確かめた（2026-11-07）。X とホイールはそのまま
    const int32_t dy =
        (-wrap_diff(y, poll_base_y, (map.valid ? map.y_size : 8u)));
    const int32_t dw = wrap_diff(w, poll_base_w,
                                 ((map.valid && map.w_size) ? map.w_size : 8u));
    poll_base_x = x;
    poll_base_y = y;
    poll_base_w = w;
    apply(btn, dx, dy, dw, poll_buf, len);
}

// 止まったあとで「機器そのものが応答するか」を確かめる（制御転送は生きているか）。
// インタラプト EP だけが死んでいるのか、機器ごと落ちているのかを見分けるため。
static uint8_t probe_buf[18];
static void probe_done(tuh_xfer_t *xfer) {
    printf(
        "[mouse] probe: control transfer %s (%u bytes)\n",
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")),
        (unsigned)xfer->actual_len);
}

void usbmouse_probe(void) {
    if ((dev_addr_mouse == 0xFF)) {
        printf("[mouse] probe: no mouse\n");
        return;
    }
    if ((!tuh_descriptor_get_device(dev_addr_mouse, probe_buf, sizeof probe_buf,
                                    probe_done, 0)))
        printf("[mouse] probe: could not start the control transfer (busy?)\n");
}

// SET_PROTOCOL の結果を確かめる（切り替えに失敗していればホイールは来ない）
void tuh_hid_set_protocol_complete_cb(uint8_t daddr, uint8_t idx,
                                      uint8_t protocol) {
    const bool report = ((protocol != HID_PROTOCOL_BOOT));
    usbtab_protocol_done(daddr, idx,
                         protocol); // ペンタブレットの切り替え（2026-10-23）
    if (((daddr == dev_addr_mouse) && (idx == inst_mouse)))
        st.report_mode = report;
    printf("[mouse] set_protocol done: addr=%u inst=%u now %s\n", daddr, idx,
           (report ? "report" : "boot"));
}

void usbmouse_mount(uint8_t daddr, uint8_t instance, const uint8_t *desc_report,
                    uint16_t desc_len, bool low_speed_behind_hub) {
    // 【重要・2026-09-25】ハブのポートが揺れると同じマウスが二重に登録される
    // （addr=1 と addr=3 など）。以前はここで「最初の1台だけ」として早期 return していたため、
    // **2つ目にはレポートプロトコルへの切り替えが行われず**、そちらが実際に喋っている場合に
    // 3バイトのブートレポートしか来ず、ホイールが読めなかった。
    // → 追跡するアドレスは最初のものにしつつ、**記述子の解釈とプロトコル切替は毎回行う**。
    const bool first = ((dev_addr_mouse == 0xFF));
    if ((!raw)) {
        raw = app_alloc_psram_high((RAW_N * sizeof(raw_t)), 4, "mouse raw");
        raw_head = ((raw_tail = 0));
    } // 取れなければ記録しないだけ
    if (first) {
        dev_addr_mouse = daddr;
        inst_mouse = instance;
        st.buttons = 0;
        st.x = ((st.y = ((st.wheel = 0))));
        st.last_dx = ((st.last_dy = ((st.last_wheel = 0))));
    }
    st.connected = true;
    tuh_vid_pid_get(dev_addr_mouse, (&st.vid), (&st.pid));
    // TinyUSB は既定でブートプロトコルに切り替える（_hidh_default_protocol = HID_PROTOCOL_BOOT）が、
    // SET_PROTOCOL を STALL で返す機器では結果が無視されてレポート形式のまま残る。
    // その場合レポートの先頭にレポートIDが付くことがあり、ここの読み方とずれるので、
    // 黙って変な値を出さないよう印を出しておく。
    const uint8_t mode = tuh_hid_get_protocol(daddr, instance);
    printf("[mouse] ready: VID=%04X PID=%04X (addr=%u inst=%u) protocol=%s\n",
           st.vid, st.pid, daddr, instance,
           ((mode == HID_PROTOCOL_BOOT) ? "boot" : "report"));

    // ブートプロトコルのマウスレポートは仕様で3バイト {ボタン, X, Y} なので**ホイールが入らない**。
    // 記述子を解釈できたら、レポートプロトコルに切り替えてそちらの並びで読む。
    // 解釈を突き合わせられるよう、記述子そのものも出しておく
    if ((desc_report && desc_len)) {
        printf("[mouse] report descriptor (%u bytes):", (unsigned)desc_len);
        /* 長いダンプは UART ではなく RAM の USB ログへ */
        for (uint16_t i = 0; (i < desc_len); (i++)) {
            if (((i & 15) == 0))
                sgnano_usb_log("\n[mouse]  ");
            sgnano_usb_log(" %02x", desc_report[i]);
        }
        sgnano_usb_log("\n");
    }
    map.valid = false;
    if (((desc_report && desc_len) &&
         parse_mouse_report(desc_report, desc_len))) {
        st.has_wheel = ((map.w_size != 0));
        printf(
            "[mouse] report map: %u bytes id=%u btn@%u(%u) x@%u/%u y@%u/%u wheel@%u/%u\n",
            map.bytes, map.report_id, map.btn_bit, map.btn_count, map.x_bit,
            map.x_size, map.y_bit, map.y_size, map.w_bit, map.w_size);
        if ((map.w_size &&
             tuh_hid_set_protocol(daddr, instance, HID_PROTOCOL_REPORT))) {
            st.report_mode = true; // 切り替えが済むまではブートのレポートが来る
            printf(
                "[mouse] switching addr=%u inst=%u to report protocol (for the wheel)\n",
                daddr, instance);
        }
    } else {
        printf(
            "[mouse] could not parse the report descriptor -- using the boot layout\n");
    }

    // ハブ越しのロースピードでは、インタラプト転送が数レポートで止まる。制御転送に切り替える。
    if ((low_speed_behind_hub && SGNANO_MOUSE_CTRL_POLL)) {
        poll_len =
            (uint8_t)((map.valid && (map.bytes <= sizeof poll_buf)) ? map.bytes
                                                                    : 4);
        poll_busy = false;
        poll_next_ms = to_ms_since_boot(get_absolute_time());
        poll_base_ok = false;
        st.poll_ctrl = true;
        st.poll_ok = ((st.poll_fail = 0));
        printf(
            "[mouse] low speed behind a hub -- reading with GET_REPORT every %u ms (%u bytes)\n",
            (unsigned)POLL_INTERVAL_MS, (unsigned)poll_len);
    }
}

void usbmouse_umount(uint8_t daddr, uint8_t instance) {
    if (((daddr != dev_addr_mouse) || (instance != inst_mouse)))
        return;
    dev_addr_mouse = 0xFF;
    st.connected = false;
    st.buttons = 0;
    if (raw) {
        app_free_psram(raw);
        raw = NULL;
    }
    printf("[mouse] removed (addr=%u inst=%u)\n", daddr, instance);
}

// ブートプロトコルのレポート: [0]=ボタン [1]=X [2]=Y （[3]=ホイール、載せる機器のみ）
// 移動量は符号つき8bitなので、そのまま int8_t として読む。
// **1レポートごとにログを出してはいけない**（マウスは毎秒125回送ってくる。
// UART の printf は送り終わるまで待つので、アプリ時間を食い潰してしまう）。
// レポートからボタン・x・y・ホイールを読む。記述子どおりの長さならその並びで、ほかはブートの並び（切り替えの途中はこちらが来る）。
// 埋め草のビット（ボタンの上の未使用のビット）が立っていれば形の違うレポートとして false（GET_REPORT で時々混じった。2026-11-07）
static bool decode(const uint8_t *report, uint16_t len, uint8_t *btn,
                   int32_t *x, int32_t *y, int32_t *w) {
    if ((len < 3))
        return false;
    if (((map.valid && (len == map.bytes)) &&
         ((!map.report_id) || (report[0] == map.report_id)))) {
        const uint16_t off = ((map.report_id ? 8 : 0)); // レポートIDの1バイト分
        const uint16_t bb = (uint16_t)(map.btn_bit + off);
        if (((((map.btn_count < 8u) && ((bb % 8u) == 0u)) &&
              ((report[(bb / 8u)] >> map.btn_count) & 0xFFu)) &&
             (map.x_bit >= (uint16_t)(((map.btn_bit / 8u) + 1u) * 8u))))
            return false; // ボタンのバイトの埋め草
        *btn = (uint8_t)hid_field(report, len, bb, map.btn_count, false);
        *x = hid_field(report, len, (uint16_t)(map.x_bit + off), map.x_size,
                       true);
        *y = hid_field(report, len, (uint16_t)(map.y_bit + off), map.y_size,
                       true);
        *w = ((map.w_size ? hid_field(report, len, (uint16_t)(map.w_bit + off),
                                      map.w_size, true)
                          : 0));
        st.used_map = true;
    } else {
        st.used_map = false;
        *btn = report[0];
        *x = (int8_t)report[1];
        *y = (int8_t)report[2];
        *w = (((len >= 4) ? (int8_t)report[3] : 0));
    }
    return true;
}

// 累計の差（bits 幅で折り返す）
static int32_t wrap_diff(int32_t now, int32_t before, unsigned bits) {
    if (((bits == 0u) || (bits >= 32u)))
        return ((now - before));
    const uint32_t m = (((1u << bits) - 1u));
    uint32_t d = ((((uint32_t)(now - before)) & m));
    if ((d & (1u << (bits - 1u))))
        d |= (~m); // 符号を広げる
    return (int32_t)d;
}

// 動きを足す（割り込みの道と GET_REPORT の道で共通）。Y は HID の決まりどおり下が正
static void apply(uint8_t btn, int32_t dx, int32_t dy, int32_t dw,
                  const uint8_t *report, uint16_t len) {
    st.last_len = (uint8_t)((len > 255) ? 255 : len);
    st.reports++;
    st.raw_n = (uint8_t)((len > sizeof st.raw) ? sizeof st.raw : len);
    memcpy(st.raw, report, st.raw_n);
    if ((len < 8))
        st.len_seen |= (uint8_t)(1u << len);
    for (unsigned i = 0; ((i < st.raw_n) && (i < 8)); (i++))
        if (report[i])
            st.byte_active |= (uint8_t)(1u << i);
    if (dw) { // ホイールが動いたレポートを覚えておく
        st.wheel_events++;
        st.raw_w_n = st.raw_n;
        memcpy(st.raw_w, report, st.raw_n);
    }
    st.buttons = btn;
    st.last_dx = (int8_t)((dx < -128) ? -128 : ((dx > 127) ? 127 : dx));
    st.last_dy = (int8_t)((dy < -128) ? -128 : ((dy > 127) ? 127 : dy));
    st.last_wheel = (int8_t)((dw < -128) ? -128 : ((dw > 127) ? 127 : dw));
    st.x += dx;
    st.y += dy;
    st.wheel += dw;
}

// 割り込みの道のレポート（動きの差がそのまま入っている）
void usbmouse_report(const uint8_t *report, uint16_t len) {
    uint8_t btn;
    int32_t dx, dy, dw;
    if ((!decode(report, len, (&btn), (&dx), (&dy), (&dw))))
        return;
    poll_base_ok =
        false; // 割り込みの転送で読まれると、マウスの中の累計は 0 に戻る: GET_REPORT の基準を取り直す
    apply(btn, dx, dy, dw, report, len);
}

bool usbmouse_connected(void) {
    return st.connected;
}
uint8_t usbmouse_addr(void) {
    return dev_addr_mouse;
}
unsigned usbmouse_report_len(void) {
    return ((map.valid ? map.bytes : 4));
}

// 【実測・2026-09-25】ハブのポートが起動時に揺れると、同じマウスが addr=1 と addr=3 の
// ように**二重に登録される**（古いほうは残ったまま）。最初にマウントされたほうを覚えていると、
// 実際に喋っているのは別のアドレスということが起きる（張り直しも生死確認も空振りする）。
// → レポートが届いたアドレスへ乗り換える。
bool usbmouse_rebind(uint8_t daddr, uint8_t instance) {
    if (((dev_addr_mouse == daddr) && (inst_mouse == instance)))
        return false;
    printf("[mouse] following addr=%u inst=%u (was addr=%u inst=%u)\n", daddr,
           instance, dev_addr_mouse, inst_mouse);
    dev_addr_mouse = daddr;
    inst_mouse = instance;
    st.connected = true;
    tuh_vid_pid_get(daddr, (&st.vid), (&st.pid));
    return true;
}
const usbmouse_state_t *usbmouse_state(void) {
    return (&st);
}

void usbmouse_clear_travel(void) {
    st.x = ((st.y = ((st.wheel = 0))));
}

void usbmouse_print_info(void) {
    if ((!st.connected)) {
        printf("[mouse] no mouse\n");
        return;
    }
    printf(
        "[mouse] VID=%04X PID=%04X x=%ld y=%ld wheel=%ld buttons=%c%c%c reports=%u"
        " len=%u map=%d wheel_in_descriptor=%d\n",
        st.vid, st.pid, (long)st.x, (long)st.y, (long)st.wheel,
        ((st.buttons & USBMOUSE_BTN_LEFT) ? 'L' : '-'),
        ((st.buttons & USBMOUSE_BTN_MIDDLE) ? 'M' : '-'),
        ((st.buttons & USBMOUSE_BTN_RIGHT) ? 'R' : '-'), (unsigned)st.reports,
        (unsigned)st.last_len, (int)st.used_map, (int)st.has_wheel);
    printf(
        "[mouse] protocol now = %s, bytes with data = %02x, report lengths seen = %02x\n",
        ((tuh_hid_get_protocol(dev_addr_mouse, inst_mouse) == HID_PROTOCOL_BOOT)
             ? "boot"
             : "report"),
        (unsigned)st.byte_active, (unsigned)st.len_seen);
    printf("[mouse] last report:");
    for (unsigned i = 0; (i < st.raw_n); (i++))
        printf(" %02x", st.raw[i]);
    printf("   wheel events=%u", (unsigned)st.wheel_events);
    if (st.raw_w_n) {
        printf("   last with wheel:");
        for (unsigned i = 0; (i < st.raw_w_n); (i++))
            printf(" %02x", st.raw_w[i]);
    }
    printf("\n");
}
