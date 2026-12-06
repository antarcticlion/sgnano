// ファイラー: ドライブの素性を見る（2026-10-09、Shift+F12。2026-10-10 に作り直した）。
//
// 【2026-10-10】ATA PASS-THROUGH に対応しない機器は、送ると固まる（USB メモリ 13FE:3600 はホストの作り直しまで、
// 光学ドライブ 1132:4511 は抜き挿しまで）。そこで**止まる心配の無い標準のコマンドで素性を集め**、ATA は対応しそうな機器にだけ送る:
//   全機器      … USB の文字列記述子（メーカー・製品・シリアル）
//   USB ストレージ … INQUIRY（標準 36 バイト）・VPD 00h / 80h（usbata.c）。ディスクで、取り外せる媒体でなく、一度も固まって
//                  いなければ ATA PASS-THROUGH で IDENTIFY DEVICE（USB-SATA 変換器の HDD・SSD）
//   光学ドライブ  … ATA は送らない。INQUIRY・GET CONFIGURATION（46h、プロファイル・シリアル・ファームの日付）・
//                  MODE SENSE(10) のページ 2Ah（読める / 書ける媒体・音声・仕組み・速度）。usbufi_scsi_in でそのまま送る
// 長さの決まり: 機器が返す長さちょうどで求める（短く終わるデータ段のあと固まる機器がある）。頭を読んで長さを知ってから読む。
// 画面とキーはフラッシュ・アプリ時間だけ。USB の完了コールバック（文字列記述子・usbata）もフラッシュなので、その間は FB を隠す。
// 受け場（USB が書く）は app_alloc（SRAM）
#include "filer/fview.h"
#include "filer/filer_int.h"
#include "input/keycode.h"
#include "input/usbata.h"
#include "input/usbmsc.h"
#include "input/usbufi.h"
#include "pico/stdlib.h"
#include "mem/appmem.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"
#include "tusb.h"

#include <stdio.h>
#include <string.h>

#define C_HEAD TATTR(15, 1)
#define C_KEY (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_VAL (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_DUMP (TATTR(7, 0) | TATTR_BG_TRANS)
#define C_OFF (TATTR(5, 0) | TATTR_BG_TRANS)
#define C_ERR (TATTR(10, 0) | TATTR_BG_TRANS)
#define C_NOTE (TATTR(14, 0) | TATTR_BG_TRANS)
#define C_GUIDE TATTR(0, 7)

#define INFO_TOP 2u
#define LAST_ROW (TEXT_ROWS - 2u) // 最後の行は案内
#define CONF_MAX                                                               \
    480u // GET CONFIGURATION を読む上限（これより長ければ切り詰めて求める。短く終わらない）
#define MODE_MAX 128u
#define STEP_MS                                                                \
    25000u // 光学ドライブの 1 段の上限（usbufi の時間切れ 20 秒と立て直しより長く）
#define STR_TRIES                                                              \
    30u // 文字列記述子: 制御転送が塞がっていたら出し直す回数（1 フレームに 1 回）

// 段
enum { P_STR, P_SCSI, P_DONE };
enum { O_INQ, O_CONF_HEAD, O_CONF, O_MODE_HEAD, O_MODE, O_END };

typedef struct {
    uint8_t id
        [512]; // IDENTIFY DEVICE（USB ストレージ）/ GET CONFIGURATION（光学ドライブ）
    usbata_info_t info; // INQUIRY・VPD（光学ドライブも inq を使う）
    uint8_t mode[MODE_MAX];
    uint8_t str_raw[64]; // 文字列記述子（UTF-16LE）
    char str[3][40];     // メーカー・製品・シリアル（ASCII）
    char why[160];       // 読めなかった理由
    char note[160];      // 光学ドライブで断られた段の理由など（読めた分は出す）
} fata_buf_t;

static struct {
    bool open, closing, dirty;
    int state; // 0 = 読んでいる、1 = 読み終えた（IDENTIFY があるかは has_id）、-1 = 読めなかった
    bool has_id; // IDENTIFY DEVICE が読めた
    unsigned variant, top;
    bool optical;
    unsigned idx;
    uint8_t daddr;
    uint16_t vid, pid;
    uint8_t phase, ostep;
    uint8_t str_i, str_tries, str_refused;
    uint8_t str_idx
        [3]; // 機器記述子の iManufacturer / iProduct / iSerialNumber（0 = 無い）
    tusb_control_request_t req;
    volatile bool str_pending, str_ok;
    uint16_t conf_n, mode_n, conf_want, mode_want;
    bool inq_ok, conf_ok, mode_ok;
    uint32_t started_ms;
    bool fb_was_visible;
    fata_buf_t *b;
    char title[80];
} A;

static void *compose;
static bool compose_psram;

static uint16_t w16(unsigned i) {
    return (uint16_t)(A.b->id[(i * 2u)] | (A.b->id[((i * 2u) + 1u)] << 8));
}
static uint32_t be32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}
static uint16_t be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

// ATA の文字列（語ごとに上下のバイトが入れ替わっている）を取り出し、前後の空白を落とす
static void ata_string(unsigned w0, unsigned words, char *out) {
    unsigned n = 0;
    for (unsigned i = 0; (i < words); (i++)) {
        const uint16_t w = w16((w0 + i));
        out[(n++)] = (char)(w >> 8);
        out[(n++)] = (char)(w & 0xFFu);
    }
    out[n] = 0;
    for (unsigned i = 0; (i < n); (i++))
        if ((((uint8_t)out[i] < 0x20u) || ((uint8_t)out[i] >= 0x7Fu)))
            out[i] = '?';
    while ((n && (out[(n - 1)] == ' ')))
        out[(--n)] = 0;
    unsigned s = 0;
    while ((out[s] == ' '))
        s++;
    if (s)
        memmove(out, (out + s), ((n - s) + 1u));
}

