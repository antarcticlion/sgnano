// ファイラーの SRAM 側（アプリ時間の外で動くもの）: USB の完了コールバックの受け口と、一覧の並べ替え。
// 動的ロードの区画 filer（SPEC_dynload.md、2026-11-28。長い仕事の振り分け filer_work は区画の外の fwork.c）。
// FB を表示しているあいだにフラッシュのコードを走らせると表示が乱れる（fifo_stall）ので、ここは SRAM に置く。
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "filer/fview.h"
#include "input/isofs.h"
#include "fs/fs_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

filer_list_t fl;

// ログの溜め: アプリ時間の中では UART へ出さない（921600 baud でも 100 文字で約 1ms 待たされ、アプリ時間の窓を越える）。
// 開始後に filer_work が出す（ここは SRAM。書式の文字列も RAM に置いている）
static char logbuf[1024];
static unsigned loglen;
void fio_log(const char *line) {
    const unsigned n = (unsigned)strlen(line);
    if ((((loglen + n) + 1u) >= sizeof logbuf))
        return; // あふれたら捨てる（ログだけのこと）
    memcpy((logbuf + loglen), line, n);
    loglen += n;
    logbuf[(loglen++)] = '\n';
    logbuf[loglen] = 0;
}

void fio_list_done(bool ok, const char *why) {
    (void)why;
    fl.ok = ok;
    fl.busy = false;
    fl.done = true;
}

// ファイルの書き込み（新規作成など、2026-10-09）の完了。USB の完了コールバックから（SRAM）
volatile bool fio_wr_busy, fio_wr_done, fio_wr_ok;
const char *volatile fio_wr_why;
void fio_write_done(bool ok, const char *why) {
    fio_wr_ok = ok;
    fio_wr_why = why;
    fio_wr_busy = false;
    fio_wr_done = true;
}

static int fold(int c) {
    return ((((c >= 'a') && (c <= 'z')) ? (c - 32) : c));
}
static int cmp(uint16_t a, uint16_t b) {
    const usbfat_dirent_t *x = (&fl.lst.ents[a]), *y = (&fl.lst.ents[b]);
    const int dx = (((x->attr & USBFAT_ATTR_DIR) != 0)),
              dy = (((y->attr & USBFAT_ATTR_DIR) != 0));
    if ((dx != dy))
        return ((dy - dx)); // フォルダが先
    const uint8_t *p = (((const uint8_t *)fl.lst.pool + x->name_off)),
                  *q = (((const uint8_t *)fl.lst.pool + y->name_off));
    for (;; (p++), (q++)) {
        const int c = ((fold((*p)) - fold((*q))));
        if (c)
            return c;
        if ((!(*p)))
            return 0;
    }
}

// 並べ替え（シェルソート、間隔は 3h+1）。libc の qsort は SRAM に約 1.6KB 入るのでやめた（2026-10-10）。数百項目で 1ms 弱
static void sort_order(uint16_t *o, unsigned n) {
    unsigned h = 1;
    while ((h < (n / 3u)))
        h = (((3u * h) + 1u));
    for (; h; (h /= 3u))
        for (unsigned i = h; (i < n); (i++)) {
            const uint16_t v = o[i];
            unsigned j = i;
            for (; ((j >= h) && (cmp(o[(j - h)], v) > 0)); (j -= h))
                o[j] = o[(j - h)];
            o[j] = v;
        }
}

// 溜めたログを出す（開始後に毎フレーム。PNG の解読の中の入れ子のループからも）
void filer_log_flush(void) {
    if (loglen) {
        printf("%s", logbuf);
        loglen = 0;
    }
} // fputs は newlib の stdio 一式（約 8KB）を引き込む

// 一覧を読み終えていたら並べ替える（開始後、filer_work から。2026-11-28 に filer_work を fwork.c へ分けた）
void fio_work(void) {
    if ((fl.done &&
         (!fl.sorted))) { // 一覧を読み終えた: 並べ替える（数百項目で 1ms 弱）
        // 置き場を返したあと（Ruby・SGX の画面モード 3〜6 のため、release_bufs）なら並べ替えない。返した直後の 1 周で
        // NULL を読んで HardFault になった（2026-10-31、stress.sgx がモード 3 で書いたあとの一覧の読み直し）
        if ((((fl.ok && fl.order) && fl.lst.ents) && fl.lst.pool)) {
            for (unsigned i = 0; (i < fl.lst.n); (i++))
                fl.order[i] = (uint16_t)i;
            sort_order(fl.order, fl.lst.n);
        }
        fl.sorted = true;
    }
}

// ---- ビュアーの読み出し元（2026-10-05）: FAT（usbfat）か ISO9660（isofs）か exFAT・NTFS（fs、2026-10-09）。ファイラーが開く前に選ぶ ----
// exFAT・NTFS の再開・打ち切りは印を立てるだけ（解読の途中 = アプリ時間の外からも呼ばれるので、フラッシュの fs_* を呼ばない）
static bool src_iso;
static fsvol_t *src_fs;
void fsrc_use_iso(bool on) {
    src_iso = on;
    if (on)
        src_fs = NULL;
}
void fsrc_use_fs(fsvol_t *v) {
    src_fs = v;
    if (v)
        src_iso = false;
}
// 控えたボリュームがまだ開いているか（2026-10-23）。ドライブを替えると fs_open が前のボリュームを閉じるが、控え（src_fs）は一覧を
// 読み終えるまで付け直さない。閉じたあとのメモリを読んで「読み出し中」と見て一覧を読みに行かず、ファイラーが止まった（B: -> C:）。
// 閉じていれば控えを外す（fsrc_resume / fsrc_cancel は書き込むので、なおさら）
static fsvol_t *src_vol(void) {
    if ((src_fs && (!fs_vol_open(src_fs))))
        src_fs = NULL;
    return src_fs;
}
bool fsrc_busy(void) {
    const fsvol_t *v = src_vol();
    return (((usbfat_busy() || isofs_busy()) ||
             (v && ((v->op != OP_NONE) || v->io_on))));
}
bool fsrc_stream(const char *path, const usbfat_stream_t *st, uint32_t chunk) {
    if (src_vol())
        return fs_stream(src_fs, path,
                         st); // 16KB ずつ（FS_STREAM_SECS）。アプリ時間に呼ぶ
    if (src_iso)
        return isofs_stream(path, st); // ISO9660 は 16KB ずつ（isofs の RUN）
    usbfat_chunk_limit = chunk;
    const bool ok = usbfat_stream(path, st);
    usbfat_chunk_limit = 0;
    return ok;
}
void fsrc_resume(void) {
    if (src_vol())
        src_fs->st_resume = true;
    else if (src_iso)
        isofs_stream_resume();
    else
        usbfat_stream_resume();
}
void fsrc_cancel(void) {
    if (src_vol())
        src_fs->st_cancel = true;
    else if (src_iso)
        isofs_stream_cancel();
    else
        usbfat_stream_cancel();
}
