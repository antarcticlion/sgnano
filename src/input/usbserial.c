// USB の大容量記憶の機器のシリアル番号（2026-11-16、ドライブ文字の固定のため。usbserial.h）。
// 読み方は filer/fata.c と同じ（GET_DESCRIPTOR を自分で組む。TinyUSB の tuh_descriptor_get_*_string は SRAM を食うので使わない）。
// コードはフラッシュでアプリ時間だけ。USB の完了の受け口（done）と受け場は SRAM（FB を出したまま USB のタスクから呼ばれる）
#include "input/usbserial.h"
#include "input/usbmsc.h"
#include "input/usbufi.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include <stdio.h>
#include <string.h>

#define ENT_MAX 8u
#define SER_MAX 40u
#define WAIT_MS                                                                \
    3000u // つながってから待つ（列挙の制御転送と重ねない。usbufi の enum_guard と同じ）
#define TRIES 3u
enum { S_NEW, S_DEV, S_STR, S_DONE };

typedef struct {
    bool used;
    uint8_t daddr, state, sidx, tries;
    uint16_t vid, pid;
    uint32_t seen_ms;
    char serial[SER_MAX];
} ent_t;
static ent_t E[ENT_MAX];

// USB が書く（SRAM）
static uint8_t raw[128];
static tusb_control_request_t req;
static volatile bool pending, ok_flag;
static int busy = -1; // 転送を出している項目

static void __not_in_flash_func(done)(tuh_xfer_t *x) {
    ok_flag = ((x->result == XFER_RESULT_SUCCESS));
    pending = false;
}

static bool send(ent_t *e, bool dev) {
    memset(raw, 0, sizeof raw);
    req = (tusb_control_request_t){
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE,
                              .type = TUSB_REQ_TYPE_STANDARD,
                              .direction = TUSB_DIR_IN},
        .bRequest = TUSB_REQ_GET_DESCRIPTOR,
        .wValue = tu_htole16(
            (uint16_t)(((dev ? TUSB_DESC_DEVICE : TUSB_DESC_STRING) << 8) |
                       (dev ? 0u : e->sidx))),
        .wIndex = tu_htole16((dev ? 0u : 0x0409u)),
        .wLength = tu_htole16((dev ? 18u : (uint16_t)sizeof raw)),
    };
    tuh_xfer_t x = {.daddr = e->daddr,
                    .ep_addr = 0,
                    .setup = (&req),
                    .buffer = raw,
                    .complete_cb = done,
                    .user_data = 0};
    pending = true;
    if ((!tuh_control_xfer((&x)))) {
        pending = false;
        return false;
    }
    return true;
}

static void store(ent_t *e) { // UTF-16LE -> ASCII（ほかの文字は ?、空白は _）
    unsigned k = 0;
    if (((raw[1] == TUSB_DESC_STRING) && (raw[0] >= 2u)))
        for (unsigned i = 2;
             ((((i + 1u) < raw[0]) && ((i + 1u) < sizeof raw)) &&
              (k < (SER_MAX - 1u)));
             (i += 2)) {
            const uint16_t c = (uint16_t)(raw[i] | (raw[(i + 1u)] << 8));
            e->serial[(k++)] =
                (((c == ' ') ? '_'
                             : (((c > 0x20u) && (c < 0x7Fu)) ? (char)c : '?')));
        }
    while ((k && (e->serial[(k - 1u)] == '_')))
        k--;
    e->serial[k] = 0;
}

static void see(uint8_t daddr, uint16_t vid, uint16_t pid, uint32_t now) {
    ent_t *f = NULL;
    for (unsigned i = 0; (i < ENT_MAX); (i++)) {
        if ((E[i].used && (E[i].daddr == daddr))) {
            if (((E[i].vid == vid) && (E[i].pid == pid)))
                return;
            f = (&E[i]);
            break; // 同じ番地に別の機器: 読み直す
        }
        if (((!E[i].used) && (!f)))
            f = (&E[i]);
    }
    if ((!f))
        return;
    memset(f, 0, sizeof *f);
    f->used = true;
    f->daddr = daddr;
    f->vid = vid;
    f->pid = pid;
    f->seen_ms = now;
    f->state = S_NEW;
}

void usbserial_poll(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
        const usbmsc_t *m = usbmsc_get(i);
        if (((m && m->connected) && m->daddr))
            see(m->daddr, m->vid, m->pid, now);
    }
    for (unsigned i = 0; (i < 2u); (i++)) {
        usbufi_drive_t u;
        if ((usbufi_drive(i, (&u)) && u.daddr))
            see(u.daddr, u.vid, u.pid, now);
    }
    for (unsigned i = 0; (i < ENT_MAX); (i++)) { // 外れた機器を忘れる
        if (((!E[i].used) || tuh_mounted(E[i].daddr)))
            continue;
        if ((busy == (int)i)) {
            if (pending)
                continue;
            busy = -1;
        } // 返るのを待ってから
        E[i].used = false;
    }
    if ((busy >= 0)) {
        ent_t *e = (&E[busy]);
        if (pending)
            return;
        busy = -1;
        if ((e->state == S_DEV)) {
            if ((ok_flag && (raw[1] == TUSB_DESC_DEVICE))) {
                e->sidx = raw[16];
                e->tries = 0;
                e->state = ((e->sidx ? S_STR : S_DONE));
            } else if (((++e->tries) >= TRIES))
                e->state = S_DONE;
        } else if ((e->state == S_STR)) {
            if (ok_flag) {
                store(e);
                e->state = S_DONE;
                printf("[usbserial] %04X:%04X addr %u serial \"%s\"\n", e->vid,
                       e->pid, e->daddr, e->serial);
            } else if (((++e->tries) >= TRIES))
                e->state = S_DONE;
        }
        return; // 1 フレームに 1 つ
    }
    for (unsigned i = 0; (i < ENT_MAX); (i++)) {
        ent_t *e = (&E[i]);
        if ((((!e->used) || (e->state == S_DONE)) ||
             ((now - e->seen_ms) < WAIT_MS)))
            continue;
        if ((e->state == S_NEW))
            e->state = S_DEV;
        if (send(e, (e->state == S_DEV))) {
            busy = (int)i;
            return;
        }
        if (((++e->tries) >= (TRIES * 20u)))
            e->state =
                S_DONE; // ずっと塞がっている: 諦める（シリアル無しとして扱う）
        return;
    }
}

const char *usbserial_get(uint8_t daddr, uint16_t vid, uint16_t pid) {
    for (unsigned i = 0; (i < ENT_MAX); (i++))
        if ((((E[i].used && (E[i].daddr == daddr)) && (E[i].vid == vid)) &&
             (E[i].pid == pid)))
            return (((E[i].state == S_DONE) ? E[i].serial : NULL));
    return NULL;
}