// 固定長の ASCII の欄（INQUIRY の vendor など）を写して、前後の空白を落とす
static void ascii_field(const uint8_t *src, unsigned n, char *out) {
    unsigned k = 0, s = 0, e = n;
    while (((s < e) && (src[s] == ' ')))
        s++;
    while (((e > s) && ((src[(e - 1u)] == ' ') || (src[(e - 1u)] == 0))))
        e--;
    for (unsigned i = s; (i < e); (i++))
        out[(k++)] =
            ((((src[i] >= 0x20u) && (src[i] < 0x7Fu)) ? (char)src[i] : '?'));
    out[k] = 0;
}

static unsigned row; // 描いている行
static void line_kv(const char *key, const char *val) {
    if ((row > LAST_ROW))
        return;
    text_puts(1, row, key, C_KEY);
    text_puts_clip(14, row, val, (TEXT_COLS - 15u), C_VAL);
    row++;
}

// ---- USB の文字列記述子（メーカー・製品・シリアル）----
static void
str_done(tuh_xfer_t *xfer) { // USB の処理の中（フラッシュ。FB は隠してある）
    A.str_ok = ((xfer->result == XFER_RESULT_SUCCESS));
    A.str_pending = false;
}

static void str_store(void) { // UTF-16LE -> ASCII（ほかの文字は ?）
    const uint8_t *r = A.b->str_raw;
    if ((A.str_i == 0)) { // 機器記述子: 文字列の番号（14〜16 バイト目）
        const bool ok = ((A.str_ok && (r[1] == TUSB_DESC_DEVICE)));
        for (unsigned i = 0; (i < 3u); (i++))
            A.str_idx[i] = ((ok ? r[(14u + i)] : 0u));
        return;
    }
    char *o = A.b->str[(A.str_i - 1u)];
    unsigned k = 0;
    if (((A.str_ok && (r[1] == TUSB_DESC_STRING)) && (r[0] >= 2u)))
        for (unsigned i = 2;
             ((((i + 1u) < r[0]) && ((i + 1u) < sizeof A.b->str_raw)) &&
              (k < (sizeof A.b->str[0] - 1u)));
             (i += 2)) {
            const uint16_t c = (uint16_t)(r[i] | (r[(i + 1u)] << 8));
            o[(k++)] = ((((c >= 0x20u) && (c < 0x7Fu)) ? (char)c : '?'));
        }
    while ((k && (o[(k - 1u)] == ' ')))
        k--;
    o[k] = 0;
}

// 1 つ出す（GET_DESCRIPTOR を自分で組む）。出せたら true（制御転送が塞がっていれば false）。
// str_i = 0 は機器記述子（文字列の番号を知る）、1〜3 はメーカー・製品・シリアルの文字列。
// 【2026-10-10】TinyUSB の tuh_descriptor_get_*_string は SDK ごと SRAM に置かれて 1 つ 364 B（3 つで約 1.1KB）食うので使わない
static bool str_send(void) {
    memset(A.b->str_raw, 0, sizeof A.b->str_raw);
    const bool dev = ((A.str_i == 0));
    A.req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_IN},
        .bRequest = TUSB_REQ_GET_DESCRIPTOR,
        .wValue = tu_htole16(
            (uint16_t)(((dev ? TUSB_DESC_DEVICE : TUSB_DESC_STRING) << 8) |
                       (dev ? 0u : A.str_idx[(A.str_i - 1u)]))),
        .wIndex = tu_htole16((dev ? 0u : 0x0409u)),
        .wLength = tu_htole16((dev ? 18u : (uint16_t)sizeof A.b->str_raw)),
    };
    tuh_xfer_t x = {.daddr = A.daddr,
                    .ep_addr = 0,
                    .setup = (&A.req),
                    .buffer = A.b->str_raw,
                    .complete_cb = str_done,
                    .user_data = 0};
    A.str_pending = true;
    const bool ok = tuh_control_xfer((&x));
    if ((!ok))
        A.str_pending = false;
    return ok;
}

// ---- 光学ドライブ: MMC の標準のコマンド ----
static bool optical_send(void) {
    uint8_t c[12] = {0};
    uint8_t *dst = A.b->id;
    uint16_t len = 0;
    switch (A.ostep) {
    case O_INQ:
        c[0] = 0x12;
        c[4] = 36;
        dst = A.b->info.inq;
        len = 36;
        break;
    case O_CONF_HEAD:
        len = 8;
        break;
    case O_CONF:
        len = A.conf_want;
        break;
    case O_MODE_HEAD:
        dst = A.b->mode;
        len = 8;
        break;
    case O_MODE:
        dst = A.b->mode;
        len = A.mode_want;
        break;
    default:
        return false;
    }
    if (((A.ostep == O_CONF_HEAD) ||
         (A.ostep ==
          O_CONF))) { // GET CONFIGURATION、RT = 0（全部の機能）、始めの機能 0
        c[0] = 0x46;
        c[7] = (uint8_t)(len >> 8);
        c[8] = (uint8_t)len;
    } else if (((A.ostep == O_MODE_HEAD) ||
                (A.ostep ==
                 O_MODE))) { // MODE SENSE(10)、DBD = 1、ページ 2Ah（いまの値）
        c[0] = 0x5A;
        c[1] = 0x08;
        c[2] = 0x2A;
        c[7] = (uint8_t)(len >> 8);
        c[8] = (uint8_t)len;
    }
    const char *why = NULL;
    if ((!usbufi_scsi_in(A.idx, c, dst, len, (&why)))) {
        snprintf(
            A.b->note, sizeof A.b->note, "could not send %s: %s",
            ((A.ostep == O_INQ)
                 ? "INQUIRY"
                 : ((A.ostep <= O_CONF) ? "GET CONFIGURATION" : "MODE SENSE")),
            (why ? why : "?"));
        return false;
    }
    A.started_ms = to_ms_since_boot(get_absolute_time());
    return true;
}

