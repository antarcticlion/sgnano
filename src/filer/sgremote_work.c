// UART の遠隔コマンドの実行（input/sgremote.c が組み立てた 1 行を処理する）。
// ファイラーのアプリ時間から呼ばれ、rbfs を使うコマンド（LIST/STAT/DEL/REN/MKDIR など）は
// sgremote.c が FB を隠してから実行する。コマンドの一覧と戻りの形は
// docs/notes/system.md の「遠隔コマンド」の節、試し方は scripts/console.sh。
#include "../audio/music/music.h"
#include "input/sgremote.h"
#include "midi/midi_usb_host.h"
#include "input/keycode.h"
#include "input/usbfix.h"
#include "input/usbmsc.h"
#include "input/msc512.h"
#include "input/usbata.h"
#include "input/usbkbd.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "filer/filer.h"
#include "storage/sysdisk.h"
#include "storage/vimg.h"
#include "app/app.h"
#include "board/board.h"
#include "mod/sgmod.h"

#if SGNANO_RUBY
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "ruby/rbrun.h"
#include "filer/fzm.h"
#include "filer/fsplit.h"
#include "filer/fcopy.h"
#include "filer/fview.h"
#include "sgx/sgx.h"
#include "fs/fsvol.h"
#include "input/usbfat.h"
#include "net/netif.h"
#include "net/ecm.h"
#include "python/pyrun.h"
#include "mem/vmem.h"
#include "mem/appmem.h"
#include "video/screen.h"
#include "video/text.h"
#include "video/lowres.h"
#include "video/bitmap8.h"
#include "audio/audio.h"
#include "audio/sndmgr.h"
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/structs/sio.h"
#include "video/screen.h"
#include "mod/dynload.h" // DYN（2026-11-28）
#include "video/lowres.h" // LRCHECK（2026-12-18）
#include "video/vga.h"

static char line[640];
// パスの受け場は静的に（2026-10-23）。遠隔コマンドはアプリのタスクのスタック（4KB）の上で走り、待つ間の app_yield がその上で
// ループを 1 周回すので、関数ごとに 260 バイトの受け場を重ねると、NTFS の REN でスタックがあふれた（STKOF -> ウォッチドッグ）。
// コマンドは 1 度に 1 つしか走らないので共有してよい
static char abs[260], abs2[260], src[260], cwd[256];

static void send_line(const char *s) {
    printf("%s\n", s);
}

static void send_err(int code, const char *msg) {
    snprintf(line, sizeof line, "@SG\tERR\t%d\t%s", code,
             (msg ? msg : "error"));
    send_line(line);
}

static unsigned esc(char *out, unsigned cap, const char *s, unsigned len) {
    static const char hex[] = "0123456789ABCDEF";
    unsigned k = 0;
    for (unsigned i = 0; ((i < len) && ((k + 5u) < cap)); (i++)) {
        const unsigned char c = (unsigned char)s[i];
        if ((c == '\\')) {
            out[(k++)] = '\\';
            out[(k++)] = '\\';
        } else if ((c == '\t')) {
            out[(k++)] = '\\';
            out[(k++)] = 't';
        } else if ((c == '\n')) {
            out[(k++)] = '\\';
            out[(k++)] = 'n';
        } else if ((c == '\r')) {
            out[(k++)] = '\\';
            out[(k++)] = 'r';
        } else if (((c < 0x20) || (c == 0x7Fu))) {
            out[(k++)] = '\\';
            out[(k++)] = 'x';
            out[(k++)] = hex[(c >> 4)];
            out[(k++)] = hex[(c & 15u)];
        } else
            out[(k++)] = (char)c;
    }
    out[k] = 0;
    return k;
}

static void send_field(const char *prefix, const char *s, unsigned len) {
    const unsigned p = (unsigned)snprintf(line, sizeof line, "%s", prefix);
    if ((p < sizeof line))
        esc((line + p), ((unsigned)sizeof line - p), s, len);
    send_line(line);
}

static const char *skip_ws(const char *p) {
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    return p;
}

static bool is_cmd(const char *p, const char *name) {
    p = skip_ws(p);
    while ((*name)) {
        char a = (*(p++));
        if (((a >= 'a') && (a <= 'z')))
            a = (char)(a - 32);
        if ((a != (*(name++))))
            return false;
    }
    return (((((*p) == 0) || ((*p) == ' ')) || ((*p) == '\t')));
}

static const char *cmd_arg(const char *p) {
    while ((((*p) && ((*p) != ' ')) && ((*p) != '\t')))
        p++;
    return skip_ws(p);
}

static void cmd_cwd(const char *arg) {
    (void)arg;
    filer_cwd(cwd, sizeof cwd);
    send_field("@SG\tCWD\t", cwd, (unsigned)strlen(cwd));
}

// USBSYNC <ドライブ文字>: SYNCHRONIZE CACHE(10) を 1 回出して、終わるまでの時間を測る（2026-11-08、切り分け用）
static volatile bool usbsync_done, usbsync_ok;
static bool usbsync_cb(uint8_t daddr, tuh_msc_complete_data_t const *cbd) {
    (void)daddr;
    usbsync_ok = ((cbd->csw->status == 0));
    usbsync_done = true;
    return true;
}
static void cmd_usbsync(const char *arg) {
    filer_drive_t d;
    if ((((!arg[0]) || (!filer_drive_lookup(arg[0], (&d)))) ||
         (d.msc >= USBMSC_MAX))) {
        send_err(2, "no such drive");
        return;
    }
    const usbmsc_t *m = usbmsc_get(d.msc);
    if (((!m) || (!m->connected))) {
        send_err(3, "not connected");
        return;
    }
    usbsync_done = false;
    usbsync_ok = false;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    if ((!msc512_sync(m->daddr, m->lun, usbsync_cb, 0))) {
        send_err(4, "busy");
        return;
    }
    while (((!usbsync_done) &&
            ((to_ms_since_boot(get_absolute_time()) - t0) < 35000u)))
        app_yield();
    const uint32_t ms = ((to_ms_since_boot(get_absolute_time()) - t0));
    if ((!usbsync_done)) {
        usbata_bot_reset(m->daddr);
        send_err(5, "timeout");
        return;
    }
    if ((!usbsync_ok)) {
        send_err(6, "sync failed");
        return;
    }
    snprintf(line, sizeof line, "@SG\tOK\tUSBSYNC\t%lu", (unsigned long)ms);
    send_line(line);
}

// USBREAD <ドライブ文字> <LBA> [数]: 生のセクタを読む（2026-11-08、切り分け用）。数（1〜64、既定 1）を足した（2026-11-15:
// まとめ読みで黙る USB メモリの切り分け）。2 セクタ以上は PSRAM の受け場に読み、先頭の 16 バイト・CRC32・かかった時間を返す
static uint8_t usbread_buf[512];
static volatile bool usbread_done, usbread_ok;
static void usbread_cb(bool ok, const char *why) {
    (void)why;
    usbread_ok = ok;
    usbread_done = true;
}
static uint32_t usbread_crc(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while ((n--)) {
        c ^= (*(p++));
        for (int k = 0; (k < 8); (k++))
            c = (((c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)))));
    }
    return (~c);
}
static void cmd_usbread(const char *arg) {
    char letter = arg[0];
    const char *p = ((arg + 1));
    while (((((*p) == ':') || ((*p) == ' ')) || ((*p) == '\t')))
        p++;
    uint32_t lba = 0, cnt = 0;
    while ((((*p) >= '0') && ((*p) <= '9')))
        lba = (((lba * 10u) + (uint32_t)((*(p++)) - '0')));
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    while ((((*p) >= '0') && ((*p) <= '9')))
        cnt = (((cnt * 10u) + (uint32_t)((*(p++)) - '0')));
    if ((!cnt))
        cnt = 1;
    if ((cnt > 64u)) {
        send_err(2, "count is 1..64");
        return;
    }
    filer_drive_t d;
    if ((((!letter) || (!filer_drive_lookup(letter, (&d)))) ||
         (d.msc >= USBMSC_MAX))) {
        send_err(2, "no such drive");
        return;
    }
    uint8_t *buf = usbread_buf;
    if ((cnt > 1u)) {
        buf = app_alloc_psram((cnt * 512u), 4, "usbread");
        if ((!buf)) {
            send_err(3, "no memory");
            return;
        }
    }
    usbfat_use_floppy(false);
    usbfat_use_msc(d.msc);
    usbfat_use_part_lba(d.plba);
    usbread_done = false;
    usbread_ok = false;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    if ((!usbfat_raw_read(lba, cnt, buf, usbread_cb))) {
        if ((buf != usbread_buf))
            app_free_psram(buf);
        send_err(4, "busy");
        return;
    }
    while (((!usbread_done) &&
            ((to_ms_since_boot(get_absolute_time()) - t0) < 75000u)))
        app_yield();
    const uint32_t ms = ((to_ms_since_boot(get_absolute_time()) - t0));
    if ((!usbread_done)) {
        send_err(5, "timeout");
        return;
    } // 受け場は返さない（あとで届くかもしれない）
    if ((!usbread_ok)) {
        if ((buf != usbread_buf))
            app_free_psram(buf);
        send_err(6, "read error");
        return;
    }
    snprintf(line, sizeof line,
             "@SG\tOK\tUSBREAD\t%08lx %08lx %08lx %08lx\tcrc %08lx\t%lu ms",
             (unsigned long)((((uint32_t)buf[0] | ((uint32_t)buf[1] << 8)) |
                              ((uint32_t)buf[2] << 16)) |
                             ((uint32_t)buf[3] << 24)),
             (unsigned long)((((uint32_t)buf[4] | ((uint32_t)buf[5] << 8)) |
                              ((uint32_t)buf[6] << 16)) |
                             ((uint32_t)buf[7] << 24)),
             (unsigned long)((((uint32_t)buf[8] | ((uint32_t)buf[9] << 8)) |
                              ((uint32_t)buf[10] << 16)) |
                             ((uint32_t)buf[11] << 24)),
             (unsigned long)((((uint32_t)buf[12] | ((uint32_t)buf[13] << 8)) |
                              ((uint32_t)buf[14] << 16)) |
                             ((uint32_t)buf[15] << 24)),
             (unsigned long)usbread_crc(buf, (cnt * 512u)), (unsigned long)ms);
    if ((buf != usbread_buf))
        app_free_psram(buf);
    send_line(line);
}

