// USB の LAN アダプタ（CDC-ECM）のアプリ時間側（2026-10-10）。ecm.h を参照。フラッシュ。
//
// 手順（列挙が終わってから。制御転送は 1 本ずつ、完了は ecm_drv.c の ecm_ctl_done が印を立てる）:
//   機器記述子（構成の数）-> 構成 2.. の記述子（頭 9 バイト -> 全部）から CDC-ECM（クラス 02h / サブクラス 06h）を探す
//   -> SET_CONFIGURATION -> MAC アドレスの文字列（Ethernet Networking 機能記述子の iMACAddress）
//   -> エンドポイントを開く（通知の割り込み IN・bulk IN / OUT）-> SET_INTERFACE（データの口を代替 1 に）
//   -> SET_ETHERNET_PACKET_FILTER -> 受信と通知を出しておく
// 受信は 1 フレームずつ（届いたらアプリ時間に処理して出し直す）。RP2350 の HCD は bulk も割り込みの枠で 1ms ごとに 64 バイトなので、
// 受信は最大で約 64 KB/s（ping や DHCP には十分）
#include "net/ecm.h"
#include "net/ecm_int.h"
#include "net/netif.h"
#include "input/usbkbd.h"
#include "input/usbhost_internal.h"
#include "mem/appmem.h"
#include "psram/psram.h"
#include "video/video.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include "host/usbh_pvt.h"
#include "hardware/structs/usb.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

enum {
    E_NONE,
    E_WAIT,
    E_DEV,
    E_CFGH,
    E_CFG,
    E_SETCFG,
    E_MAC,
    E_SETITF,
    E_FILTER,
    E_AX,
    E_UP,
    E_FAIL
};
static const char *const state_name[] = {"none",
                                         "waiting",
                                         "device descriptor",
                                         "configuration header",
                                         "configuration",
                                         "set configuration",
                                         "MAC address",
                                         "set interface",
                                         "packet filter",
                                         "AX88179 setup",
                                         "up",
                                         "failed"};

#define SETTLE_MS 500u
#define ECM_TXQ 4u // 送信の待ち行列の本数
#define ECM_APP_US_MIN                                                         \
    300u // これだけアプリ時間が残っていなければ、受信と lwIP の処理は次のフレームへ                    // 列挙が終わってから最初の制御転送までの間
#define CTL_MS 2000u // 制御転送の上限

static struct {
    uint8_t state;
    uint8_t nconf, cfg_idx, cfg_value;
    uint16_t cfg_total;
    uint8_t comm_itf, data_itf, data_alt, mac_idx;
    uint8_t ep_desc
        [3]
        [7]; // 通知・bulk IN・bulk OUT のエンドポイント記述子（開くときに渡す）
    uint8_t mac[6];
    bool link, mac_ok;
    uint32_t speed_bps;
    uint32_t ctl_ms;
    uint32_t rx_frames, tx_frames, rx_errors, tx_drops, tx_busy_skips;
    bool txq_psram
        [ECM_TXQ]; // txq の各本を PSRAM（キャッシュの窓）から取った（2026-11-19）
    bool
        tx_data1; // bulk OUT の次の PID（epx で送るので自分で持つ。SET_INTERFACE で DATA0 から）
    uint16_t tx_len; // 送っている長さ（完了を待つ。0 = 送っていない）
    // 送信の待ち行列（2026-10-10、TCP は続けて何本も送るので 1 本では取りこぼす）。ファイラーのアリーナから借りる
    uint8_t *txq[ECM_TXQ];
    uint16_t txq_len[ECM_TXQ];
    uint8_t txq_head, txq_n; // 次に送る所・入っている数
    uint32_t txq_head_ms;    // 先頭が待ち始めた時刻（0.5 秒送れなければ捨てる）
    char why[64];
    uint8_t retries; // 手順の途中の失敗のやり直しの回数（2026-10-23）
    // AX88179（2026-10-23）
    uint8_t ax_step; // 初期化の何段目か（AX_INIT）
    uint8_t
        ax_lstep; // リンクが上がったときの段（0 = 何もしない、1.. = AX_LINK_*）
    uint16_t ax_physr; // PHY の状態（GMII_PHY_PHYSR）
    uint32_t
        ax_wait_ms; // この時刻まで次の段を出さない（PHY の電源・時計の切り替えのあと）
    uint32_t ax_rx_pkts,
        ax_rx_bad; // 切り分けたパケットの数・壊れていた転送やパケットの数
    tusb_control_request_t req;
} E;