// 1 段が終わった: 結果を受け取り、次の段を決める
static void optical_next(int r, uint16_t got, bool sensed, uint8_t key,
                         uint8_t asc, uint8_t ascq) {
    const char *what =
        (((A.ostep == O_INQ) ? "INQUIRY"
                             : ((A.ostep <= O_CONF) ? "GET CONFIGURATION"
                                                    : "MODE SENSE page 2Ah")));
    if (((r < 0) && (!A.b->note[0]))) {
        if (sensed)
            snprintf(A.b->note, sizeof A.b->note,
                     "%s refused: sense key %02X asc %02X ascq %02X", what, key,
                     asc, ascq);
        else
            snprintf(A.b->note, sizeof A.b->note, "%s failed (transfer error)",
                     what);
    }
    switch (A.ostep) {
    case O_INQ:
        A.inq_ok = ((A.b->info.inq_ok = ((r > 0))));
        A.ostep = O_CONF_HEAD;
        break;
    case O_CONF_HEAD:
        if ((r > 0)) {
            const uint32_t total =
                ((be32(A.b->id) +
                  4u)); // データ長の欄は自分（4 バイト）を含まない
            A.conf_want =
                (uint16_t)((total < 8u)
                               ? 8u
                               : ((total > CONF_MAX) ? CONF_MAX : total));
            A.ostep = O_CONF;
        } else
            A.ostep = O_MODE_HEAD;
        break;
    case O_CONF:
        A.conf_ok = ((r > 0));
        A.conf_n = (((r > 0) ? got : 0));
        A.ostep = O_MODE_HEAD;
        break;
    case O_MODE_HEAD:
        if ((r > 0)) {
            const uint32_t total =
                ((be16(A.b->mode) +
                  2u)); // モードデータ長の欄は自分（2 バイト）を含まない
            A.mode_want =
                (uint16_t)((total < 8u)
                               ? 8u
                               : ((total > MODE_MAX) ? MODE_MAX : total));
            A.ostep = O_MODE;
        } else
            A.ostep = O_END;
        break;
    case O_MODE:
        A.mode_ok = ((r > 0));
        A.mode_n = (((r > 0) ? got : 0));
        A.ostep = O_END;
        break;
    default:
        A.ostep = O_END;
        break;
    }
}

// ---- 読み解き: USB ストレージ ----
static const char *dev_type_name(uint8_t t) {
    switch (t) {
    case 0x00:
        return "disk";
    case 0x05:
        return "CD/DVD";
    case 0x07:
        return "optical memory";
    case 0x0E:
        return "simplified disk";
    case 0x01:
        return "tape";
    case 0x0C:
        return "storage array";
    case 0x1F:
        return "unknown";
    default:
        return "other";
    }
}

static void draw_common(void) {
    char s[120], v[12], p[20], r[8];
    snprintf(s, sizeof s, "%04X:%04X  %s%s%s", A.vid, A.pid,
             (A.b->str[0][0] ? A.b->str[0] : "(no manufacturer string)"),
             (A.b->str[1][0] ? " / " : ""), A.b->str[1]);
    line_kv("USB", s);
    line_kv("USB serial", (A.b->str[2][0] ? A.b->str[2] : "(none)"));
    const uint8_t *q = A.b->info.inq;
    if (A.inq_ok) {
        ascii_field((q + 8), 8, v);
        ascii_field((q + 16), 16, p);
        ascii_field((q + 32), 4, r);
        static const char *const ver[] = {"no standard", "SCSI-1", "SCSI-2",
                                          "SPC",         "SPC-2",  "SPC-3",
                                          "SPC-4",       "SPC-5"};
        snprintf(s, sizeof s, "%s %s rev %s; type %02Xh (%s), %s, %s", v, p, r,
                 (q[0] & 0x1Fu), dev_type_name((q[0] & 0x1Fu)),
                 ((q[1] & 0x80u) ? "removable medium" : "fixed medium"),
                 (((q[2] & 7u) < 8u) ? ver[(q[2] & 7u)] : "?"));
        line_kv("SCSI", s);
    } else
        line_kv("SCSI", "INQUIRY could not be read");
}

static void draw_storage(void) {
    char s[120];
    const usbata_info_t *f = (&A.b->info);
    if (f->vpd_ok) {
        int n = 0;
        s[0] = 0;
        for (unsigned i = 0; ((i < f->vpd_n) && (n < ((int)sizeof s - 4)));
             (i++))
            n += snprintf((s + n), (sizeof s - (unsigned)n), "%s%02X",
                          (i ? " " : ""), f->vpd[i]);
        line_kv("VPD pages", (f->vpd_n ? s : "(none listed)"));
    } else
        line_kv("VPD pages", "(not supported)");
    line_kv("Unit serial", (f->serial[0] ? f->serial : "(none)"));
    const usbmsc_t *m = usbmsc_get(A.idx);
    if (((m && m->connected) && m->block_count)) {
        const uint64_t bytes = (((uint64_t)m->block_count * m->block_size));
        snprintf(s, sizeof s, "%lu blocks x %lu B = %llu MB",
                 (unsigned long)m->block_count, (unsigned long)m->block_size,
                 (unsigned long long)(bytes / 1000000u));
        line_kv("Capacity", s);
    }
    // 4K セクタか（2026-10-10）: USB 側（変換器が見せる形、READ CAPACITY(16)）と、ATA が読めればドライブ本体（IDENTIFY の語 106 / 117）
    {
        uint32_t lsz = 0, psz = 0;
        const char *src = "";
        if (A.has_id) {
            const uint16_t w106 = w16(106);
            lsz = ((psz = 512u));
            if (((w106 & 0xC000u) == 0x4000u)) {
                if ((w106 & 0x1000u))
                    lsz = ((((uint32_t)w16(117) | ((uint32_t)w16(118) << 16)) *
                            2u));
                psz = ((lsz << ((w106 & 0x2000u) ? (w106 & 0x0Fu) : 0u)));
            }
            src = "drive (IDENTIFY)";
        } else if (f->rc16_ok) {
            lsz = f->rc16_lbs;
            psz = ((f->rc16_lbs << f->rc16_exp));
            src = "USB (READ CAPACITY 16)";
        }
        if (lsz) {
            const char *kind =
                (((lsz >= 4096u)
                      ? "4Kn (4K native)"
                      : ((psz >= 4096u) ? "512e (4K physical, 512 B logical)"
                                        : "512n (no 4K)")));
            snprintf(s, sizeof s, "%s: logical %lu B, physical %lu B", kind,
                     (unsigned long)lsz, (unsigned long)psz);
            line_kv("4K sectors", s);
            int n = snprintf(s, sizeof s, "from the %s", src);
            if ((A.has_id && f->rc16_ok))
                snprintf((s + n), (sizeof s - (unsigned)n),
                         "; the USB side shows logical %lu / physical %lu B",
                         (unsigned long)f->rc16_lbs,
                         (unsigned long)(f->rc16_lbs << f->rc16_exp));
            line_kv("", s);
        } else {
            snprintf(
                s, sizeof s,
                "unknown (logical %lu B from READ CAPACITY(10); physical not reported)",
                ((m && m->connected) ? (unsigned long)m->block_size : 0ul));
            line_kv("4K sectors", s);
        }
    }
    switch (f->ata) {
    case USBATA_SKIP_INQUIRY:
        line_kv("ATA", "not sent: INQUIRY could not be read");
        break;
    case USBATA_SKIP_TYPE:
        line_kv("ATA", "not sent: not a disk");
        break;
    case USBATA_SKIP_REMOVABLE:
        line_kv(
            "ATA",
            "not sent: removable medium (memory sticks often hang on ATA pass-through)");
        break;
    case USBATA_SKIP_HUNG:
        line_kv(
            "ATA",
            "not sent: this device (VID:PID) hung on ATA pass-through before");
        break;
    default:
        if (A.has_id) {
            snprintf(s, sizeof s,
                     "IDENTIFY DEVICE (ECh) via ATA PASS-THROUGH(%u)%s",
                     A.variant, (usbata_has_vpd89() ? ", VPD 89h listed" : ""));
            line_kv("ATA", s);
        } else
            line_kv("ATA", "sent, but IDENTIFY DEVICE could not be read:");
        break;
    }
}