// USBRESET <ドライブ文字>: その USB ストレージの BOT を立て直す（2026-11-08、切り分け用）
static void cmd_usbreset(const char *arg) {
    filer_drive_t d;
    if ((((!arg[0]) || (!filer_drive_lookup(arg[0], (&d)))) ||
         (d.msc >= USBMSC_MAX))) {
        send_err(2, "no such drive");
        return;
    }
    const usbmsc_t *m = usbmsc_get(d.msc);
    if (((!m) || (!m->connected))) {
        send_err(3, "not connected");
        return;
    }
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    usbata_bot_reset(m->daddr);
    msc512_abort();
    while (((!tuh_msc_ready(m->daddr)) &&
            ((to_ms_since_boot(get_absolute_time()) - t0) < 2000u)))
        app_yield();
    while (((to_ms_since_boot(get_absolute_time()) - t0) < 200u))
        app_yield();
    snprintf(line, sizeof line, "@SG\tOK\tUSBRESET\t%lu",
             (unsigned long)(to_ms_since_boot(get_absolute_time()) - t0));
    send_line(line);
}

static void cmd_sysfsck(
    const char
        *arg) { // SYSFSCK [REPAIR]: S: の FAT12 を検査・修復する（2026-11-12）
    const bool repair =
        ((arg &&
          (((!strncmp(arg, "REPAIR", 6)) || (!strncmp(arg, "repair", 6))) ||
           (!strncmp(arg, "FIX", 3)))));
    sysdisk_check_t st;
    if ((!sysdisk_check(repair, (&st)))) {
        send_err(4, "S: is busy or not ready");
        return;
    }
    snprintf(
        line, sizeof line,
        "@SG\tSYSFSCK\t%s\tfiles=%lu dirs=%lu size_fixed=%lu freed=%lu cross=%lu bad=%lu fat2=%lu",
        (repair ? "REPAIR" : "CHECK"), (unsigned long)st.files,
        (unsigned long)st.dirs, (unsigned long)st.size_fixed,
        (unsigned long)st.freed, (unsigned long)st.cross, (unsigned long)st.bad,
        (unsigned long)st.fat2_fixed);
    send_line(line);
    if (repair)
        filer_request_relist();
}

static void cmd_drives(const char *arg) {
    (void)arg;
    unsigned n = 0;
    for (char letter = 'A'; (letter <= 'T'); (letter++)) {
        filer_drive_t d;
        if ((!filer_drive_lookup(letter, (&d))))
            continue;
        snprintf(line, sizeof line, "@SG\tDRV\t%c\t%u\t%u\t%u\t%lu", letter,
                 (unsigned)d.type, (d.ready ? 1u : 0u), (unsigned)d.msc,
                 (unsigned long)d.plba);
        send_line(line);
        n++;
    }
    snprintf(line, sizeof line, "@SG\tDRIVES\tEND\t%u", n);
    send_line(line);
}

#if SGNANO_RUBY
static bool resolve_path(const char *arg, char *abs, unsigned n) {
    filer_cwd(cwd, sizeof cwd);
    if (((!arg) || (!(*arg)))) {
        if (((!cwd[0]) || (strlen(cwd) >= n)))
            return false;
        memcpy(abs, cwd, (strlen(cwd) + 1u));
        return true;
    }
    return rb_path_resolve((cwd[0] ? cwd : NULL), arg, abs, n);
}

static void list_one(const rbfs_entry_t *e, void *user) {
    unsigned *count = user;
    (*count)++;
    int k = snprintf(line, sizeof line, "@SG\tLIST\t%c\t%lu\t%lu\t%u\t",
                     (e->is_dir ? 'D' : 'F'), (unsigned long)e->size,
                     (unsigned long)e->mtime, (unsigned)e->attr);
    if ((k < 0))
        return;
    if (((unsigned)k >= sizeof line)) {
        line[(sizeof line - 1u)] = 0;
        send_line(line);
        return;
    }
    esc((line + k), ((unsigned)sizeof line - (unsigned)k), e->name,
        e->name_len);
    send_line(line);
    if ((((*count) & 15u) == 0u))
        app_yield();
}