// ---- AX88179 / AX88178A（2026-10-23）----
// Linux の drivers/net/usb/ax88179_178a.c に倣う。制御転送はベンダーの要求: MAC のレジスタは bRequest 1、wValue = レジスタ、
// wIndex = 長さ。PHY は bRequest 2、wValue = PHY の番号（3）、wIndex = PHY のレジスタ。書くのは 0x40、読むのは 0xC0。
// 受信: 1 回の転送に複数のパケットがまとめて入り、末尾 4 バイトに「パケットの数（下位 16 ビット）・頭の表の位置（上位）」、
// 頭の表は 1 パケット 4 バイト（長さはビット 16..28、CRC の誤り bit29・捨てた bit31）。各パケットは 2 バイトの詰め物で始まり、8 バイト境界。
// フルスピードの RP2350 では、まとめる大きさを 1KB に絞る（Linux の既定は 24KB。受信のバッファは AX_RX_MAX）。
// 送信: パケットの前に 8 バイトの頭（長さ・MSS = 0）。全体が 64 の倍数になるときは頭に詰め物の印を立てて 1 バイト足す（usbnet と同じ）
#define AX_HDR 8u
enum { AXW = 0, AXR = 1 };
typedef struct {
    uint8_t req, dir;
    uint16_t value, index, len;
    uint8_t data[6];
    uint16_t delay_ms;
} ax_step_t;
static const ax_step_t AX_INIT[] = {
    {1,
     AXW,
     0x26,
     2,
     2,
     {0x00, 0x00},
     0}, // AX_PHYPWR_RSTCTL = 0（PHY の電源を落として）
    {1, AXW, 0x26, 2, 2, {0x20, 0x00}, 200}, //   = IPRL（入れる）、200ms 待つ
    {1, AXW, 0x33, 1, 1, {0x03}, 100}, // AX_CLK_SELECT = ACS | BCS、100ms 待つ
    {1, AXR, 0x10, 6, 6, {0}, 0},      // AX_NODE_ID（MAC アドレス）
    {1,
     AXW,
     0x2E,
     5,
     5,
     {7, 0x4F, 0x00, 0x01, 0x08},
     0}, // AX_RX_BULKIN_QCTRL: まとめるのは 1KB まで
    {1, AXW, 0x55, 1, 1, {0x34}, 0}, // AX_PAUSE_WATERLVL_LOW
    {1, AXW, 0x54, 1, 1, {0x52}, 0}, // AX_PAUSE_WATERLVL_HIGH
    {1,
     AXW,
     0x34,
     1,
     1,
     {0x00},
     0}, // AX_RXCOE_CTL = 0（チェックサムの肩代わりは使わない。lwIP が確かめる）
    {1, AXW, 0x35, 1, 1, {0x00}, 0}, // AX_TXCOE_CTL = 0
    {1,
     AXW,
     0x0B,
     2,
     2,
     {0xAA, 0x03},
     0}, // AX_RX_CTL = DROPCRCERR | IPE | START | AP | AB | AMALL
    {1,
     AXW,
     0x22,
     2,
     2,
     {0x33, 0x01},
     0}, // AX_MEDIUM_STATUS_MODE = 受信 | フロー制御 | 全二重 | ギガ（リンクが上がったら直す）
    {2,
     AXW,
     0x03,
     0x00,
     2,
     {0x00, 0x12},
     0}, // PHY の BMCR = 自動ネゴシエーションを入れてやり直す（0x1200）
};
#define AX_INIT_N (sizeof AX_INIT / sizeof AX_INIT[0])
enum { AX_LINK_PHYSR = 1, AX_LINK_MEDIUM, AX_LINK_QCTRL, AX_LINK_DONE };
static inline uint32_t le32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static inline unsigned tx_hdr(void) {
    return (((ecm_d.kind == LAN_KIND_AX88179) ? AX_HDR : 0u));
}

// 手順の制御転送の受け場と、TinyUSB に渡す転送の中身（2026-10-23、ユーザー指示で SRAM に固定）。以前は送信の 1 本目（tx_buf）と兼ね、
// 転送の中身はアプリのスタックの上だった。LAN のタスクのスタックは PSRAM なので、USB に関わるものはここ（.bss = SRAM）に置く。
// RTL8153 の構成 2 の記述子は全体で 80 バイト、MAC の文字列記述子は 64 バイト
#define ECM_CTL_BUF 256u
static uint8_t ecm_ctl_buf[ECM_CTL_BUF] __attribute__((aligned(4)));
static tuh_xfer_t ecm_ctl_x;
#define ECM_RETRIES                                                            \
    3u // 手順の途中で失敗したら、初めから（構成記述子の読み出しから）やり直す回数

static void tx_try(void);

static void fail(const char *why) {
    snprintf(E.why, sizeof E.why, "%s", why);
    // 手順の途中の失敗はやり直す（2026-10-23）。LAN の線をつないだまま起動すると、構成記述子が「成功・0 バイト」で返ることがあり、
    // 1 回で諦めると次に機器をつなぎ直すまで LAN が使えなかった
    if (((E.state < E_UP) && (E.retries < ECM_RETRIES))) {
        E.retries++;
        printf("[ecm] %04X:%04X: %s -- trying again from the start (%u/%u)\n",
               ecm_d.vid, ecm_d.pid, why, E.retries, ECM_RETRIES);
        E.state = E_WAIT;
        E.ctl_ms = 0;
        ecm_d.claimed_ms =
            to_ms_since_boot(get_absolute_time()); // SETTLE_MS 待ってから
        return;
    }
    E.state = E_FAIL;
    printf("[ecm] %04X:%04X: %s\n", ecm_d.vid, ecm_d.pid, why);
}

// 制御転送を 1 本出す。受け場は ecm_ctl_buf（SRAM）
static bool ctl(uint8_t bm, uint8_t req, uint16_t value, uint16_t index,
                uint16_t len) {
    E.req = (tusb_control_request_t){.bmRequestType = bm,
                                     .bRequest = req,
                                     .wValue = tu_htole16(value),
                                     .wIndex = tu_htole16(index),
                                     .wLength = tu_htole16(len)};
    if ((len > ECM_CTL_BUF))
        return false;
    ecm_ctl_x = (tuh_xfer_t){.daddr = ecm_d.daddr,
                             .ep_addr = 0,
                             .setup = (&E.req),
                             .buffer = ((len ? ecm_ctl_buf : NULL)),
                             .complete_cb = ecm_ctl_done,
                             .user_data = 0};
    ecm_d.ctl_pending = true;
    if ((!tuh_control_xfer((&ecm_ctl_x)))) {
        ecm_d.ctl_pending = false;
        return false;
    } // 塞がっていた: 次のフレームで出し直す
    E.ctl_ms = to_ms_since_boot(get_absolute_time());
    return true;
}
#define GET_DESC(type, idx, len)                                               \
    ctl(0x80, TUSB_REQ_GET_DESCRIPTOR, (uint16_t)(((type) << 8) | (idx)),      \
        (type) == TUSB_DESC_STRING ? 0x0409u : 0u, (len))