static void draw_identify(void) {
    char s[96], t[48];
    ata_string(27, 20, s);
    line_kv("Model", s);
    ata_string(10, 10, s);
    line_kv("Serial", s);
    ata_string(23, 4, s);
    line_kv("Firmware", s);
    // 容量: LBA48 に対応していれば語100〜103、無ければ語60〜61
    const bool lba48 = (((w16(83) & 0x0400u) != 0));
    uint64_t sectors =
        ((lba48 ? ((((uint64_t)w16(100) | ((uint64_t)w16(101) << 16)) |
                    ((uint64_t)w16(102) << 32)) |
                   ((uint64_t)w16(103) << 48))
                : ((uint32_t)w16(60) | ((uint32_t)w16(61) << 16))));
    // 論理セクタの大きさ（語106 の bit12 が立っていれば語117〜118 に語の数で）と、物理セクタ（2^n 論理セクタ）
    uint32_t lsz = 512u, psz = 512u;
    const uint16_t w106 = w16(106);
    if (((w106 & 0xC000u) == 0x4000u)) {
        if ((w106 & 0x1000u))
            lsz = ((((uint32_t)w16(117) | ((uint32_t)w16(118) << 16)) * 2u));
        psz = ((lsz << ((w106 & 0x2000u) ? (w106 & 0x0Fu) : 0u)));
    }
    const uint64_t bytes = ((sectors * lsz));
    snprintf(
        s, sizeof s, "%llu sectors = %llu MB (%llu GB)%s; sector %lu / %lu B",
        (unsigned long long)sectors, (unsigned long long)(bytes / 1000000u),
        (unsigned long long)(bytes / 1000000000u),
        (lba48 ? ", LBA48" : ", LBA28"), (unsigned long)lsz,
        (unsigned long)psz);
    line_kv("ATA size", s);
    // 規格: 語80 の立っている最上位ビット（4 = ATA/ATAPI-4 .. 8 = ATA8-ACS、9 = ACS-2 ..）
    const uint16_t w80 = w16(80);
    int major = -1;
    for (int b = 14; (b >= 1); (b--))
        if (((w80 != 0xFFFFu) && ((w80 >> b) & 1u))) {
            major = b;
            break;
        }
    static const char *const names[] = {"",
                                        "ATA-1",
                                        "ATA-2",
                                        "ATA-3",
                                        "ATA/ATAPI-4",
                                        "ATA/ATAPI-5",
                                        "ATA/ATAPI-6",
                                        "ATA/ATAPI-7",
                                        "ATA8-ACS",
                                        "ACS-2",
                                        "ACS-3",
                                        "ACS-4",
                                        "ACS-5",
                                        "ACS-6",
                                        "ACS-7"};
    const uint16_t w76 = w16(76), w217 = w16(217);
    const char *sata =
        ((((w76 == 0) || (w76 == 0xFFFFu))
              ? ""
              : ((w76 & 0x0008u)
                     ? ", SATA 6Gb/s"
                     : ((w76 & 0x0004u)
                            ? ", SATA 3Gb/s"
                            : ((w76 & 0x0002u) ? ", SATA 1.5Gb/s" : "")))));
    if ((w217 == 1))
        snprintf(t, sizeof t, ", non-rotating (SSD)");
    else if (((w217 >= 0x0401u) && (w217 <= 0xFFFEu)))
        snprintf(t, sizeof t, ", %u rpm", w217);
    else
        t[0] = 0;
    snprintf(s, sizeof s, "%s%s%s",
             ((major > 0) ? names[major] : "(not reported)"), sata, t);
    line_kv("Standard", s);
    const uint16_t w82 = w16(82), w85 = w16(85), w169 = w16(169), w49 = w16(49);
    snprintf(s, sizeof s, "%s%s%s%s%s%s%s", ((w49 & 0x0100u) ? "DMA " : ""),
             (lba48 ? "LBA48 " : ""),
             ((w82 & 0x0001u) ? ((w85 & 0x0001u) ? "SMART(on) " : "SMART(off) ")
                              : ""),
             ((w82 & 0x0002u) ? "security " : ""),
             ((w82 & 0x0020u) ? "write-cache " : ""),
             ((w169 & 0x0001u) ? "TRIM " : ""),
             (((w76 & 0x0100u) && (w76 != 0xFFFFu)) ? "NCQ " : ""));
    line_kv("Features", (s[0] ? s : "-"));
    // 整合性: 語255 の下位が A5 なら、512 バイトの和が 0 になる
    const uint16_t w255 = w16(255);
    if (((w255 & 0xFFu) == 0xA5u)) {
        uint8_t sum = 0;
        for (unsigned i = 0; (i < 512u); (i++))
            sum = (uint8_t)(sum + A.b->id[i]);
        snprintf(s, sizeof s, "%s (word 255 = %04X)",
                 ((sum == 0) ? "OK" : "BAD"), w255);
    } else
        snprintf(s, sizeof s, "not provided (word 255 = %04X)", w255);
    line_kv("Checksum", s);
}