static void cmd_list(const char *arg) {
    if ((!resolve_path(arg, abs, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    send_field("@SG\tLIST\tBEGIN\t", abs, (unsigned)strlen(abs));
    unsigned count = 0;
    bool truncated = false;
    const rbfs_err_t e = rbfs_list_ex(abs, list_one, (&count), (&truncated));
    if (e)
        send_err((int)e, rbfs_strerror(e));
    else {
        snprintf(line, sizeof line, "@SG\tLIST\tEND\t%u\t%u", count,
                 (truncated ? 1u : 0u));
        send_line(line);
    }
    rbfs_finish();
}

static void cmd_stat(const char *arg) {
    if ((!resolve_path(arg, abs, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if (e)
        send_err((int)e, rbfs_strerror(e));
    else {
        const char *base = rb_path_base(abs);
        if ((!(*base)))
            base = "/";
        int k = snprintf(line, sizeof line, "@SG\tSTAT\t%c\t%lu\t%lu\t%u\t",
                         (st.is_dir ? 'D' : 'F'), (unsigned long)st.size,
                         (unsigned long)st.mtime, (unsigned)st.attr);
        if (((k >= 0) && ((unsigned)k < sizeof line)))
            esc((line + k), ((unsigned)sizeof line - (unsigned)k), base,
                (unsigned)strlen(base));
        send_line(line);
    }
    rbfs_finish();
}

// 消す・名前を変える・フォルダを作る（2026-10-23）。読み出し専用・空でないフォルダなどは rbfs が断る（その番号と理由を ERR で返す）。
// REN は「元のパス<TAB>新しい名前」（名前には空白が入りうるのでタブで区切る）。新しい側に / も : も無ければ元と同じフォルダの中の名前とする
static void send_ok(const char *what, const char *abs) {
    char p[24];
    snprintf(p, sizeof p, "@SG\tOK\t%s\t", what);
    send_field(p, abs, (unsigned)strlen(abs));
}
// ファイラーが一覧を読んでいる間は待つ（30 秒まで。2026-11-01）。読んでいる最中はファイラーが一覧の置き場を返せず
// （app_sram_reclaim）、続けて送った DEL で exFAT・NTFS の作業場が取れずに Input/output error になった
static void wait_list_idle(void) {
    for (uint32_t t0 = to_ms_since_boot(get_absolute_time());
         (filer_list_busy() &&
          ((to_ms_since_boot(get_absolute_time()) - t0) < 30000u));)
        app_yield();
}

static void cmd_del(const char *arg) {
    wait_list_idle();
    if (((!(*arg)) || (!resolve_path(arg, abs, sizeof abs)))) {
        send_err(2, "invalid path");
        return;
    }
    const rbfs_err_t e = rbfs_delete(abs);
    if (e)
        send_err((int)e, rbfs_strerror(e));
    else {
        send_ok("DEL", abs);
        filer_request_relist();
    }
    rbfs_finish();
}
static void cmd_mkdir(const char *arg) {
    wait_list_idle();
    if (((!(*arg)) || (!resolve_path(arg, abs, sizeof abs)))) {
        send_err(2, "invalid path");
        return;
    }
    const rbfs_err_t e = rbfs_mkdir(abs);
    if (e)
        send_err((int)e, rbfs_strerror(e));
    else {
        send_ok("MKDIR", abs);
        filer_request_relist();
    }
    rbfs_finish();
}
static void cmd_ren(const char *arg) {
    wait_list_idle();
    const char *tab = strchr(arg, '\t');
    if ((((!tab) || (tab == arg)) || (!tab[1]))) {
        send_err(2, "usage: REN old<TAB>new");
        return;
    }
    char *const from = abs, *const to = abs2;
    const unsigned n = (unsigned)(tab - arg);
    if ((n >= sizeof src)) {
        send_err(2, "invalid path");
        return;
    }
    memcpy(src, arg, n);
    src[n] = 0;
    if ((!resolve_path(src, from, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    const char *dst = ((tab + 1));
    if (((!strchr(dst, '/')) &&
         (!strchr(dst, ':')))) { // 名前だけ: 元のフォルダの中へ
        const char *base = rb_path_base(from);
        const unsigned dl = (unsigned)(base - from);
        if (((!(*base)) || (((dl + strlen(dst)) + 1u) > sizeof abs2))) {
            send_err(2, "invalid path");
            return;
        }
        memcpy(to, from, dl);
        memcpy((to + dl), dst, (strlen(dst) + 1u));
    } else if ((!resolve_path(dst, to, sizeof abs2))) {
        send_err(2, "invalid path");
        return;
    }
    // 2026-12-18: 行き先が既にあれば断る（ファイラーの名前の変更と同じ）。rbfs_rename は CRuby の
    // File.rename に合わせて置き換えるので、遠隔の REN で前からあったファイルが消えていた。
    // 大文字小文字だけの変更（同じ項目）は通す
    bool d2 = false;
    uint32_t s2 = 0;
    if (((strcasecmp(from, to) != 0) && (rbfs_stat(to, (&d2), (&s2)) == RBFS_OK))) {
        send_err((int)RBFS_EEXIST, rbfs_strerror(RBFS_EEXIST));
        rbfs_finish();
        return;
    }
    const rbfs_err_t e = rbfs_rename(from, to);
    if (e)
        send_err((int)e, rbfs_strerror(e));
    else {
        send_ok("REN", to);
        filer_request_relist();
    }
    rbfs_finish();
}

// 分割と結合（2026-10-24、fsplit.c）: "JOIN パス.001"（同じフォルダに .001 を取った名前で）、"SPLIT パス[<TAB>1 つの大きさ]"（.001 ..）。
// 終わるまで待ち（ファイラーのアプリ時間が進める）、"@SG OK JOIN|SPLIT パス 数" で答える。PC の scripts/zm.py が 4MB を越えるファイルに使う
void app_yield(void);
static void cmd_split_join(const char *arg, bool join) {
    wait_list_idle();
    const char *tab = strchr(arg, '\t');
    const unsigned n = ((tab ? (unsigned)(tab - arg) : (unsigned)strlen(arg)));
    if (((!n) || (n >= sizeof src))) {
        send_err(2, "invalid path");
        return;
    }
    memcpy(src, arg, n);
    src[n] = 0;
    if ((!resolve_path(src, abs, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    uint32_t size = FSPLIT_PART_DEFAULT;
    if ((tab && tab[1])) {
        size = 0;
        for (const char *p = (tab + 1); (((*p) >= '0') && ((*p) <= '9')); (p++))
            size = (((size * 10u) + (uint32_t)((*p) - '0')));
    }
    const char *why = NULL;
    filer_release_sram(); // ファイラーの一覧の置き場を返す（受け場 32KB を SRAM に取るため。2026-10-31）。終わったら読み直す
    if ((!fsplit_start(abs, join, size, (&why)))) {
        send_err(3, (why ? why : "could not start"));
        filer_request_relist();
        return;
    }
    while (fsplit_active())
        app_yield(); // ファイラーのアプリ時間が進めて、終わりを受ける
    bool ok;
    unsigned parts;
    char m[100];
    fsplit_last((&ok), (&parts), m, sizeof m);
    if ((!ok)) {
        send_err(5, m);
        return;
    }
    int k =
        snprintf(line, sizeof line, "@SG\tOK\t%s\t", (join ? "JOIN" : "SPLIT"));
    k += (int)esc((line + k), ((sizeof line - (unsigned)k) - 16u), abs,
                  (unsigned)strlen(abs));
    snprintf((line + k), (sizeof line - (unsigned)k), "\t%u", parts);
    send_line(line);
    filer_request_relist();
}

// ファイルを写す（2026-10-24）: "COPY 元のパス<TAB>先のパス"（先はファイルのパス、途中のフォルダはあるものに限る。同じ名前は置き換える）。
// 元は FAT（USB ストレージ・フロッピー）またはデータ CD（ISO9660）、先は FAT・exFAT・NTFS。ファイラーのコピー（fcopy.c）で。違う機器の間なら大きいファイルも写せる
// 読み出し元のドライブに合わせて、ファイルを読む口（fsrc: FAT / exFAT・NTFS / ISO9660）と usbfat の機器・区画を切り替える。
// NULL = よい、ほかは誤りの文。COPY と RBRUN から（2026-11-28: RBRUN はファイラーがいま開いているドライブの読み方のままで、
// ファイラーが S:（FAT12）を開いているときに A:（exFAT）の .rb を走らせると "could not read the file" になった）
static const char *use_src_for(const filer_drive_t *sdp) {
    const filer_drive_t sd = (*sdp);
    for (unsigned g = 0; ((g < 20000u) && (usbfat_busy() || fsrc_busy()));
         (g++))
        app_yield();             // ファイラーの一覧などが終わるのを待つ
    if ((sd.type == FDRV_ISO)) { // CD は ISO9660 から読む（2026-10-29）
        fsrc_use_iso(true);
        fsrc_use_fs(NULL);
    } else if (((sd.type == FDRV_EXFAT) || (sd.type == FDRV_NTFS))) {
        // リモートの COPY で exFAT/NTFS の中の大きいファイルも試せるようにする（2026-11-04）。
        // fcopy_start は読み出し元を枠 0 と決めているので、必要なら枠 0 を開き直す。
        fsrc_use_iso(false);
        fsvol_t *sv = fs_vol(0);
        if ((!fs_vol_is(sv, sd.msc, sd.plba)))
            sv = fs_open(0, sd.msc, sd.plba,
                         ((sd.type == FDRV_EXFAT) ? FSV_EXFAT : FSV_NTFS));
        if ((!sv)) {
            return "could not open the source volume";
        }
        fsrc_use_fs(sv);
        for (unsigned g = 0;
             (((g < 20000u) && (!fs_ready(sv))) && (!fs_error(sv))); (g++))
            app_yield();
        if ((!fs_ready(sv)))
            return (
                (fs_error(sv) ? fs_error(sv) : "the source volume is busy"));
    } else {
        fsrc_use_iso(false);
        fsrc_use_fs(NULL);
        if ((sd.type == FDRV_FAT_FLOPPY))
            usbfat_use_floppy(true);
        else {
            usbfat_use_msc(sd.msc);
            usbfat_use_part_lba(sd.plba);
        }
    }
    return NULL;
}

// RBRUN: 走らせるファイルのドライブに合わせて読む口を切り替える（2026-11-28）。S: は FAT の読み方（usbfat が S: を受け持つ）
static bool rbrun_use_src(const char *abs) {
    filer_drive_t sd;
    if ((!filer_drive_lookup(abs[0], (&sd))))
        return false;
    if ((((((sd.type != FDRV_FAT_MSC) && (sd.type != FDRV_FAT_FLOPPY)) &&
           (sd.type != FDRV_ISO)) &&
          (sd.type != FDRV_EXFAT)) &&
         (sd.type != FDRV_NTFS)))
        return true;
    const char *e = use_src_for((&sd));
    if (e)
        printf("[remote] RBRUN: %s\n", e);
    return ((e == NULL));
}

static void cmd_copy(const char *arg) {
    wait_list_idle();
    const char *tab = strchr(arg, '\t');
    if ((((!tab) || (tab == arg)) || (!tab[1]))) {
        send_err(2, "usage: COPY from<TAB>to");
        return;
    }
    const unsigned n = (unsigned)(tab - arg);
    if ((n >= sizeof src)) {
        send_err(2, "invalid path");
        return;
    }
    memcpy(src, arg, n);
    src[n] = 0;
    if (((!resolve_path(src, abs, sizeof abs)) ||
         (!resolve_path((tab + 1), abs2, sizeof abs2)))) {
        send_err(2, "invalid path");
        return;
    }
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    rbfs_finish();
    if (e) {
        send_err((int)e, rbfs_strerror(e));
        return;
    }
    if (st.is_dir) {
        send_err((int)RBFS_EISDIR, rbfs_strerror(RBFS_EISDIR));
        return;
    }
    filer_drive_t sd, dd;
    if (((!filer_drive_lookup(abs[0], (&sd))) ||
         (!filer_drive_lookup(abs2[0], (&dd))))) {
        send_err(13, "no such drive");
        return;
    }
    if ((((((sd.type != FDRV_FAT_MSC) && (sd.type != FDRV_FAT_FLOPPY)) &&
           (sd.type != FDRV_ISO)) &&
          (sd.type != FDRV_EXFAT)) &&
         (sd.type != FDRV_NTFS))) {
        send_err(10, "COPY reads from a FAT, exFAT, NTFS or CD drive only");
        return;
    }
    fcopy_dst_t d = {0};
    if ((dd.type == FDRV_FAT_MSC))
        d.kind = FCOPY_DST_FAT;
    else if ((dd.type == FDRV_FAT_FLOPPY))
        d.kind = FCOPY_DST_FDD;
    else if (((dd.type == FDRV_EXFAT) || (dd.type == FDRV_NTFS))) {
        d.kind = FCOPY_DST_FS;
        d.fstype = (((dd.type == FDRV_EXFAT) ? FSV_EXFAT : FSV_NTFS));
    } else {
        send_err(10, "the destination cannot be written");
        return;
    }
    d.idx = dd.msc;
    d.plba = dd.plba;
    d.src_kind = (((sd.type == FDRV_ISO)
                       ? FCOPY_SRC_ISO
                       : (((sd.type == FDRV_EXFAT) || (sd.type == FDRV_NTFS))
                              ? FCOPY_SRC_FS
                              : FCOPY_SRC_FAT)));
    d.attr = st.attr;
    d.mtime = st.mtime;
    d.ctime = st.ctime;
    {
        const char *se = use_src_for((&sd));
        if (se) {
            send_err(3, se);
            return;
        }
    }
    const char *why = NULL;
    if ((!fcopy_start((abs + 3), st.size, (&d), (abs2 + 3), (&why)))) {
        send_err(3, (why ? why : "could not start"));
        return;
    }
    bool ok = false;
    char t[100];
    while ((!fcopy_result((&ok), t, sizeof t)))
        app_yield(); // ファイラーのアプリ時間が進める
    if ((!ok)) {
        send_err(5, t);
        return;
    }
    send_ok("COPY", abs2);
    filer_request_relist();
}

// 転送元・先をファイラーのカーソルに頼らず指定する（2026-10-23）。PC 側は scripts/zm.py の
// --remote-dir / --remote-file。ここではパスを確かめ、転送の仕事を頼むだけ（READY のあと fzm_work）。
static void zmodem_ready(const char *mode) {
    snprintf(line, sizeof line, "@SG\tZMODEM\tREADY\t%s", mode);
    send_line(line);
}

static void cmd_zput(const char *arg) {
    usbfat_chunk_limit =
        4096; // ZMODEM の間は FAT の受け場を小さく（SRAM が少なくても始められる。2026-10-30）
    if ((!resolve_path(arg, abs, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if (e) {
        send_err((int)e, rbfs_strerror(e));
        rbfs_finish();
        return;
    }
    if ((!st.is_dir)) {
        send_err((int)RBFS_ENOTDIR, rbfs_strerror(RBFS_ENOTDIR));
        rbfs_finish();
        return;
    }
    if ((!rbfs_writable(abs))) {
        send_err((int)RBFS_EROFS, rbfs_strerror(RBFS_EROFS));
        rbfs_finish();
        return;
    }
    rbfs_finish();
    // CD などの一覧の読み出しと重ねない（2026-10-29）。30 秒で見切る（一覧が固まっても ZMODEM を始められるように）
    for (uint32_t t0 = to_ms_since_boot(get_absolute_time());
         (filer_list_busy() &&
          ((to_ms_since_boot(get_absolute_time()) - t0) < 30000u));)
        app_yield();
    const char *why = NULL;
    filer_release_compose(); // 下書き（約 14KB）を返して受信バッファを空ける（2026-10-30）
    (void)
        app_sram_reclaim(); // 一覧の置き場も返す（2026-11-02、LAN つきの実機で FAT の名前の置き場が取れず I/O error）
    bool ok = fzm_start_receive(abs, (&why));
    if (((!ok) && app_sram_reclaim()))
        ok = fzm_start_receive(abs, (&why));
    if ((!ok)) {
        send_err(3, (why ? why : "could not start"));
        return;
    }
    zmodem_ready("PUT");
}

static void cmd_zget(const char *arg) {
    usbfat_chunk_limit = 4096; // 同上（2026-10-30）
    if ((!resolve_path(arg, abs, sizeof abs))) {
        send_err(2, "invalid path");
        return;
    }
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if (e) {
        send_err((int)e, rbfs_strerror(e));
        rbfs_finish();
        return;
    }
    if (st.is_dir) {
        send_err((int)RBFS_EISDIR, rbfs_strerror(RBFS_EISDIR));
        rbfs_finish();
        return;
    }
    const char *base = rb_path_base(abs);
    if ((!(*base))) {
        send_err(2, "invalid path");
        rbfs_finish();
        return;
    }
    rbfs_finish();
    // CD などの一覧の読み出しと重ねない（2026-10-29）。30 秒で見切る（一覧が固まっても ZMODEM を始められるように）
    for (uint32_t t0 = to_ms_since_boot(get_absolute_time());
         (filer_list_busy() &&
          ((to_ms_since_boot(get_absolute_time()) - t0) < 30000u));)
        app_yield();
    const char *why = NULL;
    filer_release_compose(); // 下書き（約 14KB）を返して読み出しの受け場を空ける（2026-10-30）
    (void)app_sram_reclaim(); // 一覧の置き場も返す（2026-11-02）
    bool ok = fzm_start_send(abs, base, st.size, st.mtime, (&why));
    if (((!ok) && app_sram_reclaim()))
        ok = fzm_start_send(abs, base, st.size, st.mtime, (&why));
    if ((!ok)) {
        send_err(3, (why ? why : "could not start"));
        return;
    }
    zmodem_ready("GET");
}
#endif

// GPIOTEST [pin] [level]: 画面をモード0にして、ピンを SIO で駆動し、パッドの入力を読む（2026-10-29、GP4 の切り分け）。
// 既定は GP4 を 1 に。読み終えたら画面モード・ピンの機能・パッドの設定を元に戻す。
// モード0 だけでは RGB の PIO が GP1〜GP15 を駆動したままなので、SIO へ切り替えてから駆動する。
// SRAMHOG ON [残すバイト] / OFF: SRAM のアリーナの空きを全部（残す分を除いて）取る・返す（2026-11-13、#78。ユーザーの目標
// 「限界までストレージ以外がメモリを確保した状態でストレージが使えること」を確かめる。負荷試験の最中にも使えるよう、プログラムが
// 走っていても受け付ける）。取った塊は 64 個まで覚える
static void *hog[64];
static unsigned hog_n;
static uint32_t hog_bytes;
static void cmd_sram_hog(const char *a) {
    char m[96];
    if ((!strncmp(a, "ON", 2))) {
        uint32_t keep = 0;
        for (const char *q = (a + 2); ((*q) == ' '); (q++)) {
            keep = 0;
            while (((q[1] >= '0') && (q[1] <= '9'))) {
                keep = (((keep * 10u) + (uint32_t)(q[1] - '0')));
                q++;
            }
        }
        while ((hog_n < 64u)) {
            const uint32_t big = (uint32_t)app_sram_largest();
            if ((big < (64u + keep)))
                break;
            const uint32_t n = ((((big - keep) - 8u) &
                                 (~3u))); // 見張りの語（4 B）と整列の分を引く
            void *p = vmem_alloc(n, 4, VMEM_PLANE, "sram hog (test)");
            if ((!p))
                break;
            hog[(hog_n++)] = p;
            hog_bytes += n;
            keep = 0; // 残すのは最初の（いちばん大きい）塊からだけ
        }
        snprintf(m, sizeof m,
                 "@SG\tOK\tSRAMHOG\tON\t%u blocks\t%lu bytes\tlargest left %lu",
                 hog_n, (unsigned long)hog_bytes,
                 (unsigned long)app_sram_largest());
    } else {
        while (hog_n)
            vmem_free(hog[(--hog_n)]);
        hog_bytes = 0;
        snprintf(m, sizeof m, "@SG\tOK\tSRAMHOG\tOFF\tlargest %lu",
                 (unsigned long)app_sram_largest());
    }
    send_line(m);
}

// PSRAMFRAG ON <塊のバイト> / OFF: PSRAM の空きを決めた大きさの塊で取り切り、1 つおきに返す（2026-12-05）。
// 「空きの合計はあるが大きな塊が無い」状態を作り、フォントの読み込みの失敗（長く使ったあとの細切れ）を
// 再現する試し。取った塊は 128 個まで覚える
static void *pfrag[128];
static unsigned pfrag_n;
static void cmd_psram_frag(const char *a) {
    char m[112];
    if ((!strncmp(a, "ON", 2))) {
        uint32_t chunk = 0;
        for (const char *q = (a + 2); (*q); (q++))
            if ((((*q) >= '0') && ((*q) <= '9')))
                chunk = (((chunk * 10u) + (uint32_t)((*q) - '0')));
        if ((chunk < 4096u))
            chunk = 4096u;
        unsigned took = 0;
        void *all[128];
        while ((took < 128u)) {
            void *p = pmem_alloc(chunk, 32, VMEM_PLANE, "psram frag (test)");
            if ((!p))
                break;
            all[(took++)] = p;
        }
        for (unsigned i = 0; (i < took); (i++)) {
            if ((i & 1u))
                pmem_free(all[i]);
            else
                pfrag[(pfrag_n++)] = all[i];
        }
        snprintf(m, sizeof m,
                 "@SG\tOK\tPSRAMFRAG\tON\t%u held\tfree %lu\tlargest %lu",
                 pfrag_n, (unsigned long)pmem_free_total(),
                 (unsigned long)pmem_free_largest());
    } else {
        while (pfrag_n)
            pmem_free(pfrag[(--pfrag_n)]);
        snprintf(m, sizeof m, "@SG\tOK\tPSRAMFRAG\tOFF\tfree %lu\tlargest %lu",
                 (unsigned long)pmem_free_total(),
                 (unsigned long)pmem_free_largest());
    }
    send_line(m);
}

static void cmd_gpio_test(const char *arg) {
    const char *p = skip_ws(arg);
    int pin = 4;
    if ((((*p) >= '0') && ((*p) <= '9'))) {
        pin = 0;
        while ((((*p) >= '0') && ((*p) <= '9')))
            pin = (((pin * 10) + ((*(p++)) - '0')));
    }
    if (((pin < 0) || (pin >= 48))) {
        send_err(2, "pin must be 0..47");
        return;
    }
    p = skip_ws(p);
    const int level = ((((*p) == '0') ? 0 : 1));

    const screen_mode_t m = screen_get_mode();
    const uint32_t ctrl0 = io_bank0_hw->io[pin].ctrl;
    const uint32_t pad0 = pads_bank0_hw->io[pin];
    const bool sio_oe0 = (((sio_hw->gpio_oe & (1u << pin)) != 0));
    const bool sio_out0 = (((sio_hw->gpio_out & (1u << pin)) != 0));

    const char *e = screen_set_mode(SCREEN_OFF);
    if (e) {
        send_err(3, e);
        return;
    }

    gpio_set_function((uint)pin, GPIO_FUNC_SIO);
    gpio_init((uint)pin);
    gpio_set_pulls((uint)pin, false,
                   false); // 内側のプルは切る（外のレベルを見る）
    gpio_set_dir((uint)pin, GPIO_OUT);
    gpio_set_drive_strength((uint)pin, GPIO_DRIVE_STRENGTH_12MA);
    gpio_put((uint)pin, (level != 0));
    sleep_us(100);

    const bool in = gpio_get((uint)pin);
    const uint32_t st = io_bank0_hw->io[pin].status;
    const uint32_t pad = pads_bank0_hw->io[pin];
    const uint32_t all = sio_hw->gpio_in;
    const bool outtopad = (((st & IO_BANK0_GPIO0_STATUS_OUTTOPAD_BITS) != 0));
    const bool infrompad = (((st & IO_BANK0_GPIO0_STATUS_INFROMPAD_BITS) != 0));

    io_bank0_hw->io[pin].ctrl = ctrl0; // 元の機能（PIO0）へ
    pads_bank0_hw->io[pin] = pad0;     // 元のパッド設定へ
    if (sio_oe0)
        sio_hw->gpio_oe_set = ((1u << pin));
    else
        sio_hw->gpio_oe_clr = ((1u << pin));
    if (sio_out0)
        sio_hw->gpio_set = ((1u << pin));
    else
        sio_hw->gpio_clr = ((1u << pin));
    (void)screen_set_mode(m);

    snprintf(
        line, sizeof line,
        "@SG\tOK\tGPIOTEST\tpin=%d\tset=%d\tin=%d\touttopad=%d\tinfrompad=%d\tstatus=0x%08lx\tpad=0x%08lx\tall=0x%08lx",
        pin, level, (in ? 1 : 0), (outtopad ? 1 : 0), (infrompad ? 1 : 0),
        (unsigned long)st, (unsigned long)pad, (unsigned long)all);
    send_line(line);
}

// AUDCAP ボイス 音 [分周] [語数] [回数]: そのボイスで三角波を鳴らし、出力のピンを長く取り込んで全フレームを照らし合わせる
// （2026-11-07、ポート 3 のベースの左のプチプチの切り分け。結果はログの [audcap] の行）。既定は分周 256（約 1.18MHz）・8192 語（約 28ms）
static unsigned parse_uint(const char **pp, unsigned def) {
    const char *p = skip_ws((*pp));
    if ((((*p) < '0') || ((*p) > '9'))) {
        *pp = p;
        return def;
    }
    unsigned x = 0;
    while ((((*p) >= '0') && ((*p) <= '9')))
        x = (((x * 10u) + (unsigned)((*(p++)) - '0')));
    *pp = p;
    return x;
}
static void wait_ms_yield(uint32_t ms) {
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while (((to_ms_since_boot(get_absolute_time()) - t0) < ms))
        app_yield();
}
static void cmd_audcap(const char *arg) {
    const char *p = arg;
    const unsigned v = parse_uint((&p), 3u), note = parse_uint((&p), 40u),
                   div = parse_uint((&p), 256u),
                   words = parse_uint((&p), 8192u), reps = parse_uint((&p), 1u);
    if ((((((v >= snd_port_count()) || (note > 127u)) || (words > 16384u)) ||
          (!reps)) ||
         (reps > 200u))) {
        send_err(2, "AUDCAP voice note [div] [words] [repeats]");
        return;
    }
    const bool was_open = snd_is_open();
    if ((!was_open))
        snd_open();
    snd_wave(v, AUDIO_WAVE_TRIANGLE);
    snd_adsr(v, 0, 0, 127, 0);
    snd_volume(v, 100);
    snd_expression(v, 127);
    snd_pan(v, 64);
    snd_note_on(v, note, 100);
    wait_ms_yield(400); // 鳴り始めて落ち着くまで
    for (unsigned k = 0; (k < reps); (k++)) {
        audio_capture_frames(v, div, words);
        app_yield();
    }
    snd_note_off(v);
    wait_ms_yield(50);
    if ((!was_open))
        snd_close();
    send_line("@SG\tOK\tAUDCAP");
}

// 遠隔コマンドは「名前・処理・印」の表（rc_table）で引く。1 行につき 1
// コマンドで、 戻りは必ず @SG
// で始まる行。名前は語全体で比べる（is_cmd）ので並びは結果に効かない。 RC_IDLE
// の付いたコマンドは、外部実行ファイル（SGX）が走っている間は busy で断る
// （知らないコマンドも同じ。2026-10-24 からの振る舞い）。
// SGNANO_RUBY の外では、rbfs を使うコマンドだけ「Ruby support is
// disabled」を返す。
#define RC_IDLE 1u // SGX が走っている間は断る
typedef struct {
    const char *name;
    void (*fn)(const char *arg); // arg は名前の後ろ（空白を飛ばしたところ）
    uint8_t flags;
} rc_entry_t;

static void rc_ping(const char *arg) {
    (void)arg;
    send_line("@SG\tPONG\tSGNANO");
}

// 基板 P/C（2026-11-10）
static void rc_board(const char *arg) {
    (void)arg;
    snprintf(line, sizeof line, "@SG\tBOARD\t%s", board_name());
    send_line(line);
}

// 止まったときの記録（app/crash.c）の試し。ウォッチドッグで再起動する
static void rc_panictest(const char *arg) {
    (void)arg;
    panic("PANICTEST from the remote command (%d)", 42);
}

static void rc_mem(const char *arg) {
    (void)arg;
    vmem_print();
    pmem_print();
    send_line("@SG\tOK\tMEM");
}

// 音楽の様子（2026-11-14）
static void rc_musicinfo(const char *arg) {
    (void)arg;
    music_debug_print();
    send_line("@SG\tOK\tMUSICINFO");
}

// 常駐コードの区画（SPEC_dynload.md、2026-11-28）:
// 名前・sram/flash・番地・大きさ・置き場・跳び台・載せた/下ろした/載せなかった
// 回数
static void rc_dyn(const char *arg) {
    // DYN HOLD: 区画を全部下ろして載せない（フラッシュのままの道の試し）、DYN
    // FREE: 元に戻す
    const char *a = arg;
    if ((!strncmp(a, "HOLD", 4)))
        dynload_hold(true);
    else if ((!strncmp(a, "FREE", 4)))
        dynload_hold(false);
    const unsigned n = dynload_count();
    for (unsigned i = 0; (i < n); (i++)) {
        dynload_info_t di;
        if ((!dynload_info(i, (&di))))
            continue;
        snprintf(line, sizeof line,
                 "@SG\tDYN\t%s\t%s\t%08lx\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu",
                 di.name, (di.in_sram ? "sram" : "flash"),
                 (unsigned long)(uintptr_t)di.sram,
                 (unsigned long)di.code_bytes, (unsigned long)di.relocs,
                 (unsigned long)di.tramps, (unsigned long)di.loads,
                 (unsigned long)di.unloads, (unsigned long)di.skipped);
        send_line(line);
    }
    snprintf(line, sizeof line, "@SG\tOK\tDYN\t%u", n);
    send_line(line);
}

// 動的モジュール目録（2026-11-27）
// LRCHECK: ローレゾの実機自己検証（高速版と素朴版の画素を全 240 ライン突き合わせる。SPEC §10.2）。
// 以前はテスト用アプリのキー（c）だけから呼べ、そのアプリを外したので実機で回せなくなっていた
// （2026-12-18。画面モード 8・9 の M7 のアフィン面も含む）。素朴版は遅いので表示を止めて行う。
// ローレゾ面を開くプログラム（mode9.sgx など）を走らせている間に送る
static void rc_lrcheck(const char *arg) {
    (void)arg;
    if ((!lr_is_open())) {
        send_err(2, "the lowres plane is not open");
        return;
    }
    vga_stop();
    unsigned line = 0, x = 0;
    const uint32_t t0 = time_us_32();
    const unsigned bad = lr_selfcheck((&line), (&x));
    const uint32_t ms = (((time_us_32() - t0) / 1000u));
    vga_start();
    if ((bad == LR_SELFCHECK_NO_MEMORY)) {
        send_err(12, "no memory for the check buffer");
        return;
    }
    char b[96];
    snprintf(b, sizeof b, "@SG\tLRCHECK\t%s\t%u\t%u\t%u\t%u",
             (bad ? "NG" : "OK"), bad, line, x, (unsigned)ms);
    send_line(b);
}

static void rc_mods(const char *arg) {
    (void)arg;
    const unsigned n = sgmod_count();
    for (unsigned i = 0; (i < n); (i++)) {
        sgmod_info_t mi;
        if ((!sgmod_info(i, (&mi))))
            continue;
        const char *st =
            (((!mi.loaded) ? "idle" : (mi.in_sram ? "sram" : "flash")));
        snprintf(line, sizeof line, "@SG\tMOD\t%s\t%u\t%s\t%u\t%08lx\t%lu\t%lu",
                 mi.name, (unsigned)mi.kind, st, (unsigned)mi.ref_count,
                 (unsigned long)(uintptr_t)mi.base,
                 (unsigned long)mi.image_size, (unsigned long)mi.bss_size);
        send_line(line);
    }
    snprintf(line, sizeof line, "@SG\tOK\tMODS\t%u", n);
    send_line(line);
}

// COMPACT [bytes]: SRAM をコンパクションする（2026-11-03、切り分け用）
static void rc_compact(const char *arg) {
    const char *a = arg;
    unsigned long n = 0;
    for (const char *p = a; ((p && ((*p) >= '0')) && ((*p) <= '9')); (p++))
        n = (((n * 10u) + (unsigned long)((*p) - '0')));
    if ((!n))
        n = ((96u * 1024u));
    // 一覧の隣に空きを作る（診断の準備。次の描画で取り直す）
    filer_release_compose();
    // 画面をモード 0
    // にしてテキスト面を返す。アリーナが一覧で埋まっているときでも、
    // 大きな空きを作って一覧を動かせる（表示は一瞬消える。ユーザー了承済み）。
    const screen_mode_t saved = screen_get_mode();
    if ((saved != SCREEN_OFF)) {
        (void)screen_set_mode(SCREEN_OFF);
        if (text_is_open())
            (void)text_close();
        if (lr_is_open())
            (void)lr_close();
        if (bm8_is_open())
            (void)bm8_close();
    }
    const bool ok = vmem_compact_request_here(
        (size_t)n); // アプリは一覧のポインタをローカルに持っていない
    const unsigned largest = (unsigned)vmem_free_largest();
    const unsigned total = (unsigned)vmem_free_total();
    if (filer_task_active())
        (void)filer_task_app_time(); // 画面を戻す前にファイラーを 1
                                     // フレーム進めて止める
    if ((saved != SCREEN_OFF)) {
        (void)screen_set_mode(saved); // 画面を作り直す（中身は空）
        filer_request_redraw();       // 一覧を描き直す（読み直さない）
    }
    snprintf(line, sizeof line, "@SG\tCOMPACT\t%u\t%u\t%u", (ok ? 1u : 0u),
             largest, total);
    send_line(line);
}

// NET OFF / NET ON / NET（状態）
static void rc_net(const char *arg) {
    const char *a = arg;
    if ((!strcmp(a, "OFF"))) {
        ecm_set_enabled(false);
        send_line("@SG\tOK\tNET OFF");
    } else if ((!strcmp(a, "ON"))) {
        ecm_set_enabled(true);
        send_line("@SG\tOK\tNET ON");
    } else {
        char b[160];
        netstack_describe(b, sizeof b);
        snprintf(line, sizeof line, "@SG\tNET\t%s", b);
        send_line(line);
    }
}

// MicroPython REPL（2026-10-30）
static void rc_python(const char *arg) {
    (void)arg;
    if (((rb_active() || py_active()) || sgx_active()))
        send_err(16, "busy: a program is running");
    else {
        const char *why = NULL;
        if (py_open_repl((&why))) {
            filer_begin_language();
            send_line("@SG\tOK\tPYTHON");
        } else
            send_err(4, (why ? why : "could not start"));
    }
}

// 符号つきの 10 進を読む（数字が無ければ 0。PYKEY・FKEY）
static int parse_signed(const char *a) {
    int v = 0;
    bool neg = false;
    if (((*a) == '-')) {
        neg = true;
        a++;
    }
    while ((((*a) >= '0') && ((*a) <= '9'))) {
        v = (((v * 10) + ((*a) - '0')));
        a++;
    }
    return ((neg ? (-v) : v));
}

// Python にキーを 1 つ（回帰テスト用。10 進）
static void rc_pykey(const char *arg) {
    py_key(parse_signed(arg));
    send_line("@SG\tOK\tPYKEY");
}

// RBRUN <path>[<TAB>引数…]: .rb / .mrb / .sgx
// を走らせる（回帰テスト用、2026-10-30。引数は .sgx の argv[1..]、2026-10-31）
static void rc_rbrun(const char *arg) {
    rbfs_st_t st;
    static char rarg[160];
    const char *av[4];
    int ac = 0;
    snprintf(rarg, sizeof rarg, "%s", arg);
    for (char *t = strchr(rarg, '\t'); (t && (ac < 4)); (t = strchr(t, '\t'))) {
        *t++ = 0;
        av[(ac++)] = t;
    }
    filer_cwd(cwd, sizeof cwd);
    if ((!rb_path_resolve((cwd[0] ? cwd : NULL), rarg, abs, sizeof abs)))
        send_err(2, "invalid path");
    else if (rbfs_stat_ex(abs, (&st)))
        send_err(2, "no such file");
    else if (st.is_dir)
        send_err(2, "is a directory");
    else if ((!rbrun_use_src(abs)))
        send_err(3, "could not select the drive to read from");
    else if (filer_run_ruby_args(abs, rb_path_base(abs), st.size, ac, av))
        send_line("@SG\tOK\tRBRUN");
    else
        send_err(4, "ruby could not start (see the log)");
}

// 走っている Ruby/SGX を止める（ESC を受けるプログラムも。2026-12-18）
static void rc_rstop(const char *arg) {
    (void)arg;
    rb_request_stop();
    send_line("@SG\tOK\tRSTOP");
}

// FKEY <decimal>: ファイラーのキー経路を試す（手操作の再現。2026-11-04）
static void rc_fkey(const char *arg) {
    const int key = parse_signed(arg);
    if (filer_task_active())
        filer_task_post_key(key, 0);
    else
        (void)filer_key(key, 0);
    send_line("@SG\tOK\tFKEY");
}

// 時間切れの道を実機で試す（2026-11-05、積み残し 52）。MSCSTUCK ON / OFF
static void rc_mscstuck(const char *arg) {
    const char *a = arg;
    const bool on = (((!((a[0] == 'O') || (a[0] == 'o'))) ||
                      (!((a[1] == 'F') || (a[1] == 'f')))));
    usbmsc_test_no_answer(on);
    send_line((on ? "@SG\tOK\tMSCSTUCK ON" : "@SG\tOK\tMSCSTUCK OFF"));
}

// USB の状態と数（U キー相当。2026-11-05、実機の試し用）
static void rc_usbinfo(const char *arg) {
    const char *a = arg;
    if (((a[0] == 'A') || (a[0] == 'a')))
        usbkbd_print_info(); // USBINFO ALL: 機器の木と HID
                             // の様子も（2026-11-05、積み残し 28）
    else
        usbkbd_print_usb_state();
    send_line("@SG\tOK\tUSBINFO");
}

// PADPORT [i]: パッドの親ハブのポートをリセット（2026-11-20）
static void rc_padport(const char *arg) {
    const char *a = arg;
    const unsigned idx = parse_uint((&a), 0);
    const bool ok = usbpad_reset_port(idx);
    snprintf(line, sizeof line, "@SG\tOK\tPADPORT %u %s", idx,
             (ok ? "started" : "no"));
    send_line(line);
}

// PADSTAT [i]: パッドの親ハブのポートの状態（2026-11-20）
static void rc_padstat(const char *arg) {
    const char *a = arg;
    const unsigned idx = parse_uint((&a), 0);
    const bool ok = usbpad_port_status(idx);
    snprintf(line, sizeof line, "@SG\tOK\tPADSTAT %u %s", idx,
             (ok ? "started" : "no"));
    send_line(line);
}

// HUBSTAT・HUBRESET・HUBPOWER の共通: <hub> <port> を読み、op を呼んで答える
static void hub_port_cmd(const char *a, const char *name,
                         bool (*op)(unsigned, unsigned)) {
    const unsigned h = parse_uint((&a), 0xFFFFFFFFu);
    const unsigned p = parse_uint((&a), 0xFFFFFFFFu);
    if (((h == 0xFFFFFFFFu) || (p == 0xFFFFFFFFu))) {
        char use[40]; // send_err は line に書くので別の置き場で作る
        snprintf(use, sizeof use, "usage: %s <hub> <port>", name);
        send_err(2, use);
    } else {
        const bool ok = op(h, p);
        snprintf(line, sizeof line, "@SG\tOK\t%s %u %u %s", name, h, p,
                 (ok ? "started" : "no"));
        send_line(line);
    }
}

// HUBSTAT <hub> <port>: ハブのポート状態を番号で直接読む（診断、2026-11-29）
static void rc_hubstat(const char *arg) {
    hub_port_cmd(arg, "HUBSTAT", usbhub_port_status);
}

// HUBRESET <hub> <port>:
// ハブのポートをリセットして列挙をやり直す（診断、2026-11-29）
static void rc_hubreset(const char *arg) {
    hub_port_cmd(arg, "HUBRESET", usbhub_port_reset);
}

// HUBPOWER <hub> <port>: ハブのポートの電源を入れ直す（診断、2026-11-30）
static void rc_hubpower(const char *arg) {
    hub_port_cmd(arg, "HUBPOWER", usbhub_port_power_cycle);
}

// USBHW: 割り込みエンドポイントのハードの状態（切り分け用。2026-11-20）
static void rc_usbhw(const char *arg) {
    (void)arg;
    usbkbd_print_hw();
    send_line("@SG\tOK\tUSBHW");
}

// MSCINFO: USB
// ストレージの台と番地（同じ機器の別の区画かを見分ける。2026-11-08）
static void rc_mscinfo(const char *arg) {
    (void)arg;
    usbmsc_print_info();
    send_line("@SG\tOK\tMSCINFO");
}

// MIDISTAT: USB MIDI の受け口の数（2026-11-15、切り分け用）
static void rc_midistat(const char *arg) {
    (void)arg;
    char st[200];
    midi_usb_host_stat(st, sizeof st);
    snprintf(line, sizeof line, "@SG\tOK\tMIDISTAT\t%s", st);
    send_line(line);
}

// COPYGAP <ms>: 書き込み確定から次のファイルまでの間（切り分け用）
static void rc_copygap(const char *arg) {
    const char *a = arg;
    uint32_t v = 0;
    while ((((*a) >= '0') && ((*a) <= '9')))
        v = (((v * 10u) + (uint32_t)((*(a++)) - '0')));
    fcopy_sync_gap_ms = v;
    snprintf(line, sizeof line, "@SG\tOK\tCOPYGAP\t%lu", (unsigned long)v);
    send_line(line);
}

// USBDEV: 引き受け手のいない機器の構成を出す（& キー相当。2026-11-05）
static void rc_usbdev(const char *arg) {
    (void)arg;
    usbkbd_dump_interfaces(0);
    send_line("@SG\tOK\tUSBDEV");
}

// USBRESTART: USB
// ホストスタックを作り直す（キーボードが戻らないとき。2026-11-08）
static void rc_usbrestart(const char *arg) {
    (void)arg;
    usbkbd_restart();
    send_line("@SG\tOK\tUSBRESTART");
}

// KBDTRACE: キーボードのレポートの記録（割り込みの道と GET_REPORT
// の道。2026-11-16）
static void rc_kbdtrace(const char *arg) {
    (void)arg;
    kbd_trace_dump();
    send_line("@SG\tOK\tKBDTRACE");
}

// KBDPOLL ON|OFF: ハブ越しのロースピードのキーボードを GET_REPORT
// で読むか（比べるため。2026-11-16）
static void rc_kbdpoll(const char *arg) {
    const bool on = ((strstr(arg, "ON") != NULL));
    const bool now = kbd_poll_set(on);
    send_line(
        (on ? (now ? "@SG\tOK\tKBDPOLL ON"
                   : "@SG\tOK\tKBDPOLL ON (no low speed keyboard behind a hub)")
            : "@SG\tOK\tKBDPOLL OFF"));
}

// PADRUMBLE [i] <weak> <strong>: DS3 の振動（weak 0/1、strong 0..255）
static void rc_padrumble(const char *arg) {
    const char *a = arg;
    const unsigned n1 = parse_uint((&a), 0xFFFFFFFFu),
                   n2 = parse_uint((&a), 0xFFFFFFFFu),
                   n3 = parse_uint((&a), 0xFFFFFFFFu);
    unsigned idx = 0, w = 0, st = 0;
    if ((n3 != 0xFFFFFFFFu)) {
        idx = n1;
        w = n2;
        st = n3;
    } else {
        w = (((n1 == 0xFFFFFFFFu) ? 0 : n1));
        st = (((n2 == 0xFFFFFFFFu) ? 0 : n2));
    }
    if ((w > 1u))
        w = 1u;
    if ((st > 255u))
        st = 255u;
    const bool ok = usbpad_rumble(idx, (uint8_t)w, (uint8_t)st);
    snprintf(line, sizeof line, "@SG\tOK\tPADRUMBLE %u %u %u %s", idx, w, st,
             (ok ? "1" : "0"));
    send_line(line);
}

// PADIDLE [i] <n>: パッドへ SET_IDLE（単位 4ms、0 = 変化時のみ）
static void rc_padidle(const char *arg) {
    const char *a = arg;
    const unsigned n1 = parse_uint((&a), 0xFFFFFFFFu),
                   n2 = parse_uint((&a), 0xFFFFFFFFu);
    unsigned idx = 0, v = 0;
    if ((n2 != 0xFFFFFFFFu)) {
        idx = n1;
        v = n2;
    } else {
        v = (((n1 == 0xFFFFFFFFu) ? 0 : n1));
    }
    if ((v > 255u))
        v = 255u;
    usbpad_set_idle(idx, (uint8_t)v);
    snprintf(line, sizeof line, "@SG\tOK\tPADIDLE %u %u", idx, v);
    send_line(line);
}

// PADPROTO [i]: パッドへ SET_PROTOCOL(report)
static void rc_padproto(const char *arg) {
    const char *a = arg;
    const unsigned idx = parse_uint((&a), 0);
    usbpad_set_protocol_report(idx);
    snprintf(line, sizeof line, "@SG\tOK\tPADPROTO %u", idx);
    send_line(line);
}

// PADGET [i]: パッドへ GET_REPORT を 1 回
static void rc_padget(const char *arg) {
    const char *a = arg;
    const unsigned idx = parse_uint((&a), 0);
    usbpad_get_report_once(idx);
    snprintf(line, sizeof line, "@SG\tOK\tPADGET %u", idx);
    send_line(line);
}

// ハブの見張りの張り直しを実機で試す（2026-11-05、積み残し 55）
static void rc_usbhubrearmtest(const char *arg) {
    const char *a = arg;
    unsigned v = 0;
    while ((((*a) >= '0') && ((*a) <= '9'))) {
        v = (((v * 10u) + (unsigned)((*(a++)) - '0')));
        if ((v > 255u))
            v = 255u;
    }
    if (usbfix_hub_rearm_test((uint8_t)v))
        send_line("@SG\tOK\tUSBHUBREARMTEST");
    else
        send_err(2, "no such hub (or not a hub address)");
}

// REPORT ON / OFF: 毎秒の詳細報告（診断用。既定は出さない）
static void rc_report(const char *arg) {
    const char *a = arg;
    const bool on = ((((a[0] == 'O') || (a[0] == 'o')) &&
                      ((a[1] == 'N') || (a[1] == 'n'))));
    app_report_fast(on);
    send_line((on ? "@SG\tOK\tREPORT ON" : "@SG\tOK\tREPORT OFF"));
}

// CORESTAT: core0 余裕度・稼働率・ペア時間
static void rc_corestat(const char *arg) {
    (void)arg;
    // 静的に置く（遠隔コマンドはアプリのタスクの 4KB のスタックで走る）。
    // 2026-12-04 に draw_max を足して 160 では切れた
    static char b[256];
    app_core0_stat_line(b, sizeof b);
    send_line(b);
}

// COUNTS: 表示経路カウンタ（underrun, fifo_stall 等）
static void rc_counts(const char *arg) {
    (void)arg;
    char b[160];
    app_counts_line(b, sizeof b);
    send_line(b);
}

static void rc_rstat(const char *arg) {
    (void)arg;
    snprintf(line, sizeof line, "@SG\tRSTAT\t%d\t%s",
             ((rb_active() || py_active()) ? 1 : 0), rb_last_timing());
    send_line(line);
}

// PYRUN <path>: .py を走らせる（2026-10-30）
static void rc_pyrun(const char *arg) {
    rbfs_st_t st;
    if (((rb_active() || py_active()) || sgx_active()))
        send_err(16, "busy: a program is running");
    else {
        filer_cwd(cwd, sizeof cwd);
        if ((!rb_path_resolve((cwd[0] ? cwd : NULL), arg, abs, sizeof abs)))
            send_err(2, "invalid path");
        else if (rbfs_stat_ex(abs, (&st)))
            send_err(2, "no such file");
        else if (st.is_dir)
            send_err(2, "is a directory");
        else {
            const char *why = NULL;
            if (py_open_file(abs, rb_path_base(abs), st.size, (&why))) {
                filer_begin_language();
                send_line("@SG\tOK\tPYRUN");
            } else
                send_err(4, (why ? why : "could not start"));
        }
    }
}

static void rc_fstate(const char *arg) {
    (void)arg;
    char b[400];
    filer_state(b, sizeof b);
    snprintf(line, sizeof line, "@SG\tFSTATE\t%s", b);
    send_line(line);
}

#if SGNANO_RUBY
// SHOT [dir]: 見えている画面を PNG 保存（ファイラー・SGX・3
// 言語すべて可。2026-11-27）
static void rc_shot(const char *arg) {
    if ((arg && arg[0]))
        snprintf(cwd, sizeof cwd, "%s", arg);
    else
        filer_cwd(cwd, sizeof cwd);
    if (((!cwd[0]) || (!rbfs_writable(cwd))))
        snprintf(cwd, sizeof cwd, "S:/");
    filer_request_shot(cwd);
    send_line("@SG\tOK\tSHOT");
}
#endif

// マウスの生のレポート（2026-11-07）
static void rc_mousedump(const char *arg) {
    (void)arg;
    usbmouse_raw_dump();
    send_line("@SG\tOK\tMOUSEDUMP");
}

#if SGNANO_RUBY
static void rc_join(const char *arg) {
    cmd_split_join(arg, true);
}
#endif

#if SGNANO_RUBY
static void rc_split(const char *arg) {
    cmd_split_join(arg, false);
}
#endif

#if SGNANO_RUBY
// 仮想ドライブの区画 slot が見えているドライブ文字（無ければ '?'）
static char vimg_letter(unsigned slot, const vimg_status_t *st) {
    const uint8_t want_msc = (uint8_t)(USBFAT_VIMG_BASE + slot);
    for (char c = 'A'; (c <= 'Z'); (c++)) {
        filer_drive_t fd;
        if (((filer_drive_lookup(c, (&fd)) && (fd.msc == want_msc)) &&
             ((st->is_cd && (fd.type == FDRV_ISO)) ||
              ((!st->is_cd) && (fd.type == FDRV_FAT_MSC)))))
            return c;
    }
    return '?';
}

static void rc_mount(const char *arg) {
    filer_cwd(cwd, sizeof cwd);
    if ((((!arg) || (!arg[0])) ||
         (!rb_path_resolve((cwd[0] ? cwd : NULL), arg, abs, sizeof abs)))) {
        send_err(2, "invalid path");
    } else {
        char err[96];
        err[0] = 0;
        const int slot = vimg_mount(abs, 0u, err, sizeof err);
        if ((slot < 0)) {
            send_err(5, (err[0] ? err : "mount failed"));
        } else {
            filer_refresh_drives();
            vimg_status_t st;
            char lt = '?';
            if (vimg_get((unsigned)slot, (&st))) {
                lt = vimg_letter((unsigned)slot, (&st));
                snprintf(line, sizeof line, "@SG\tOK\tMOUNT\t%c:\t%s\t%s", lt,
                         (st.is_cd ? "VCD" : "VFD"), vimg_fmt_name(st.fmt));
            } else {
                snprintf(line, sizeof line, "@SG\tOK\tMOUNT");
            }
            send_line(line);
        }
    }
}
#endif

#if SGNANO_RUBY
static void rc_umount(const char *arg) {
    if (((!arg) || (!arg[0]))) {
        send_err(2, "usage: UMOUNT <letter:|ALL>");
    } else if ((((((arg[0] == 'A') || (arg[0] == 'a')) &&
                  ((arg[1] == 'L') || (arg[1] == 'l'))) &&
                 ((arg[2] == 'L') || (arg[2] == 'l'))) &&
                (arg[3] == 0))) {
        vimg_umount_all();
        filer_refresh_drives();
        send_line("@SG\tOK\tUMOUNT");
    } else {
        filer_drive_t fd;
        if (((!filer_drive_lookup(arg[0], (&fd))) ||
             (!USBFAT_IS_VIMG(fd.msc)))) {
            send_err(4, "not a virtual drive");
        } else {
            char err[96];
            err[0] = 0;
            const bool ok = vimg_umount((unsigned)(fd.msc - USBFAT_VIMG_BASE),
                                        err, sizeof err);
            filer_refresh_drives();
            if (ok) {
                send_line("@SG\tOK\tUMOUNT");
            } else {
                send_err(5, (err[0] ? err : "umount failed"));
            }
        }
    }
}
#endif

#if SGNANO_RUBY
static void rc_mounts(const char *arg) {
    (void)arg;
    for (unsigned i = 0u; (i < VIMG_MAX); (i++)) {
        vimg_status_t st;
        if ((!vimg_get(i, (&st)))) {
            continue;
        }
        const char lt = vimg_letter(i, (&st));
        snprintf(line, sizeof line, "@SG\tMOUNT\t%u\t%c:\t%s\t%s\t%s", i, lt,
                 vimg_fmt_name(st.fmt), (st.read_only ? "RO" : "RW"),
                 st.img_path);
        send_line(line);
    }
    send_line("@SG\tOK\tMOUNTS");
}
#endif

// FSEL パス / FCD フォルダ:
// ファイラーの一覧をそこへ（2026-10-31、ファイラーの試しの口。
// あとはキーを送る）
static void fsel_fcd(const char *arg, bool fcd) {
    filer_cwd(cwd, sizeof cwd);
    if ((!rb_path_resolve((cwd[0] ? cwd : NULL), arg, abs, sizeof abs)))
        send_err(2, "invalid path");
    else if (filer_select_path(abs, fcd))
        send_line((fcd ? "@SG\tOK\tFCD" : "@SG\tOK\tFSEL"));
    else
        send_err(4, "the filer is busy or the drive is unknown");
}
static void rc_fsel(const char *arg) {
    fsel_fcd(arg, false);
}
static void rc_fcd(const char *arg) {
    fsel_fcd(arg, true);
}
#if (!SGNANO_RUBY)
static void rc_no_ruby(const char *arg) {
    (void)arg;
    send_err(10, "Ruby support is disabled");
}
#endif

static const rc_entry_t rc_table[] __in_flash("sgremote") = {
    {"PING", rc_ping, 0},
    {"BOARD", rc_board, 0},
    {"PANICTEST", rc_panictest, 0},
    // SRAM・PSRAM のアリーナの一覧をログへ（2026-10-24、切り分け用）
    {"MEM", rc_mem, 0},
    {"MUSICINFO", rc_musicinfo, 0},
    {"DYN", rc_dyn, 0},
    {"MODS", rc_mods, 0},
    {"LRCHECK", rc_lrcheck, 0},
    // 試し: PSRAM を細切れにする（2026-12-05）
    {"PSRAMFRAG", cmd_psram_frag, 0},
    // 試し: SRAM のアリーナの空きを全部取る / 返す（2026-11-13、#78）
    {"SRAMHOG", cmd_sram_hog, 0},
    {"COMPACT", rc_compact, 0},
    {"NET", rc_net, 0},
    {"PYTHON", rc_python, 0},
    {"PYKEY", rc_pykey, 0},
    {"RBRUN", rc_rbrun, 0},
    {"RSTOP", rc_rstop, 0},
    {"FKEY", rc_fkey, 0},
    {"MSCSTUCK", rc_mscstuck, 0},
    {"USBINFO", rc_usbinfo, 0},
    {"PADPORT", rc_padport, 0},
    {"PADSTAT", rc_padstat, 0},
    {"HUBSTAT", rc_hubstat, 0},
    {"HUBRESET", rc_hubreset, 0},
    {"HUBPOWER", rc_hubpower, 0},
    {"USBHW", rc_usbhw, 0},
    {"MSCINFO", rc_mscinfo, 0},
    // USBSYNC A: 書き込みの確定（切り分け用）
    {"USBSYNC", cmd_usbsync, 0},
    // USBRESET A: BOT の立て直し（切り分け用）
    {"USBRESET", cmd_usbreset, 0},
    {"USBREAD", cmd_usbread, 0},
    {"MIDISTAT", rc_midistat, 0},
    {"COPYGAP", rc_copygap, 0},
    {"USBDEV", rc_usbdev, 0},
    {"USBRESTART", rc_usbrestart, 0},
    {"KBDTRACE", rc_kbdtrace, 0},
    {"KBDPOLL", rc_kbdpoll, 0},
    {"PADRUMBLE", rc_padrumble, 0},
    {"PADIDLE", rc_padidle, 0},
    {"PADPROTO", rc_padproto, 0},
    {"PADGET", rc_padget, 0},
    {"USBHUBREARMTEST", rc_usbhubrearmtest, 0},
    {"REPORT", rc_report, 0},
    {"CORESTAT", rc_corestat, 0},
    {"COUNTS", rc_counts, 0},
    {"RSTAT", rc_rstat, 0},
    {"PYRUN", rc_pyrun, 0},
    {"FSTATE", rc_fstate, 0},
#if SGNANO_RUBY
    {"SHOT", rc_shot, 0},
#endif
    // ここから下は SGX が走っている間は断る（2026-10-24）
    // ピンの切り分け（2026-10-29）
    {"GPIOTEST", cmd_gpio_test, RC_IDLE},
    // 音の出力のピンの切り分け（2026-11-07）
    {"AUDCAP", cmd_audcap, RC_IDLE},
    {"MOUSEDUMP", rc_mousedump, RC_IDLE},
    {"CWD", cmd_cwd, RC_IDLE},
    {"FSEL", rc_fsel, RC_IDLE},
    {"FCD", rc_fcd, RC_IDLE},
    {"DRIVES", cmd_drives, RC_IDLE},
    {"SYSFSCK", cmd_sysfsck, RC_IDLE},
#if SGNANO_RUBY
    {"LIST", cmd_list, RC_IDLE},
    {"STAT", cmd_stat, RC_IDLE},
    {"ZPUT", cmd_zput, RC_IDLE},
    {"ZGET", cmd_zget, RC_IDLE},
    {"DEL", cmd_del, RC_IDLE},
    {"REN", cmd_ren, RC_IDLE},
    {"MKDIR", cmd_mkdir, RC_IDLE},
    {"JOIN", rc_join, RC_IDLE},
    {"SPLIT", rc_split, RC_IDLE},
    {"COPY", cmd_copy, RC_IDLE},
    {"MOUNT", rc_mount, RC_IDLE},
    {"UMOUNT", rc_umount, RC_IDLE},
    {"MOUNTS", rc_mounts, RC_IDLE},
#else
    {"LIST", rc_no_ruby, RC_IDLE},
    {"STAT", rc_no_ruby, RC_IDLE},
    {"DEL", rc_no_ruby, RC_IDLE},
    {"REN", rc_no_ruby, RC_IDLE},
    {"MKDIR", rc_no_ruby, RC_IDLE},
#endif
};

static const rc_entry_t *rc_find(const char *cmd) {
    for (unsigned i = 0; (i < (sizeof rc_table / sizeof rc_table[0])); (i++)) {
        if (is_cmd(cmd, rc_table[i].name))
            return (&rc_table[i]);
    }
    return NULL;
}

void sgremote_work(void) {
    const char *cmd;
    bool overflow;
    if ((!sgremote_begin_work((&cmd), (&overflow))))
        return;
    if (overflow)
        send_err(3, "command too long");
    else {
        const rc_entry_t *e = rc_find(cmd);
        if ((sgx_active() && ((!e) || (e->flags & RC_IDLE))))
            send_err(16, "busy: a program is running");
        else if ((!e))
            send_err(1, "unknown command");
        else
            e->fn(cmd_arg(cmd));
    }
    sgremote_end_work();
}