// 構成記述子から CDC-ECM を探す。見つかれば true（E に口とエンドポイントを控える）
static bool parse_ecm(const uint8_t *p, unsigned total) {
    uint8_t cur_itf = 0xFF, cur_alt = 0, cur_class = 0, cur_sub = 0;
    bool comm = false;
    memset(E.ep_desc, 0, sizeof E.ep_desc);
    E.comm_itf = ((E.data_itf = 0xFF));
    E.mac_idx = 0;
    for (unsigned o = 0;
         ((((o + 2u) <= total) && (p[o] >= 2u)) && ((o + p[o]) <= total));
         (o += p[o])) {
        const uint8_t *d = ((p + o));
        if (((d[1] == TUSB_DESC_INTERFACE) && (d[0] >= 9u))) {
            cur_itf = d[2];
            cur_alt = d[3];
            cur_class = d[5];
            cur_sub = d[6];
            if (((cur_class == 0x02) && (cur_sub == 0x06))) {
                comm = true;
                E.comm_itf = cur_itf;
            }
        } else if (((((d[1] == 0x24) && (d[0] >= 13u)) && (d[2] == 0x0F)) &&
                    (cur_itf ==
                     E.comm_itf))) { // Ethernet Networking 機能記述子
            E.mac_idx = d[3];
        } else if (((((d[1] == 0x24) && (d[0] >= 5u)) && (d[2] == 0x06)) &&
                    (cur_itf == E.comm_itf))) { // Union: 主 = 通信、従 = データ
            E.data_itf = d[4];
        } else if (((d[1] == TUSB_DESC_ENDPOINT) && (d[0] >= 7u))) {
            const uint8_t ep = d[2], type = ((d[3] & 3u));
            if ((((comm && (cur_itf == E.comm_itf)) &&
                  (type == TUSB_XFER_INTERRUPT)) &&
                 (ep & 0x80u)))
                memcpy(E.ep_desc[0], d, 7);
            else if ((((cur_class == 0x0A) && (cur_alt != 0)) &&
                      (type == TUSB_XFER_BULK))) {
                E.data_itf = cur_itf;
                E.data_alt = cur_alt;
                memcpy(E.ep_desc[((ep & 0x80u) ? 1 : 2)], d, 7);
            }
        }
    }
    return ((((comm && E.mac_idx) && E.ep_desc[1][0]) && E.ep_desc[2][0]));
}

static unsigned rx_rearm_fails,
    int_rearm_fails; // 再要求が失敗した回数（最初の数回だけログに出す。2026-11-05）
static void arm_rx(void) {
    if ((((!ecm_d.rx_buf) || ecm_d.rx_armed) || ecm_d.rx_done))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((ecm_d.rx_retry_ms && ((int32_t)(now - ecm_d.rx_retry_ms) < 0)))
        return; // 失敗直後は待つ（2026-11-05）
    ecm_d.rx_armed = true;
    if ((!usbh_edpt_xfer(ecm_d.daddr, ecm_d.ep_in, ecm_d.pkt,
                         sizeof ecm_d.pkt))) {
        ecm_d.rx_armed = false;
        ecm_d.rx_retry_ms =
            ((now + 1000u)); // 毎フレームの Failed で表示を圧迫しない
        if (((rx_rearm_fails++) < 4))
            printf("[ecm] rx re-arm failed (%u)\n", rx_rearm_fails);
    } else
        ecm_d.rx_retry_ms = 0;
}
static void arm_int(void) {
    if ((((!ecm_d.ep_int) || ecm_d.int_armed) || ecm_d.int_done))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((ecm_d.int_retry_ms && ((int32_t)(now - ecm_d.int_retry_ms) < 0)))
        return; // 失敗直後は待つ（2026-11-05）
    ecm_d.int_armed = true;
    if ((!usbh_edpt_xfer(ecm_d.daddr, ecm_d.ep_int, ecm_d.note[ecm_d.int_buf],
                         sizeof ecm_d.note[0]))) {
        ecm_d.int_armed = false;
        ecm_d.int_retry_ms = ((now + 1000u));
        if (((int_rearm_fails++) < 4))
            printf("[ecm] int re-arm failed (%u)\n", int_rearm_fails);
    } else
        ecm_d.int_retry_ms = 0;
}