// ---- 読み解き: 光学ドライブ ----
static const char *profile_name(uint16_t p) {
    switch (p) {
    case 0x0002:
        return "removable disk";
    case 0x0008:
        return "CD-ROM";
    case 0x0009:
        return "CD-R";
    case 0x000A:
        return "CD-RW";
    case 0x0010:
        return "DVD-ROM";
    case 0x0011:
        return "DVD-R";
    case 0x0012:
        return "DVD-RAM";
    case 0x0013:
    case 0x0014:
        return "DVD-RW";
    case 0x0015:
    case 0x0016:
        return "DVD-R DL";
    case 0x001A:
        return "DVD+RW";
    case 0x001B:
        return "DVD+R";
    case 0x002A:
        return "DVD+RW DL";
    case 0x002B:
        return "DVD+R DL";
    case 0x0040:
        return "BD-ROM";
    case 0x0041:
    case 0x0042:
        return "BD-R";
    case 0x0043:
        return "BD-RE";
    case 0x0050:
        return "HD DVD-ROM";
    case 0x0051:
        return "HD DVD-R";
    case 0x0052:
        return "HD DVD-RAM";
    default:
        return NULL;
    }
}

// GET CONFIGURATION の機能の記述子を探す（見つからなければ NULL。*len にデータの長さ）
static const uint8_t *find_feature(uint16_t code, unsigned *len) {
    for (unsigned o = 8; ((o + 4u) <= A.conf_n);) {
        const uint8_t *d = ((A.b->id + o));
        const unsigned n = d[3];
        if ((be16(d) == code)) {
            *len = (((((o + 4u) + n) <= A.conf_n) ? n : ((A.conf_n - o) - 4u)));
            return ((d + 4));
        }
        o += ((4u + n));
    }
    return NULL;
}

static void draw_optical(void) {
    char s[120];
    unsigned n;
    if (A.conf_ok) {
        const uint8_t *d =
            find_feature(0x0000, (&n)); // プロファイルの一覧（4 バイトずつ）
        int k = 0;
        s[0] = 0;
        const char *last = NULL;
        for (unsigned i = 0;
             ((d && ((i + 4u) <= n)) && (k < ((int)sizeof s - 12))); (i += 4)) {
            const char *nm = profile_name(be16((d + i)));
            if (((!nm) || (nm == last)))
                continue; // 同じ名前（DVD-RW の 2 つの形など、並んでいる）は 1 つに。表の文字列なので番地で比べる
            k += snprintf((s + k), (sizeof s - (unsigned)k), "%s%s",
                          (k ? " " : ""), nm);
            last = nm;
        }
        line_kv("Profiles", (s[0] ? s : "(none)"));
        const uint16_t cur = be16((A.b->id + 6));
        const char *cn = profile_name(cur);
        if ((cur == 0))
            line_kv("Disc", "no disc (or not recognised)");
        else {
            snprintf(s, sizeof s, "%s (profile %04Xh)", (cn ? cn : "?"), cur);
            line_kv("Disc", s);
        }
        d = find_feature(0x0108, (&n)); // シリアル番号
        if (d) {
            char t[48];
            ascii_field(d, ((n < (sizeof t - 1u)) ? n : (sizeof t - 1u)), t);
            line_kv("Serial", (t[0] ? t : "(empty)"));
        }
        d = find_feature(0x010C,
                         (&n)); // ファームウェアの日付（YYYYMMDDHHMISS）
        if ((d && (n >= 12u))) {
            snprintf(s, sizeof s, "%.4s-%.2s-%.2s %.2s:%.2s", (const char *)d,
                     ((const char *)d + 4), ((const char *)d + 6),
                     ((const char *)d + 8), ((const char *)d + 10));
            line_kv("FW date", s);
        }
    }
    if ((A.mode_ok && (A.mode_n >= 8u))) {
        const unsigned bdl = be16((A.b->mode + 6));
        const uint8_t *p = (((A.b->mode + 8) + bdl));
        if (((((8u + bdl) + 16u) <= A.mode_n) && ((p[0] & 0x3Fu) == 0x2Au))) {
            snprintf(s, sizeof s, "%s%s%s%s%s%s", "CD-ROM ",
                     ((p[2] & 0x01u) ? "CD-R " : ""),
                     ((p[2] & 0x02u) ? "CD-RW " : ""),
                     ((p[2] & 0x08u) ? "DVD-ROM " : ""),
                     ((p[2] & 0x10u) ? "DVD-R " : ""),
                     ((p[2] & 0x20u) ? "DVD-RAM" : ""));
            line_kv("Reads", s);
            snprintf(s, sizeof s, "%s%s%s%s%s", ((p[3] & 0x01u) ? "CD-R " : ""),
                     ((p[3] & 0x02u) ? "CD-RW " : ""),
                     ((p[3] & 0x10u) ? "DVD-R " : ""),
                     ((p[3] & 0x20u) ? "DVD-RAM " : ""),
                     ((p[3] & 0x04u) ? "(test write)" : ""));
            line_kv("Writes", (s[0] ? s : "-"));
            snprintf(s, sizeof s, "%s%s%s%s",
                     ((p[4] & 0x01u) ? "analog play, " : ""),
                     ((p[5] & 0x01u) ? "CD-DA read" : "no CD-DA read"),
                     ((p[5] & 0x02u) ? " (accurate stream)" : ""),
                     ((p[4] & 0x40u) ? ", multi-session" : ""));
            line_kv("Audio", s);
            static const char *const load[8] = {
                "caddy", "tray", "pop-up", "?", "changer", "changer (magazine)",
                "?",     "?"};
            snprintf(s, sizeof s, "%s%s%s", load[(p[6] >> 5)],
                     ((p[6] & 0x08u) ? ", eject" : ""),
                     ((p[6] & 0x01u) ? ", lock" : ""));
            line_kv("Mechanism", s);
            const unsigned maxr = be16((p + 8)), buf = be16((p + 12));
            if ((maxr || buf)) {
                snprintf(s, sizeof s, "max read %u KB/s (CD %ux), buffer %u KB",
                         maxr, (maxr / 176u), buf);
                line_kv("Speed", s);
            }
        }
    }
    if ((A.b->note[0] && (row <= LAST_ROW))) {
        text_puts_clip(1, (row++), A.b->note, (TEXT_COLS - 2u), C_NOTE);
    }
}

// ---- ダンプ（読めた生のデータ）----
static const uint8_t *dump_data(unsigned *len, const char **what) {
    if (A.optical) {
        *len = A.conf_n;
        *what = "GET CONFIGURATION";
        return A.b->id;
    }
    if (A.has_id) {
        *len = 512;
        *what = "IDENTIFY DEVICE";
        return A.b->id;
    }
    *len = ((A.inq_ok ? 36u : 0u));
    *what = "INQUIRY";
    return A.b->info.inq;
}

static unsigned dump_top; // ダンプの最初の行（描いたときに決まる）
static unsigned dump_rows(void) {
    return (((dump_top <= LAST_ROW) ? ((LAST_ROW + 1u) - dump_top) : 0u));
}

static void draw_dump(void) {
    unsigned len;
    const char *what;
    const uint8_t *d = dump_data((&len), (&what));
    if (((!len) || ((row + 1u) > LAST_ROW))) {
        dump_top = ((LAST_ROW + 1u));
        return;
    }
    row++;
    char s[96];
    snprintf(s, sizeof s,
             "%-18s +0 +1 +2 +3 +4 +5 +6 +7 +8 +9 +A +B +C +D +E +F  ASCII",
             what);
    text_puts_clip(1, (row++), s, (TEXT_COLS - 2u), C_OFF);
    dump_top = row;
    const unsigned lines = (((len + 15u) / 16u));
    for (unsigned k = 0; ((k < dump_rows()) && ((A.top + k) < lines)); (k++)) {
        const unsigned off = (((A.top + k) * 16u));
        int n = (((A.has_id && (!A.optical))
                      ? snprintf(s, sizeof s, "  %03X  w%-3u      ", off,
                                 (off / 2u)) // IDENTIFY は語の番号も
                      : snprintf(s, sizeof s, "  %03X              ", off)));
        for (unsigned i = 0; (i < 16u); (i++))
            n += ((((off + i) < len)
                       ? snprintf((s + n), (sizeof s - (unsigned)n), "%02X ",
                                  d[(off + i)])
                       : snprintf((s + n), (sizeof s - (unsigned)n), "   ")));
        s[(n++)] = ' ';
        for (unsigned i = 0; ((i < 16u) && ((off + i) < len)); (i++)) {
            const uint8_t c = d[(off + i)];
            s[(n++)] = ((((c >= 0x20u) && (c < 0x7Fu)) ? (char)c : '.'));
        }
        s[n] = 0;
        text_puts(0, (dump_top + k), s, C_DUMP);
    }
}

static void draw(void) {
    if ((!compose)) {
        compose = app_alloc_psram(
            TEXT_COMPOSE_BYTES, 4,
            "ata compose"); // 2026-11-03: PSRAM を先に（SRAM を残す）
        compose_psram = ((compose != NULL));
        if ((!compose))
            compose = app_alloc(TEXT_COMPOSE_BYTES, 4, "ata compose");
    }
    if (compose)
        text_compose_begin(compose);
    text_clear(TATTR_CLEAR);
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, 0, ' ', C_HEAD);
    text_puts_clip(0, 0, A.title, TEXT_COLS, C_HEAD);
    row = INFO_TOP;
    if ((A.state == 0))
        text_puts(1, INFO_TOP,
                  ((A.phase == P_STR) ? "reading the USB strings ..."
                                      : "asking the drive (INQUIRY ...)"),
                  C_VAL);
    else {
        draw_common();
        if (A.optical)
            draw_optical();
        else {
            draw_storage();
            if (A.has_id)
                draw_identify();
            else if (((A.state < 0) && (row <= LAST_ROW)))
                text_puts_clip(1, (row++), A.b->why, (TEXT_COLS - 2u), C_ERR);
        }
        draw_dump();
    }
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, (TEXT_ROWS - 1u), ' ', C_GUIDE);
    text_puts(1, (TEXT_ROWS - 1u),
              "Up Down PgUp PgDn Home End  scroll the dump      q ESC  back",
              C_GUIDE);
    if (compose)
        text_compose_end();
}