// 受信 1 本・送信 ECM_TXQ 本（手順の制御転送の受け場は別: ecm_ctl_buf）
// SRAM が足りないときは PSRAM のキャッシュの窓から取る（2026-11-19）。キャッシュを通さない
// 0x15... のままだと USB の処理が間に合わず、ウォッチドッグ再起動になったため。
static void *lan_psram(size_t n, const char *name) {
    void *p = app_alloc_psram_high(n, 4, name);
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}
static void lan_psram_free(void *p) {
    if (p)
        app_free_psram(
            (void *)(((uintptr_t)p - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}

static bool get_bufs(void) {
    const uint16_t cap =
        (((ecm_d.kind == LAN_KIND_AX88179) ? AX_RX_MAX : ECM_FRAME_MAX));
    if ((ecm_d.rx_buf && (ecm_d.rx_cap != cap))) {
        if (ecm_d.rx_psram)
            lan_psram_free(ecm_d.rx_buf);
        else
            app_free(ecm_d.rx_buf);
        ecm_d.rx_buf = NULL;
        ecm_d.rx_psram = false;
    }
    // 2026-12-14: LAN の送受信フレーム領域（10.3KB）は PSRAM のキャッシュ窓を優先する。
    // 起動バナーのテキスト行の直下に SRAM で刺さると、SGX 実行時に SRAM を分断して
    // ymfm.opl（18.9KB）等が FLASH fallback へ落ち、DOOM が極端に遅くなるため。
    vmem_lend_hold(true);
    if ((!ecm_d.rx_buf)) {
        ecm_d.rx_buf = lan_psram(cap, "lan rx");
        ecm_d.rx_psram = ((ecm_d.rx_buf != NULL));
        if ((!ecm_d.rx_buf))
            ecm_d.rx_buf = app_alloc_high(cap, 4, "lan rx");
        ecm_d.rx_cap = ((ecm_d.rx_buf ? cap : 0u));
    }
    for (unsigned i = 0; (i < ECM_TXQ); (i++))
        if ((!E.txq[i])) {
            E.txq[i] = lan_psram(ECM_FRAME_MAX, "lan tx");
            E.txq_psram[i] = ((E.txq[i] != NULL));
            if ((!E.txq[i]))
                E.txq[i] = app_alloc_high(ECM_FRAME_MAX, 4, "lan tx");
        }
    vmem_lend_hold(false);
    ecm_d.tx_buf = E.txq[0];
    for (unsigned i = 0; (i < ECM_TXQ); (i++))
        if ((!E.txq[i]))
            return false;
    return ((ecm_d.rx_buf != NULL));
}

static void free_bufs(void) {
    if (ecm_d.rx_buf) {
        if (ecm_d.rx_psram)
            lan_psram_free(ecm_d.rx_buf);
        else
            app_free(ecm_d.rx_buf);
        ecm_d.rx_buf = NULL;
        ecm_d.rx_psram = false;
    }
    for (unsigned i = 0; (i < ECM_TXQ); (i++))
        if (E.txq[i]) {
            if (E.txq_psram[i])
                lan_psram_free(E.txq[i]);
            else
                app_free(E.txq[i]);
            E.txq[i] = NULL;
            E.txq_psram[i] = false;
        }
    ecm_d.tx_buf = NULL;
    E.txq_n = 0;
    E.txq_head = 0;
}

// 制御転送が返ったあとの処理。次の段へ進める
static void ctl_finished(void) {
    const bool ok = ((ecm_d.ctl_result == XFER_RESULT_SUCCESS));
    const uint8_t *b = ecm_ctl_buf;
    switch (E.state) {
    case E_DEV:
        if (((!ok) || (b[1] != TUSB_DESC_DEVICE))) {
            fail("could not read the device descriptor");
            return;
        }
        E.nconf = b[17];
        printf("[ecm] %04X:%04X: %u configuration(s)\n", ecm_d.vid, ecm_d.pid,
               E.nconf);
        if ((E.nconf < 2u)) {
            fail("no second configuration (no CDC-ECM)");
            return;
        }
        E.cfg_idx = 1; // 構成 1（idx 0）は独自方式。2 番目から探す
        E.state = E_CFGH;
        break;
    case E_CFGH:
        if (((!ok) || (b[1] != TUSB_DESC_CONFIGURATION))) {
            fail("could not read a configuration descriptor");
            return;
        }
        E.cfg_total = (uint16_t)(b[2] | (b[3] << 8));
        E.cfg_value = b[5];
        if ((E.cfg_total > ECM_CTL_BUF))
            E.cfg_total = ECM_CTL_BUF; // 頭から ECM_CTL_BUF バイトだけ見る
        E.state = E_CFG;
        break;
    case E_CFG:
        if ((!ok)) {
            fail("could not read a configuration descriptor");
            return;
        }
        if (parse_ecm(b, ecm_d.ctl_len)) {
            printf(
                "[ecm] configuration %u (index %u) is CDC-ECM: itf %u / data %u alt %u, ep int %02X in %02X out %02X\n",
                E.cfg_value, E.cfg_idx, E.comm_itf, E.data_itf, E.data_alt,
                E.ep_desc[0][2], E.ep_desc[1][2], E.ep_desc[2][2]);
            E.state = E_SETCFG;
            break;
        }
        printf("[ecm] configuration %u (index %u): not CDC-ECM (%u bytes)\n",
               E.cfg_value, E.cfg_idx, ecm_d.ctl_len);
        if (((++E.cfg_idx) >= E.nconf)) {
            fail("no CDC-ECM configuration");
            return;
        }
        E.state = E_CFGH;
        break;
    case E_SETCFG:
        if ((!ok)) {
            fail("SET_CONFIGURATION failed");
            return;
        }
        E.state = E_MAC;
        break;
    case E_MAC: {
        // 文字列は 12 桁の 16 進（UTF-16LE）
        E.mac_ok = false;
        if (((ok && (b[1] == TUSB_DESC_STRING)) && (b[0] >= 26u))) {
            E.mac_ok = true;
            for (unsigned i = 0; (i < 12u); (i++)) {
                const char c = (char)b[(2 + (i * 2))];
                const unsigned v =
                    ((((c >= '0') && (c <= '9'))
                          ? (unsigned)(c - '0')
                          : (((c >= 'A') && (c <= 'F'))
                                 ? (unsigned)((c - 'A') + 10)
                                 : (((c >= 'a') && (c <= 'f'))
                                        ? (unsigned)((c - 'a') + 10)
                                        : 16u))));
                if ((v > 15u)) {
                    E.mac_ok = false;
                    break;
                }
                E.mac[(i / 2u)] =
                    (uint8_t)((i & 1u) ? (E.mac[(i / 2u)] | v) : (v << 4));
            }
        }
        if ((!E.mac_ok)) {
            fail("could not read the MAC address");
            return;
        }
        // エンドポイントを開く（ECM の構成でも、構成 1 で TinyUSB がこのドライバに
        // 結び付けた番号と同じことを確かめる）。0.21.0 の HCD は端点プールから
        // 取るので、空きの数は前もって数えず、開けなかったら止める。
        for (unsigned i = 0; (i < 3u); (i++)) {
            if ((!E.ep_desc[i][0]))
                continue;
            if ((!tuh_edpt_open(ecm_d.daddr,
                                (const tusb_desc_endpoint_t *)E.ep_desc[i]))) {
                fail("could not open an endpoint");
                return;
            }
        }
        ecm_d.ep_int = ((E.ep_desc[0][0] ? E.ep_desc[0][2] : 0));
        ecm_d.ep_in = E.ep_desc[1][2];
        ecm_d.ep_out = E.ep_desc[2][2];
        E.state = E_SETITF;
        break;
    }
    case E_SETITF:
        if ((!ok)) {
            fail("SET_INTERFACE failed");
            return;
        }
        E.state = E_FILTER;
        E.tx_data1 = false;
        break;
    case E_AX: {
        const ax_step_t *st = (&AX_INIT[E.ax_step]);
        if ((!ok)) {
            fail("an AX88179 register write failed");
            return;
        }
        if (((st->dir == AXR) && (st->value == 0x10))) { // MAC アドレス
            if ((ecm_d.ctl_len < 6u)) {
                fail("could not read the MAC address");
                return;
            }
            memcpy(E.mac, b, 6);
            E.mac_ok = true;
        }
        if (st->delay_ms)
            E.ax_wait_ms =
                ((to_ms_since_boot(get_absolute_time()) + st->delay_ms));
        if (((++E.ax_step) < AX_INIT_N))
            break;
        // エンドポイントを開く（引き受けた口のもの。TinyUSB はこのドライバに
        // 結び付けている）。0.21.0 の HCD のプールから取る。
        for (unsigned i = 0; (i < 3u); (i++)) {
            if ((!ecm_d.ax_ep[i][0]))
                continue;
            if ((!tuh_edpt_open(ecm_d.daddr, (const tusb_desc_endpoint_t *)
                                                 ecm_d.ax_ep[i]))) {
                fail("could not open an endpoint");
                return;
            }
        }
        ecm_d.ep_int = ((ecm_d.ax_ep[0][0] ? ecm_d.ax_ep[0][2] : 0));
        ecm_d.ep_in = ecm_d.ax_ep[1][2];
        ecm_d.ep_out = ecm_d.ax_ep[2][2];
        E.tx_data1 = false;
        E.state = E_UP;
        E.link =
            false; // リンクは割り込みの知らせで（上がったら AX_LINK_* で媒体のモードを合わせる）
        printf(
            "[ecm] AX88179 up: MAC %02X:%02X:%02X:%02X:%02X:%02X, ep int %02X in %02X out %02X (waiting for the link)\n",
            E.mac[0], E.mac[1], E.mac[2], E.mac[3], E.mac[4], E.mac[5],
            ecm_d.ep_int, ecm_d.ep_in, ecm_d.ep_out);
        break;
    }
    case E_FILTER: // 断られても先へ（既定で受ける機器が多い）
        if ((!ok))
            printf("[ecm] SET_ETHERNET_PACKET_FILTER refused (going on)\n");
        E.state = E_UP;
        printf("[ecm] up: MAC %02X:%02X:%02X:%02X:%02X:%02X\n", E.mac[0],
               E.mac[1], E.mac[2], E.mac[3], E.mac[4], E.mac[5]);
        netstack_link(
            true); // 通知が来ない機器もあるので、上がったものとして始める（通知で直す）
        E.link = true;
        break;
    default:
        break;
    }
}

// 次の段の制御転送を出す
static void ctl_issue(void) {
    bool sent = false;
    switch (E.state) {
    case E_DEV:
        sent = GET_DESC(TUSB_DESC_DEVICE, 0, 18);
        break;
    case E_CFGH:
        sent = GET_DESC(TUSB_DESC_CONFIGURATION, E.cfg_idx, 9);
        break;
    case E_CFG:
        sent = GET_DESC(TUSB_DESC_CONFIGURATION, E.cfg_idx, E.cfg_total);
        break;
    case E_SETCFG:
        sent = ctl(0x00, TUSB_REQ_SET_CONFIGURATION, E.cfg_value, 0, 0);
        break;
    case E_MAC:
        sent = GET_DESC(TUSB_DESC_STRING, E.mac_idx, 64);
        break;
    case E_SETITF:
        sent = ctl(0x01, TUSB_REQ_SET_INTERFACE, E.data_alt, E.data_itf, 0);
        break;
    case E_FILTER:
        sent = ctl(0x21, 0x43, 0x000E, E.comm_itf, 0);
        break; // 宛先が自分・全マルチキャスト・ブロードキャスト
    case E_AX: {
        if ((E.ax_wait_ms && ((int32_t)(to_ms_since_boot(get_absolute_time()) -
                                        E.ax_wait_ms) < 0)))
            return;
        E.ax_wait_ms = 0;
        const ax_step_t *st = (&AX_INIT[E.ax_step]);
        if ((st->dir == AXW))
            memcpy(ecm_ctl_buf, st->data, st->len);
        sent = ctl(((st->dir == AXW) ? 0x40 : 0xC0), st->req, st->value,
                   st->index, st->len);
        break;
    }
    default:
        return;
    }
    (void)sent; // 出せなければ次のフレームで出し直す
}

// 通知（割り込み IN）: NETWORK_CONNECTION（00h、wValue 1 = つながった）・CONNECTION_SPEED_CHANGE（2Ah、8 バイトの速さ）
static void note_received(void) {
    const uint8_t *n = ecm_d.note[ecm_d.int_ready];
    if ((ecm_d.kind ==
         LAN_KIND_AX88179)) { // 8 バイト、最初の 32 ビットの bit16 がリンク（AX_INT_PPLS_LINK）
        if ((ecm_d.int_len[ecm_d.int_ready] < 8u))
            return;
        const bool up = (((le32(n) >> 16) & 1u));
        if (((up == E.link) && (!(up && E.ax_lstep))))
            return;
        if (up) {
            if ((!E.ax_lstep))
                E.ax_lstep = AX_LINK_PHYSR;
            // 媒体のモードを合わせてから netstack_link(true)
        } else {
            E.link = false;
            E.ax_lstep = 0;
            printf("[ecm] link down\n");
            netstack_link(false);
        }
        return;
    }
    if (((ecm_d.int_len[ecm_d.int_ready] >= 8u) && (n[1] == 0x00))) {
        const bool up = ((n[2] != 0));
        if ((up != E.link)) {
            E.link = up;
            printf("[ecm] link %s\n", (up ? "up" : "down"));
            netstack_link(up);
        }
    } else if (((ecm_d.int_len[ecm_d.int_ready] >= 16u) && (n[1] == 0x2A))) {
        E.speed_bps = (uint32_t)(((n[8] | (n[9] << 8)) | (n[10] << 16)) |
                                 ((uint32_t)n[11] << 24));
    }
}

// AX88179: リンクが上がったとき、PHY の状態を読んで媒体のモードと受信のまとめ方を合わせる（Linux の ax88179_link_reset）。
// 上がったあとの制御転送なので、ここで 1 本ずつ出して受ける
static void ax_link_poll(void) {
    if (((!E.ax_lstep) || (ecm_d.kind != LAN_KIND_AX88179)))
        return;
    if (ecm_d.ctl_pending) {
        if (((to_ms_since_boot(get_absolute_time()) - E.ctl_ms) > CTL_MS)) {
            tuh_edpt_abort_xfer(ecm_d.daddr, 0);
            ecm_d.ctl_pending = false;
            E.ax_lstep = AX_LINK_PHYSR;
            E.ctl_ms = 0;
        }
        return;
    }
    if (E.ctl_ms) { // 出した段が返った
        E.ctl_ms = 0;
        if ((ecm_d.ctl_result != XFER_RESULT_SUCCESS)) {
            E.ax_lstep = AX_LINK_PHYSR;
            return;
        } // もう一度、初めから
        if ((E.ax_lstep == AX_LINK_PHYSR)) {
            E.ax_physr = (uint16_t)(ecm_ctl_buf[0] | (ecm_ctl_buf[1] << 8));
            if ((!(E.ax_physr & 0x0400u))) {
                E.ax_lstep = 0;
                return;
            } // PHY はまだリンクしていない（次の知らせを待つ）
        }
        if (((++E.ax_lstep) == AX_LINK_DONE)) {
            E.ax_lstep = 0;
            const unsigned sp = ((E.ax_physr & 0xC000u));
            E.speed_bps = (((sp == 0x8000u)
                                ? 1000000000u
                                : ((sp == 0x4000u) ? 100000000u : 10000000u)));
            E.link = true;
            printf("[ecm] link up (%s, %s duplex)\n",
                   ((sp == 0x8000u) ? "1000M"
                                    : ((sp == 0x4000u) ? "100M" : "10M")),
                   ((E.ax_physr & 0x2000u) ? "full" : "half"));
            netstack_link(true);
            return;
        }
    }
    bool sent = false;
    switch (E.ax_lstep) {
    case AX_LINK_PHYSR:
        sent = ctl(0xC0, 2, 0x03, 0x11, 2);
        break; // PHY の GMII_PHY_PHYSR
    case AX_LINK_MEDIUM: {
        const unsigned sp = ((E.ax_physr & 0xC000u));
        uint16_t mode =
            (((0x0100u | 0x0020u) |
              0x0010u)); // 受信 | 送りのフロー制御 | 受けのフロー制御
        if ((sp == 0x8000u))
            mode |= ((0x0001u | 0x0008u)); // ギガ（125MHz）
        else if ((sp == 0x4000u))
            mode |= 0x0200u; // 100M
        if ((E.ax_physr & 0x2000u))
            mode |= 0x0002u; // 全二重
        ecm_ctl_buf[0] = (uint8_t)mode;
        ecm_ctl_buf[1] = (uint8_t)(mode >> 8);
        sent = ctl(0x40, 1, 0x22, 2, 2);
        break;
    }
    case AX_LINK_QCTRL: {
        static const uint8_t q[5] = {
            7, 0x4F, 0x00, 0x01,
            0x08}; // フルスピード: まとめるのは 1KB まで（AX_RX_MAX に収まる）
        memcpy(ecm_ctl_buf, q, 5);
        sent = ctl(0x40, 1, 0x2E, 5, 5);
        break;
    }
    default:
        E.ax_lstep = 0;
        return;
    }
    (void)sent; // 出せなければ次のフレームで
}

// AX88179: まとめて届いた 1 回の転送を切り分けて、1 パケットずつ IP の処理へ（Linux の ax88179_rx_fixup）
static void ax_rx(const uint8_t *b, unsigned n) {
    if ((n < 4u)) {
        E.ax_rx_bad++;
        return;
    }
    n -= 4u;
    const uint32_t h = le32((b + n));
    const unsigned cnt = ((h & 0xFFFFu)), off = ((h >> 16));
    if (((!cnt) || ((off + (cnt * 4u)) > n))) {
        E.ax_rx_bad++;
        return;
    }
    unsigned pos = 0;
    for (unsigned i = 0; (i < cnt); (i++)) {
        const uint32_t ph = le32(((b + off) + (i * 4u)));
        const unsigned len = (((ph >> 16) & 0x1FFFu)),
                       padded = (((len + 7u) & (~7u)));
        if ((!len))
            continue; // 揃えのための空の頭
        if ((((pos + padded) > off) && ((pos + len) > off))) {
            E.ax_rx_bad++;
            return;
        }
        if (((ph & 0xA0000000u) || (len < (2u + 14u)))) {
            E.ax_rx_bad++;
            pos += padded;
            continue;
        } // CRC の誤り・捨てた・短すぎ
        E.rx_frames++;
        E.ax_rx_pkts++;
        netstack_input(((b + pos) + 2u),
                       (len - 2u)); // 先頭 2 バイトは IP の揃えの詰め物
        pos += padded;
    }
}

static bool ecm_enabled = true;
bool ecm_is_enabled(void) {
    return ecm_enabled;
}
void ecm_set_enabled(bool on) {
    if (on) {
        ecm_enabled = true;
        return;
    }
    if ((!ecm_enabled))
        return;
    ecm_enabled = false;
    ecm_stop(); // 受け場を SRAM へ返す
}

void ecm_app_time(bool run) {
    if ((!ecm_enabled))
        return;
    if (ecm_d.gone) { // 外れた: 片付ける（エンドポイントは TinyUSB が閉じた）
        free_bufs();
        if ((E.state == E_UP))
            netstack_link(false);
        memset((&E), 0, sizeof E);
        ecm_d.gone = false;
        printf("[ecm] the LAN adapter went away\n");
        return;
    }
    if (((!ecm_d.claimed) || (!run)))
        return;
    if ((E.state == E_NONE)) {
        E.state = E_WAIT;
        if ((ecm_d.kind == LAN_KIND_AX88179))
            printf("[ecm] %04X:%04X claimed (ASIX AX88179); setting it up\n",
                   ecm_d.vid, ecm_d.pid);
        else
            printf(
                "[ecm] %04X:%04X claimed (Realtek vendor mode); switching to CDC-ECM\n",
                ecm_d.vid, ecm_d.pid);
    }
    if ((E.state == E_FAIL))
        return;
    if ((!get_bufs()))
        return; // 借りられなければ次のフレームで
    if ((E.state == E_WAIT)) {
        if (((to_ms_since_boot(get_absolute_time()) - ecm_d.claimed_ms) <
             SETTLE_MS))
            return;
        if ((ecm_d.kind == LAN_KIND_AX88179)) {
            E.state = E_AX;
            E.ax_step = 0;
            E.ax_wait_ms = 0;
        } else
            E.state = E_DEV;
    }
    if ((E.state < E_UP)) {
        if (ecm_d.ctl_pending) {
            if (((to_ms_since_boot(get_absolute_time()) - E.ctl_ms) > CTL_MS)) {
                tuh_edpt_abort_xfer(ecm_d.daddr, 0);
                ecm_d.ctl_pending = false;
                fail("a control transfer did not return");
            }
            return;
        }
        if (E.ctl_ms) {
            E.ctl_ms = 0;
            ctl_finished();
            if (((E.state == E_FAIL) || (E.state == E_UP)))
                goto up;
        }
        ctl_issue();
        return;
    }
up:
    if ((E.state != E_UP))
        return;
    // アプリ時間の残りが少なければ次のフレームへ（2026-10-10）。lwIP の処理は 1 フレームに数百 µs かかり（PSRAM の pbuf への写しなど）、
    // 表示経路を作り直した直後にファイラーの全体の描き直しと重なると窓を越え、表示が乱れて自動の作り直しが走った
    if ((video_app_us_left() < ECM_APP_US_MIN))
        return;
    if (ecm_d.int_done) {
        note_received();
        ecm_d.int_done = false;
    }
    ax_link_poll();
    if ((E.tx_len && (!ecm_d.tx_busy))) { // 送り終えた: 次を送る
        if ((ecm_d.tx_result != XFER_RESULT_SUCCESS))
            E.tx_drops++;
        E.tx_len = 0;
        tx_try();
    }
    if (ecm_d.rx_done) {
        if ((ecm_d.kind == LAN_KIND_AX88179)) {
            if (((ecm_d.rx_result == XFER_RESULT_SUCCESS) && ecm_d.rx_len))
                ax_rx(ecm_d.rx_buf, ecm_d.rx_len);
        } else if (((ecm_d.rx_result == XFER_RESULT_SUCCESS) &&
                    (ecm_d.rx_len >= 14u))) {
            E.rx_frames++;
            netstack_input(ecm_d.rx_buf, ecm_d.rx_len);
        } else if ((ecm_d.rx_result != XFER_RESULT_SUCCESS))
            E.rx_errors++;
        ecm_d.rx_done = false;
    }
    tx_try();
    arm_rx(); // re-arm before lwIP timers so the pipe is not idle
    arm_int();
    netstack_tick();
}

void ecm_stop(void) {
    if ((!ecm_d.claimed)) {
        free_bufs();
        return;
    }
    // 制御転送の最中なら、受け場（ecm_ctl_buf）へ書き終わるのを待つ（上限つき。HCD は取り下げを実装していない）
    for (unsigned i = 0; ((i < 200u) && ecm_d.ctl_pending); (i++)) {
        usbkbd_task();
        sleep_ms(1);
    }
    for (unsigned i = 0; ((i < 50u) && ecm_d.tx_busy); (i++)) {
        usbkbd_task();
        sleep_ms(1);
    }
    // 受信と通知は取り下げない（受け場は固定の pkt / note）。rx_buf を外せば、届いたパケットは捨てられる
    ecm_d.rx_done = false;
    ecm_d.frame_len = 0;
    free_bufs();
    if (((E.state < E_UP) && (E.state != E_FAIL))) {
        E.state = E_WAIT;
        E.ctl_ms = 0;
    } // 手順の途中だった: ファイラーに戻ったら初めから
}

// 送るフレームを組む場所: 待ち行列の空き（満杯・リンクが無ければ NULL）
uint8_t *link_tx_buf(void) {
    if (((E.state != E_UP) || (E.txq_n >= ECM_TXQ)))
        return NULL;
    return ((E.txq[((E.txq_head + E.txq_n) % ECM_TXQ)] +
             tx_hdr())); // AX88179 は先頭 8 バイトを頭に取っておく
}

// 待ち行列の先頭を送ってみる（アプリ時間）。
// 【2026-10-10】TinyUSB の経路（割り込みの枠の bulk OUT）は、ほかの機器の列挙と重なると完了が EP0 に紛れ込んで列挙を壊した。
// epx で送る（その間の SETUP は usbfix が預かる）。epx を借りられない（列挙の直後・制御転送の直後 200ms・ストレージの裏読み中）なら
// 次のフレームで出し直す（0.5 秒まで。見張りの生存確認が毎秒あるので、捨てると ping の 2〜3 割が落ちた）
static void tx_try(void) {
    if ((((!E.txq_n) || ecm_d.tx_busy) || E.tx_len))
        return; // 送るものが無い・前のが終わっていない
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    uint8_t *f = E.txq[E.txq_head];
    const uint16_t len = E.txq_len[E.txq_head];
    ecm_d.tx_busy = true;
    // TinyUSB のマスターの HCD は全端点を EPX のラウンドロビンで回し、`int_ep_addr_ctrl` の
    // ハードウェア枠を使わない。sgnano の epx の近道は枠が見つからず断られるので、受信と同じ
    // TinyUSB の通常の転送で送る（2026-12-01。0.18 では完了が EP0 に紛れたが、マスターでは
    // 受信が同じ経路で動いている）。
    if (usbh_edpt_xfer(ecm_d.daddr, ecm_d.ep_out, f, len)) {
        E.tx_len = len;
        E.tx_frames++;
        E.txq_head = (uint8_t)((E.txq_head + 1u) % ECM_TXQ);
        E.txq_n--;
        E.txq_head_ms = now;
        return;
    }
    ecm_d.tx_busy = false;
    if (((now - E.txq_head_ms) >
         500u)) { // 長く送れない: 捨てる（TCP は出し直す）
        E.txq_head = (uint8_t)((E.txq_head + 1u) % ECM_TXQ);
        E.txq_n--;
        E.txq_head_ms = now;
        E.tx_drops++;
    } else
        E.tx_busy_skips++;
}

// link_tx_buf に組んだフレームを待ち行列に入れる
bool link_send(unsigned len) {
    const unsigned hdr = tx_hdr();
    if ((((E.state != E_UP) || (E.txq_n >= ECM_TXQ)) ||
         ((len + hdr) > (ECM_FRAME_MAX - 1u)))) {
        E.tx_drops++;
        return false;
    }
    const unsigned slot = (((E.txq_head + E.txq_n) % ECM_TXQ));
    uint8_t *f = E.txq[slot];
    if ((len < 60u)) {
        memset(((f + hdr) + len), 0, (60u - len));
        len = 60u;
    } // イーサネットの最短
    if (hdr) { // AX88179: 8 バイトの頭（長さ・MSS）。64 の倍数になるなら詰め物の印と 1 バイト
        uint32_t h2 = 0;
        if ((((len + hdr) % 64u) == 0))
            h2 = 0x80008000u;
        f[0] = (uint8_t)len;
        f[1] = (uint8_t)(len >> 8);
        f[2] = 0;
        f[3] = 0;
        f[4] = (uint8_t)h2;
        f[5] = (uint8_t)(h2 >> 8);
        f[6] = (uint8_t)(h2 >> 16);
        f[7] = (uint8_t)(h2 >> 24);
        len += hdr;
    }
    if (((len % 64u) == 0))
        f[(len++)] =
            0; // 64 の倍数だと終わりの短いパケットが要るので、1 バイト足す（IP の長さの外）
    E.txq_len[slot] = (uint16_t)len;
    if ((!E.txq_n))
        E.txq_head_ms = to_ms_since_boot(get_absolute_time());
    E.txq_n++;
    tx_try();
    return true;
}

bool link_up(void) {
    return ((E.state == E_UP));
}
const uint8_t *link_mac(void) {
    return E.mac;
}

// ---- LAN のタスク（2026-10-23） ----
// LAN の処理（ECM の手順・lwIP）をアプリのループから分けた M33BEATOS のタスク（優先度 5）。切り分けのため: スタック・走った回数・
// かかった時間を自分で持ち、LAN だけを止めて比べられる（-DSGNANO_LAN_TASK=0 で以前どおりアプリのタスクの中で呼ぶ）。
// **走るのはアプリ時間の中だけ**: lwIP のヒープは PSRAM で、FB を表示している間に PSRAM へ書いてよいのはアプリ時間だけなので、
// アプリのタスクがアプリ時間に起こし、終わるまで待つ（ecm_app_time_task）。その間アプリは usb_lock を手放し、LAN のタスクが取る。
// スタックも同じ理由で PSRAM（キャッシュを通らない窓）に置ける（SRAM のアリーナは PNG の解読の 64KB で余裕が 1KB しか無い）
#ifndef SGNANO_LAN_TASK
#define SGNANO_LAN_TASK 1
#endif
#define LAN_TASK_PRIO 10u // 2026-11-20 まで 5
#define LAN_STACK_BYTES 4096u
#define LAN_WAIT_US 50000 // アプリが待つ上限（ふだんは 1 フレームに数百 µs）
static mb_task_t lan_tcb;
static mb_sem_t lan_go, lan_done;
static bool lan_task_on;
static volatile bool
    lan_busy; // 起こしてから終わるまで（時間切れのあとも、終わるまで次を起こさない）
uint32_t lan_task_runs, lan_task_late, lan_task_max_us;

static void lan_task(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take((&lan_go), MB_FOREVER);
        const uint32_t t0 = time_us_32();
        usb_lock();
        ecm_app_time(true);
        usb_unlock();
        const uint32_t us = ((time_us_32() - t0));
        if ((us > lan_task_max_us))
            lan_task_max_us = us;
        lan_task_runs++;
        mb_prof_count();
        lan_busy = false;
        (void)mb_sem_give((&lan_done));
    }
}

void ecm_task_start(void) {
#if SGNANO_LAN_TASK
    if (lan_task_on)
        return;
    void *stack = pmem_alloc(LAN_STACK_BYTES, 8, VMEM_HEAP_HIGH, "lan stack");
    if ((!stack)) {
        printf(
            "[ecm] no PSRAM for the LAN task stack -- running LAN in the app task\n");
        return;
    }
    mb_sem_init((&lan_go), 0, 1);
    mb_sem_init((&lan_done), 0, 1);
    if ((mb_task_create((&lan_tcb), "lan", lan_task, NULL, stack,
                        LAN_STACK_BYTES, LAN_TASK_PRIO) != MB_OK))
        return;
    lan_task_on = true;
#endif
}

// アプリ時間にアプリのタスクから呼ぶ（以前の ecm_app_time(true) の代わり）
void ecm_app_time_task(void) {
    if ((!ecm_enabled))
        return;
    if ((!lan_task_on)) {
        ecm_app_time(true);
        return;
    }
    if (lan_busy) {
        lan_task_late++;
        return;
    } // 前のが時間切れのまま走っている: このフレームは起こさない
    (void)mb_sem_take((&lan_done),
                      0); // 時間切れのあとに来た終わりの知らせを捨てる
    const unsigned n = usb_unlock_all();
    lan_busy = true;
    (void)mb_sem_give((&lan_go));
    if ((mb_sem_take((&lan_done), LAN_WAIT_US) != MB_OK))
        lan_task_late++;
    usb_relock(n);
}

uint32_t ecm_task_stack_unused(void) {
    return ((lan_task_on ? mb_stack_unused((&lan_tcb)) : 0u));
}

bool ecm_status(char *buf, unsigned n) {
    if (((!ecm_d.claimed) && (E.state == E_NONE)))
        return false;
    if ((E.state == E_UP)) {
        char ip[48];
        netstack_describe(ip, sizeof ip);
        snprintf(
            buf, n,
            "LAN %04X:%04X %02X:%02X:%02X:%02X:%02X:%02X link %s%s, %s, rx %lu tx %lu, task %lu late %lu max %luus",
            ecm_d.vid, ecm_d.pid, E.mac[0], E.mac[1], E.mac[2], E.mac[3],
            E.mac[4], E.mac[5], (E.link ? "up" : "down"),
            ((E.speed_bps >= 1000000000u)
                 ? " 1G"
                 : ((E.speed_bps >= 100000000u) ? " 100M"
                                                : (E.speed_bps ? " 10M" : ""))),
            ip, (unsigned long)E.rx_frames, (unsigned long)E.tx_frames,
            (unsigned long)lan_task_runs, (unsigned long)lan_task_late,
            (unsigned long)lan_task_max_us);
    } else if ((E.state == E_FAIL))
        snprintf(buf, n, "LAN %04X:%04X: %s", ecm_d.vid, ecm_d.pid, E.why);
    else
        snprintf(buf, n, "LAN %04X:%04X: %s", ecm_d.vid, ecm_d.pid,
                 state_name[E.state]);
    return true;
}