// 読み終えたら、ログにも出す（画面を見られないときのため。fio_log は開始後に出す）
static void log_result(void) {
    char m[192];
    snprintf(m, sizeof m,
             "[filer] device %04X:%04X \"%s\" \"%s\" serial \"%s\"", A.vid,
             A.pid, A.b->str[0], A.b->str[1], A.b->str[2]);
    fio_log(m);
    if (A.inq_ok) {
        char v[12], p[20], r[8];
        const uint8_t *q = A.b->info.inq;
        ascii_field((q + 8), 8, v);
        ascii_field((q + 16), 16, p);
        ascii_field((q + 32), 4, r);
        snprintf(
            m, sizeof m,
            "[filer]  INQUIRY \"%s\" \"%s\" \"%s\" type %02X rmb %u version %u",
            v, p, r, (q[0] & 0x1Fu), (q[1] >> 7), q[2]);
        fio_log(m);
    }
    if (A.optical) {
        snprintf(
            m, sizeof m,
            "[filer]  GET CONFIGURATION %u bytes, current profile %04X, MODE SENSE 2Ah %u bytes%s%.100s",
            A.conf_n, (A.conf_ok ? be16((A.b->id + 6)) : 0u), A.mode_n,
            (A.b->note[0] ? "; " : ""), A.b->note);
        fio_log(m);
    } else {
        const usbata_info_t *f = (&A.b->info);
        snprintf(m, sizeof m,
                 "[filer]  VPD %s (%u pages), serial \"%s\", ATA %s",
                 (f->vpd_ok ? "ok" : "none"), f->vpd_n, f->serial,
                 ((f->ata == USBATA_SENT)
                      ? (A.has_id ? "IDENTIFY read" : "sent, failed")
                      : ((f->ata == USBATA_SKIP_REMOVABLE)
                             ? "not sent (removable)"
                             : ((f->ata == USBATA_SKIP_TYPE)
                                    ? "not sent (not a disk)"
                                    : ((f->ata == USBATA_SKIP_HUNG)
                                           ? "not sent (hung before)"
                                           : "not sent (no INQUIRY)")))));
        fio_log(m);
        if ((A.state < 0)) {
            snprintf(m, sizeof m, "[filer]  %s", A.b->why);
            fio_log(m);
        }
        { // 4K セクタか（USB 側と、IDENTIFY が読めればドライブ本体）
            uint32_t lsz = 0, psz = 0;
            if (A.has_id) {
                const uint16_t w106 = w16(106);
                lsz = ((psz = 512u));
                if (((w106 & 0xC000u) == 0x4000u)) {
                    if ((w106 & 0x1000u))
                        lsz = ((
                            ((uint32_t)w16(117) | ((uint32_t)w16(118) << 16)) *
                            2u));
                    psz = ((lsz << ((w106 & 0x2000u) ? (w106 & 0x0Fu) : 0u)));
                }
            }
            snprintf(
                m, sizeof m,
                "[filer]  sectors: USB %s logical %lu physical %lu; drive logical %lu physical %lu",
                (f->rc16_ok ? "(RC16)" : "(none)"), (unsigned long)f->rc16_lbs,
                (unsigned long)(f->rc16_lbs << f->rc16_exp), (unsigned long)lsz,
                (unsigned long)psz);
            fio_log(m);
        }
        if (A.has_id) {
            char model[48], serial[24], fw[12];
            ata_string(27, 20, model);
            ata_string(10, 10, serial);
            ata_string(23, 4, fw);
            snprintf(
                m, sizeof m,
                "[filer]  IDENTIFY (PT%u): model \"%s\" serial \"%s\" fw \"%s\"",
                A.variant, model, serial, fw);
            fio_log(m);
        }
    }
    unsigned len;
    const char *what;
    const uint8_t *d = dump_data((&len), (&what));
    for (unsigned l = 0; ((l * 16u) < len); (l++)) {
        int n = snprintf(m, sizeof m, "[filer]  %03X:", (l * 16u));
        for (unsigned i = 0; ((i < 16u) && (((l * 16u) + i) < len)); (i++))
            n += snprintf((m + n), (sizeof m - (unsigned)n), " %02X",
                          d[((l * 16u) + i)]);
        fio_log(m);
    }
}

bool fata_open(bool optical, unsigned idx, const char *title,
               const char **why) {
    if (A.open) {
        *why = "already open";
        return false;
    }
    if (optical) {
        usbufi_drive_t d;
        if ((!usbufi_drive(idx, (&d)))) {
            *why = "no such drive";
            return false;
        }
        A.daddr = d.daddr;
        A.vid = d.vid;
        A.pid = d.pid;
    } else {
        const usbmsc_t *m = usbmsc_get(idx);
        if (((!m) || (!m->connected))) {
            *why = "no such drive";
            return false;
        }
        if (usbata_busy()) {
            *why = "busy";
            return false;
        }
        A.daddr = m->daddr;
        A.vid = m->vid;
        A.pid = m->pid;
    }
    A.b = app_alloc(sizeof *A.b, 4, "drive info");
    if ((!A.b)) {
        *why = "no memory";
        return false;
    }
    memset(A.b, 0, sizeof *A.b);
    // USB の完了コールバック（文字列記述子・usbata.c）がフラッシュでアプリ時間の外に走るので、その間は FB を隠す
    // （ファイルの新規作成と同じ。2026-10-09、SRAM が足りずテスト用アプリのローレゾ面が開けなくなったので usbata をフラッシュへ移した）
    A.fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(false);
    A.optical = optical;
    A.idx = idx;
    A.variant = 16;
    A.phase = P_STR;
    A.str_i = 0;
    A.str_tries = 0;
    A.str_refused = 0;
    A.str_pending = false;
    A.str_idx[0] = ((A.str_idx[1] = ((A.str_idx[2] = 0))));
    A.ostep = O_INQ;
    A.conf_n = ((A.mode_n = 0));
    A.inq_ok = ((A.conf_ok = ((A.mode_ok = ((A.has_id = false))))));
    A.started_ms = to_ms_since_boot(get_absolute_time());
    snprintf(A.title, sizeof A.title, " Drive info  %s", title);
    A.open = true;
    A.closing = false;
    A.state = 0;
    A.top = 0;
    A.dirty = true;
    fio_log("[filer] drive info: reading");
    return true;
}

bool fata_active(void) {
    return A.open;
}

bool fata_key(int key) {
    if (((!A.open) || A.closing))
        return false;
    unsigned len;
    const char *what;
    dump_data((&len), (&what));
    const unsigned lines = (((len + 15u) / 16u)), rows = dump_rows();
    const unsigned max_top = (((lines > rows) ? (lines - rows) : 0u));
    const unsigned old = A.top;
    switch (key) {
    case 'q':
    case 'Q':
    case KEY_ESC:
        A.closing = true;
        return true;
    case KEY_DOWN:
    case 'j':
        if ((A.top < max_top))
            A.top++;
        break;
    case KEY_UP:
    case 'k':
        if (A.top)
            A.top--;
        break;
    case KEY_PGDN:
    case ' ':
        A.top = ((((A.top + rows) < max_top) ? (A.top + rows) : max_top));
        break;
    case KEY_PGUP:
    case 'b':
        A.top = (((A.top > rows) ? (A.top - rows) : 0u));
        break;
    case KEY_HOME:
    case 'g':
        A.top = 0;
        break;
    case KEY_END:
    case 'G':
        A.top = max_top;
        break;
    default:
        return false;
    }
    if (((A.top != old) && (A.state != 0)))
        A.dirty = true;
    return true;
}

// 読み終えた（1 回だけ）
static void finished(int state) {
    A.state = state;
    A.phase = P_DONE;
    A.dirty = true;
    log_result();
    if (A.fb_was_visible)
        vga_set_fb_visible(true); // 終わった: FB を戻す
}

// 段を進める（アプリ時間）
static void step(void) {
    if ((A.phase == P_STR)) {
        if (A.str_pending) { // 返らないまま機器が外れた: 先へ（コールバックは来ない）
            if ((!tuh_mounted(A.daddr))) {
                A.str_pending = false;
                A.str_ok = false;
            } else
                return;
        } else if (A.str_tries) { // 1 つ返った（または出せなかった）
            str_store();
            A.str_i++;
            A.str_tries = 0;
        }
        while ((((A.str_i >= 1u) && (A.str_i <= 3u)) &&
                (!A.str_idx[(A.str_i - 1u)])))
            A.str_i++; // 無い文字列は飛ばす
        if ((A.str_i <= 3u)) {
            if (str_send()) {
                A.str_tries = 1;
                A.str_refused = 0;
                return;
            }
            // 出せなかった: 制御転送が塞がっている（次のフレームで出し直す。上限を超えたら諦めて次へ）
            if (((++A.str_refused) < STR_TRIES))
                return;
            A.str_refused = 0;
            A.str_ok = false;
            A.str_tries = 1; // 無いものとして次へ
            return;
        }
        A.phase = P_SCSI;
        if (A.optical) {
            if ((!optical_send()))
                A.ostep = O_END;
        } else {
            const char *why = NULL;
            if ((!usbata_identify(A.idx, A.b->id, (&A.b->info), (&why)))) {
                snprintf(A.b->why, sizeof A.b->why, "%s",
                         (why ? why : "could not start"));
                finished(-1);
            }
        }
        return;
    }
    if ((A.phase != P_SCSI))
        return;
    if (A.optical) {
        if ((A.ostep < O_END)) {
            bool sensed;
            uint8_t key, asc, ascq;
            uint16_t got;
            int r =
                usbufi_scsi_poll((&sensed), (&key), (&asc), (&ascq), (&got));
            usbufi_drive_t d;
            if (((!r) && (!usbufi_drive(A.idx, (&d))))) {
                snprintf(A.b->note, sizeof A.b->note, "the drive went away");
                A.ostep = O_END;
            } else if (((!r) && ((to_ms_since_boot(get_absolute_time()) -
                                  A.started_ms) > STEP_MS))) {
                snprintf(A.b->note, sizeof A.b->note, "no answer in 25 s");
                A.ostep = O_END;
            } else if ((!r))
                return;
            else {
                optical_next(r, got, sensed, key, asc, ascq);
                if (((A.ostep < O_END) && (!optical_send())))
                    A.ostep = O_END;
            }
        }
        if ((A.ostep >= O_END))
            finished(((A.inq_ok || A.conf_ok) ? 1 : -1));
        return;
    }
    const int r = usbata_poll(A.b->why, sizeof A.b->why, (&A.variant));
    A.inq_ok = A.b->info.inq_ok;
    if ((r == 1)) {
        A.has_id = true;
        finished(1);
    } else if ((r == 2))
        finished(1);
    else if ((r < 0))
        finished(-1);
}

bool fata_app_time(void) {
    if ((!A.open))
        return false;
    if (A.closing) {
        // USB がまだ受け場へ書くかもしれない: 終わるまで待つ（光学ドライブは段の上限、文字列は機器が外れるまで）
        if ((((A.phase == P_STR) && A.str_pending) && tuh_mounted(A.daddr)))
            return true;
        if ((((A.phase == P_SCSI) && A.optical) && (A.ostep < O_END))) {
            bool s;
            uint8_t k, a, q;
            uint16_t g;
            usbufi_drive_t d;
            if ((((!usbufi_scsi_poll((&s), (&k), (&a), (&q), (&g))) &&
                  usbufi_drive(A.idx, (&d))) &&
                 ((to_ms_since_boot(get_absolute_time()) - A.started_ms) <=
                  STEP_MS)))
                return true;
        }
        if ((((A.phase == P_SCSI) && (!A.optical)) && usbata_busy())) {
            usbata_poll(A.b->why, sizeof A.b->why, (&A.variant));
            return true;
        }
        if (((A.phase != P_DONE) && A.fb_was_visible))
            vga_set_fb_visible(true);
        if (A.b) {
            app_free(A.b);
            A.b = NULL;
        }
        if (compose) {
            text_compose_drop(compose);
            if (compose_psram)
                app_free_psram(compose);
            else
                app_free(compose);
            compose = NULL;
            compose_psram = false;
        }
        A.open = false;
        fio_log("[filer] drive info: closed");
        return false;
    }
    if ((A.state == 0)) {
        const uint8_t ph = A.phase;
        step();
        if ((A.phase != ph))
            A.dirty = true;
    }
    if ((A.dirty && (video_app_us_left() >= 1000u))) {
        A.dirty = false;
        draw();
    }
    return true;
}
