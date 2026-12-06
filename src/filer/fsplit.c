// ファイルの分割と結合（2026-10-24、ユーザー指示）。形は 7-Zip の無圧縮の分割と同じ: name.001, name.002 ... は元のファイルを先頭から
// 切っただけ（頭も何も無い）。結合はつなぐだけ。大きいファイルを ZMODEM（1 つ 4MB まで）で行き来させるため。説明は fsplit.h
//
// 下回りは 1 度に 1 つの操作しかできず、追い書き（あるファイルへ足す）も無いので、出来上がるファイルを 1 本の流し書き（usbfat_write_stream）にし、
// その引き取り（sj_pull）の中で元のファイルのセクタを直に読む（usbfat_stream_side_read。引き取りの中では機器へのコマンドが出ていない）。
// 元のファイルのセクタの並びは、先に usbfat_extents で集めておく（元と出来上がりは同じフォルダ = 同じ機器）。
// 【2026-10-24】exFAT・NTFS も: 並びは fs_extents、出来上がりは fs_write、引き取り（アプリ時間）の中で usbfat_raw_read で機器のセクタを直に読む
// 結合: 出来上がり 1 本 = 元 .001, .002 ... の順。分割: 出来上がり .001, .002 ... = 元のファイルの [k * 大きさ, (k + 1) * 大きさ)
#include "filer/fsplit.h"
#include "filer/filer.h"
#include "input/usbfat.h"
#include "fs/fsvol.h"
#ifndef FSPLIT_HOST // ホスト試験（scripts/host_fat/main.c）は自分で用意する
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "video/vga.h"
#endif
#include <stdio.h>
#include <string.h>

#define SJ_MAX_FILES                                                           \
    999u // 結合する .001 .. .999（分割と同じ。2026-11-16 に 64 から: 65 個目からを黙って捨てて「成功」と返していた）
#define SJ_EXT_MAX 4096u       // 元のファイルのセクタの並び（合わせて）
#define SJ_CHUNK (32u * 1024u) // 1 回に読む（SRAM）
#define SJ_CHUNK_FS                                                            \
    (8u *                                                                      \
     1024u) // exFAT・NTFS のとき（2026-10-24）: NTFS の書き込みの作業場（約 43KB）にも SRAM が要る。32KB では 520 バイト足りなかった

enum { SJ_MOUNT = 1, SJ_EXT, SJ_OUT, SJ_WAIT, SJ_CHAIN, SJ_DONE };
// 鎖つなぎの結合（SJ_CHAIN、2026-11-20、#79）の段: 大きさ -> 部品の項目を消す -> FAT をつなぐ -> 名前（commit）。失敗したら大きさを戻す
enum { CH_SIZE = 1, CH_UNLINK, CH_LINK, CH_RESTORE };

typedef struct {
    uint8_t st;
    bool join, ok, fb_was, op_done, op_ok;
    char letter;
    filer_drive_t drv;
    fsvol_t *vol;         // exFAT・NTFS（2026-10-24）。NULL なら FAT（usbfat）
    uint32_t chunk_bytes; // 受け場の大きさ
    bool vol_ours;        // 自分で開いた（終わったら閉じる）
    char dir[200], base[100], why[80];
    char tbase[16], tpath[320],
        final[320];                 // 一時ファイルと最終名（2026-11-19）
    char bakbase[16], bakpath[320]; // 既存の最終名の退避（commit）
    unsigned retry,
        commit_step; // 【2026-11-28】使っていない tmp_seq を外した（番号は sj_tmp_seq、cppcheck）
    bool has_bak;
    const char *commit_why;
    unsigned nfiles, nout, out_i;
    uint32_t part_size, total, done;
    uint32_t *fsize, *fext0,
        *fextn; // SJ_MAX_FILES ずつ（PSRAM。999 x 12 B は SRAM に置かない）
    uint32_t *ffirst,
        *flast;          // 部品の最初と最後のクラスタ（FAT のとき、鎖つなぎ）
    uint32_t clus_bytes; // 部品のクラスタの大きさ（FAT のとき）
    bool chain;          // 写さずに鎖をつないで結合する（2026-11-20）
    bool any_ro;         // 読み出し専用の部品がある
    uint8_t ch_step;
    unsigned ch_k; // 消している部品（1 = .002）
    const char *ch_why;
    usbfat_extents_t er;
    usbfat_extent_t *
        ext; // PSRAM（引き取りは USB の処理の中から読む: 間は FB を隠している）
    unsigned ext_used;
    // 読む位置
    unsigned sfile;
    uint32_t spos, sleft;
    uint8_t *chunk; // SRAM
    volatile uint32_t c_pos, c_avail, rd_bytes;
    volatile bool reading, rerr;
    const char *op_why;
} sj_job_t;
static sj_job_t *SJ;

bool fsplit_active(void) {
    return ((SJ != NULL));
}
bool fsplit_is_join(void) {
    return (((SJ != NULL) && SJ->join));
}
void fsplit_progress(uint32_t *done, uint32_t *total) {
    *done = ((SJ ? SJ->done : 0));
    *total = ((SJ ? SJ->total : 0));
}

static void sj_rel_name(
    char *out, unsigned n,
    unsigned k) { // ドライブの中のパス。k = 0 は元の名前、1.. は .001 ..
    if (k)
        snprintf(out, n, "%s%s%s.%03u", SJ->dir, (SJ->dir[0] ? "/" : ""),
                 SJ->base, k);
    else
        snprintf(out, n, "%s%s%s", SJ->dir, (SJ->dir[0] ? "/" : ""), SJ->base);
}
static const char *sj_base_of(const char *path) {
    const char *s = strrchr(path, '/');
    return ((s ? (s + 1) : path));
}
static unsigned
    sj_tmp_seq; // 失敗した一時ファイルと名前がぶつからないよう、起動を通して数える
static void sj_tmp_name(void) {
    sj_tmp_seq = (((sj_tmp_seq + 1u) % 100000u));
    snprintf(SJ->tbase, sizeof SJ->tbase, "~SGT%05u.TMP", sj_tmp_seq);
    snprintf(SJ->tpath, sizeof SJ->tpath, "%s%s%s", SJ->dir,
             (SJ->dir[0] ? "/" : ""), SJ->tbase);
}
static void sj_reset_source(bool join, unsigned out_i, uint32_t part_size,
                            uint32_t size) {
    SJ->c_avail = 0;
    SJ->reading = false;
    SJ->rerr = false;
    if (join) {
        SJ->sfile = 0;
        SJ->spos = 0;
        SJ->sleft = SJ->fsize[0];
        SJ->done = 0;
    } else {
        SJ->sfile = 0;
        SJ->spos = ((out_i * part_size));
        SJ->sleft = size;
        SJ->done = ((out_i * part_size));
    }
}
static void sj_select_drive(void) {
    if ((SJ->drv.type == FDRV_FAT_FLOPPY))
        usbfat_use_floppy(true);
    else {
        usbfat_use_msc(SJ->drv.msc);
        usbfat_use_part_lba(SJ->drv.plba);
    }
}
static void sj_op_done(bool ok, const char *why) {
    SJ->op_ok = ok;
    SJ->op_why = why;
    SJ->op_done = true;
}

// ---- 引き取り（USB の処理の中から）----
static void sj_side_done(bool ok, const char *why) {
    (void)why;
    if ((!ok)) {
        SJ->rerr = true;
        SJ->reading = false;
        return;
    }
    SJ->c_pos = 0;
    SJ->c_avail = SJ->rd_bytes;
    SJ->spos += SJ->rd_bytes;
    SJ->sleft -= SJ->rd_bytes;
    SJ->reading = false;
}
static uint32_t sj_pull(uint8_t *dst, uint32_t max) {
    if (SJ->rerr)
        return 0;
    if (SJ->c_avail) {
        const uint32_t n = (((SJ->c_avail < max) ? SJ->c_avail : max));
        memcpy(dst, (SJ->chunk + SJ->c_pos), n);
        SJ->c_pos += n;
        SJ->c_avail -= n;
        SJ->done += n;
        return n;
    }
    if (SJ->reading)
        return 0;
    while ((((!SJ->sleft) && SJ->join) && ((SJ->sfile + 1u) < SJ->nfiles))) {
        SJ->sfile++;
        SJ->spos = 0;
        SJ->sleft = SJ->fsize[SJ->sfile];
    }
    if ((!SJ->sleft))
        return 0;
    uint32_t
        s = ((SJ->spos / 512u)),
        i = SJ->fext0
                [SJ->sfile]; // ファイルの中のセクタ -> 並び（位置は 512 にそろう）
    const uint32_t end = ((SJ->fext0[SJ->sfile] + SJ->fextn[SJ->sfile]));
    while (((i < end) && (s >= SJ->ext[i].secs))) {
        s -= SJ->ext[i].secs;
        i++;
    }
    if ((i >= end)) {
        SJ->rerr = true;
        return 0;
    }
    uint32_t secs = ((SJ->ext[i].secs - s));
    if ((secs > (SJ->chunk_bytes / 512u)))
        secs = ((SJ->chunk_bytes / 512u));
    if (((secs * 512u) > SJ->sleft))
        secs = (((SJ->sleft + 511u) / 512u));
    SJ->rd_bytes = ((((secs * 512u) < SJ->sleft) ? (secs * 512u) : SJ->sleft));
    SJ->reading = true;
    bool started;
    if (SJ->vol) { // exFAT・NTFS: 引き取りはアプリ時間（fs_poll）に呼ばれる。機器のセクタを usbfat でそのまま
        started = (!usbfat_busy());
        if (started) {
            usbfat_use_msc(SJ->drv.msc);
            usbfat_use_part_lba(0);
            started = usbfat_raw_read((SJ->ext[i].lba + s), secs, SJ->chunk,
                                      sj_side_done);
        }
    } else
        started = usbfat_stream_side_read((SJ->ext[i].lba + s), secs, SJ->chunk,
                                          sj_side_done);
    if ((!started))
        SJ->reading = false; // あとで（次の引き取りで）
    return 0;
}

static void sj_finish(bool ok, const char *why);
static void sj_commit_start(void);
static bool dev_busy(void);

// ---- 鎖つなぎの結合（2026-11-20、#79）----
// FAT のドライブで、最後以外の部品がクラスタの大きさの倍数なら、データを写さずに FAT の鎖をつなぐ（数百 MB でも数秒。空きも要らない）。
// 順番は途中で失敗・電源断しても既存の中身を壊さない形: (1) .001 の大きさを合計に（読み出し専用ならここで断られ何も変わらない）
// (2) .002 以降の項目を、鎖を残したまま消す（ここで止まると、持ち主の無い鎖が残る。fsck で回収できる。.001 は大きさが鎖より大きく、
// fsck が大きさを鎖に合わせる） (3) FAT で前の部品の最後のクラスタを次の部品の最初のクラスタへ (4) .001 を元の名前へ（今までの commit）。
// (2) が途中で失敗したら、.001 の大きさを元に戻して知らせる（消した部品は持ち主の無い鎖として残る）
static bool sj_chain_ok(void) {
    if ((((SJ->vol || (SJ->nfiles < 2u)) || (!SJ->clus_bytes)) || SJ->any_ro))
        return false; // exFAT・NTFS はまだ写す。読み出し専用の部品は消せない
    uint64_t sum = 0;
    for (unsigned k = 0; (k < SJ->nfiles); (k++)) {
        const uint32_t z = SJ->fsize[k];
        if ((((!z) || (SJ->ffirst[k] < 2u)) || (SJ->flast[k] < 2u)))
            return false; // 空の部品は鎖が無い
        if ((((k + 1u) < SJ->nfiles) && (z % SJ->clus_bytes)))
            return false; // 途中の部品がクラスタの途中で終わる
        sum += z;
    }
    return ((sum <= 0xFFFFFFFFu));
}
static void sj_chain_fail(const char *why) {
    SJ->ch_why = why;
    if (((SJ->ch_step >= CH_UNLINK) &&
         (SJ->ch_step != CH_RESTORE))) { // 大きさを書き換えてある: 戻す
        char p[320];
        sj_rel_name(p, sizeof p, 1u);
        SJ->ch_step = CH_RESTORE;
        SJ->op_done = false;
        sj_select_drive();
        if (usbfat_set_size(p, SJ->fsize[0], sj_op_done))
            return;
    }
    sj_finish(false, why);
}
static void sj_chain_step(void) {
    if ((SJ->ch_step && (!SJ->op_done)))
        return; // 走っている操作の終わりを待つ
    if (dev_busy())
        return;
    char p[320];
    const bool ok = SJ->op_ok;
    SJ->op_done = false;
    switch (SJ->ch_step) {
    case 0: // (1) 大きさ
        sj_rel_name(p, sizeof p, 1u);
        SJ->ch_step = CH_SIZE;
        sj_select_drive();
        if ((!usbfat_set_size(p, SJ->total, sj_op_done)))
            sj_finish(false, "could not start (the drive is busy)");
        return;
    case CH_SIZE:
        if ((!ok)) {
            sj_finish(false,
                      (SJ->op_why ? SJ->op_why : "could not set the size"));
            return;
        }
        SJ->ch_k = 1u;
        SJ->ch_step = CH_UNLINK;
        goto unlink_next;
    case CH_UNLINK:
        if ((!ok)) {
            sj_chain_fail(
                (SJ->op_why ? SJ->op_why : "could not remove a part"));
            return;
        }
    unlink_next:
        if ((SJ->ch_k <
             SJ->nfiles)) { // (2) .002 から順に項目を消す（鎖は残す）
            sj_rel_name(p, sizeof p, (SJ->ch_k + 1u));
            SJ->ch_k++;
            SJ->done = (uint32_t)(((uint64_t)SJ->total * SJ->ch_k) /
                                  (SJ->nfiles + 1u));
            sj_select_drive();
            if ((!usbfat_unlink(p, sj_op_done))) {
                SJ->op_ok = false;
                SJ->op_why = "could not start (the drive is busy)";
                SJ->op_done = true;
            }
            return;
        }
        SJ->ch_step = CH_LINK;
        sj_select_drive(); // (3) 鎖をつなぐ: from = 前の最後、to = 次の最初
        for (unsigned k = 0; ((k + 1u) < SJ->nfiles); (k++))
            SJ->fext0[k] = SJ->ffirst[(
                k + 1u)]; // to の並びは fext0 を使い回す（もう読まない）
        if ((!usbfat_fat_link(SJ->flast, SJ->fext0, (SJ->nfiles - 1u),
                              sj_op_done)))
            sj_chain_fail("could not start linking");
        return;
    case CH_LINK:
        if ((!ok)) {
            sj_chain_fail(
                (SJ->op_why ? SJ->op_why : "could not link the clusters"));
            return;
        }
        SJ->done = SJ->total;
        sj_rel_name(
            SJ->tpath, sizeof SJ->tpath,
            1u); // (4) .001 を元の名前へ（同じ名前があれば退避してから）
        sj_rel_name(SJ->final, sizeof SJ->final, 0u);
        SJ->st = SJ_WAIT;
        SJ->commit_step = 0;
        sj_commit_start();
        return;
    case CH_RESTORE:
        if ((!ok))
            printf(
                "[fsplit] join %s: could not restore the size of .001 (%s)\n",
                SJ->base, (SJ->op_why ? SJ->op_why : "?"));
        sj_finish(false, (SJ->ch_why ? SJ->ch_why : "failed"));
        return;
    default:
        sj_finish(false, "bad state");
        return;
    }
}

// ---- 始め・終わり ----
static void sj_finish(bool ok, const char *why) {
    SJ->ok = ok;
    if ((!ok))
        snprintf(SJ->why, sizeof SJ->why, "%s", (why ? why : "failed"));
    SJ->st = SJ_DONE;
}
static void sj_bak_name(void) {
    sj_tmp_seq = (((sj_tmp_seq + 1u) % 100000u));
    snprintf(SJ->bakbase, sizeof SJ->bakbase, "~SGB%05u.BAK", sj_tmp_seq);
    snprintf(SJ->bakpath, sizeof SJ->bakpath, "%s%s%s", SJ->dir,
             (SJ->dir[0] ? "/" : ""), SJ->bakbase);
}
static bool sj_start_rename(const char *from, const char *to_base) {
    SJ->op_done = false;
    if (SJ->vol)
        return fs_rename(SJ->vol, from, to_base, sj_op_done);
    sj_select_drive();
    return usbfat_rename(from, to_base, sj_op_done);
}
static bool sj_start_delete(const char *path) {
    SJ->op_done = false;
    if (SJ->vol)
        return fs_delete(SJ->vol, path, sj_op_done);
    sj_select_drive();
    return usbfat_delete(path, sj_op_done);
}
static void sj_commit_done(void) {
    SJ->commit_step = 0;
    SJ->has_bak = false;
    SJ->retry = 0;
    if (((++SJ->out_i) < SJ->nout)) {
        SJ->st = SJ_OUT;
        return;
    }
    sj_finish(true, NULL);
}
static void sj_commit_start(void) {
    sj_bak_name();
    SJ->has_bak = false;
    SJ->commit_step = 1; // 最終名 -> 退避
    if ((!sj_start_rename(SJ->final, SJ->bakbase))) {
        SJ->commit_step = 0;
        sj_finish(false, "could not start the backup rename");
    }
}
static void sj_commit_next(void) {
    switch (SJ->commit_step) {
    case 1: // 退避の結果
        if (SJ->op_ok) {
            SJ->has_bak = true;
            SJ->commit_step = 2;
            if ((!sj_start_rename(SJ->tpath, sj_base_of(SJ->final)))) {
                SJ->commit_step = 4;
                if ((!sj_start_rename(SJ->bakpath, sj_base_of(SJ->final))))
                    sj_finish(false, "rollback failed");
            }
            return;
        }
        if ((SJ->op_why && (strstr(SJ->op_why, "no such file") ||
                            strstr(SJ->op_why, "not found")))) {
            SJ->has_bak = false;
            SJ->commit_step = 2; // 元が無い: そのまま一時ファイルを最終名へ
            if ((!sj_start_rename(SJ->tpath, sj_base_of(SJ->final)))) {
                SJ->commit_step = 0;
                sj_finish(false, "could not rename the temporary file");
            }
            return;
        }
        SJ->commit_step = 0;
        sj_finish(false, (SJ->op_why ? SJ->op_why
                                     : "could not back up the existing file"));
        return;
    case 2: // 一時ファイル -> 最終名の結果
        if (SJ->op_ok) {
            SJ->commit_step = 3;
            if (SJ->has_bak) {
                if ((!sj_start_delete(SJ->bakpath))) {
                    printf("[fsplit] could not delete the backup %s\n",
                           SJ->bakpath);
                    sj_commit_done();
                }
            } else
                sj_commit_done();
            return;
        }
        SJ->commit_why = SJ->op_why;
        SJ->commit_step = 4;
        if (SJ->has_bak) {
            if ((!sj_start_rename(SJ->bakpath, sj_base_of(SJ->final))))
                sj_finish(false, "rollback failed");
        } else {
            SJ->commit_step = 0;
            sj_finish(false,
                      (SJ->op_why ? SJ->op_why
                                  : "could not rename the temporary file"));
        }
        return;
    case 3: // 退避の削除の結果
        if ((!SJ->op_ok))
            printf("[fsplit] could not delete the backup %s (%s)\n",
                   SJ->bakpath, (SJ->op_why ? SJ->op_why : "?"));
        sj_commit_done();
        return;
    case 4: // 退避を戻した結果
        if (SJ->op_ok)
            sj_finish(false,
                      (SJ->commit_why ? SJ->commit_why
                                      : "could not rename the temporary file"));
        else
            sj_finish(false, "rollback failed");
        return;
    default:
        sj_commit_done();
        return;
    }
}
bool fsplit_start(const char *abs, bool join, uint32_t part_size,
                  const char **why) {
    if (SJ) {
        *why = "busy";
        return false;
    }
    if ((((!abs[0]) || (abs[1] != ':')) || (abs[2] != '/'))) {
        *why = "bad path";
        return false;
    }
    filer_drive_t d;
    if (((!filer_drive_lookup(abs[0], (&d))) || (!d.ready))) {
        *why = "no such drive";
        return false;
    }
    if (((((d.type != FDRV_FAT_MSC) && (d.type != FDRV_FAT_FLOPPY)) &&
          (d.type != FDRV_EXFAT)) &&
         (d.type != FDRV_NTFS))) {
        *why = "only on a FAT / exFAT / NTFS drive";
        return false;
    }
    const char *rel = ((abs + 3)), *sl = strrchr(rel, '/');
    const char *name = ((sl ? (sl + 1) : rel));
    const size_t nl = strlen(name);
    if ((join && ((nl < 5u) || strcmp(((name + nl) - 4u), ".001")))) {
        *why = "choose the .001 file";
        return false;
    }
    if (((!join) && ((!part_size) || (part_size % 512u)))) {
        *why = "the part size must be a multiple of 512";
        return false;
    }
    SJ = app_alloc(sizeof *SJ, 4, "split/join");
    if ((!SJ)) {
        *why = "no memory";
        return false;
    }
    memset(SJ, 0, sizeof *SJ);
    SJ->ext = app_alloc_psram_high((SJ_EXT_MAX * sizeof *SJ->ext), 4,
                                   "split/join extents");
    SJ->fsize = app_alloc_psram_high(((SJ_MAX_FILES * 5u) * sizeof(uint32_t)),
                                     4, "split/join files");
    if (SJ->fsize) {
        SJ->fext0 = ((SJ->fsize + SJ_MAX_FILES));
        SJ->fextn = ((SJ->fext0 + SJ_MAX_FILES));
        SJ->ffirst = ((SJ->fextn + SJ_MAX_FILES));
        SJ->flast = ((SJ->ffirst + SJ_MAX_FILES));
    }
    SJ->chunk_bytes =
        ((((d.type == FDRV_EXFAT) || (d.type == FDRV_NTFS)) ? SJ_CHUNK_FS
                                                            : SJ_CHUNK));
    SJ->chunk = vmem_alloc(SJ->chunk_bytes, 4, VMEM_PLANE, "split/join chunk");
    if ((((!SJ->ext) || (!SJ->chunk)) || (!SJ->fsize))) {
        if (SJ->ext)
            app_free_psram(SJ->ext);
        if (SJ->fsize)
            app_free_psram(SJ->fsize);
        if (SJ->chunk)
            vmem_free(SJ->chunk);
        app_free(SJ);
        SJ = NULL;
        *why = "no memory (32KB SRAM)";
        return false;
    }
    SJ->join = join;
    SJ->letter = abs[0];
    SJ->drv = d;
    SJ->part_size = part_size;
    if (((d.type == FDRV_EXFAT) ||
         (d.type ==
          FDRV_NTFS))) { // ファイラーが開いているボリュームならそれを、無ければ 2 つ目の枠に開く
        fsvol_t *v = fs_vol(0);
        if ((!fs_vol_is(v, d.msc, d.plba))) {
            v = fs_vol(1);
            if ((v && (!fs_vol_is(v, d.msc, d.plba)))) {
                fs_close(v);
                v = NULL;
            }
            if ((!v)) {
                v = fs_open(1, d.msc, d.plba,
                            ((d.type == FDRV_EXFAT) ? FSV_EXFAT : FSV_NTFS));
                SJ->vol_ours = ((v != NULL));
            }
        }
        if ((!v)) {
            app_free_psram(SJ->ext);
            vmem_free(SJ->chunk);
            app_free(SJ);
            SJ = NULL;
            *why = "could not open the volume";
            return false;
        }
        SJ->vol = v;
    }
    snprintf(SJ->dir, sizeof SJ->dir, "%.*s", (sl ? (int)(sl - rel) : 0), rel);
    snprintf(SJ->base, sizeof SJ->base, "%.*s", (int)(join ? (nl - 4u) : nl),
             name);
    SJ->fb_was = vga_fb_visible();
    vga_set_fb_visible(
        false); // 間は FB を隠す（USB の処理の中から PSRAM の並びを読む）
    SJ->st = ((SJ->vol ? SJ_MOUNT : SJ_EXT));
    return true;
}
static bool dev_busy(void) {
    return ((SJ->vol ? (fs_busy(SJ->vol) || usbfat_busy()) : usbfat_busy()));
}

// アプリ時間に毎フレーム
void fsplit_app_time(void) {
    if (((!SJ) || (SJ->st == SJ_DONE)))
        return;
    if ((SJ->rerr && (SJ->st == SJ_WAIT))) {
        if (SJ->vol)
            fs_cancel(SJ->vol);
        else
            usbfat_write_cancel();
    } // 読めなかった: 書くのをやめる（終わりは sj_op_done で）
    if ((SJ->st == SJ_MOUNT)) {
        if (fs_error(SJ->vol)) {
            sj_finish(false, fs_error(SJ->vol));
            return;
        }
        if ((!fs_ready(SJ->vol)))
            return;
        SJ->st = SJ_EXT;
    }
    if ((SJ->st == SJ_EXT)) {
        if (SJ->op_done) { // 1 つ集め終えた
            SJ->op_done = false;
            if ((!SJ->op_ok)) {
                if ((((SJ->join && SJ->nfiles) && SJ->op_why) &&
                     ((!strcmp(SJ->op_why, "no such file")) ||
                      (!strcmp(SJ->op_why, "not found")))))
                    goto collected; // FAT は "no such file"、exFAT・NTFS は "not found"   // 次の番号が無い = 終わり
                sj_finish(false, SJ->op_why);
                return;
            }
            if (((SJ->ext_used + SJ->er.n) > SJ_EXT_MAX)) {
                sj_finish(false, "too fragmented");
                return;
            }
            SJ->fsize[SJ->nfiles] = SJ->er.size;
            SJ->fext0[SJ->nfiles] = SJ->ext_used;
            SJ->fextn[SJ->nfiles] = SJ->er.n;
            SJ->ffirst[SJ->nfiles] = SJ->er.first_clus;
            SJ->flast[SJ->nfiles] = SJ->er.last_clus;
            if ((!SJ->nfiles))
                SJ->clus_bytes = SJ->er.clus_bytes;
            if ((SJ->er.attr & 0x01))
                SJ->any_ro =
                    true; // 読み出し専用の部品があれば鎖つなぎにしない（項目を消せない）
            SJ->ext_used += SJ->er.n;
            SJ->total += SJ->er.size;
            if ((SJ->nfiles == SJ_MAX_FILES)) {
                sj_finish(false, "too many parts (999 at most)");
                return;
            } // 上限より多い: 黙って捨てない
            SJ->nfiles++;
            if ((!SJ->join))
                goto collected;
        }
        if (dev_busy())
            return;
        char p[320];
        sj_rel_name(p, sizeof p, (SJ->join ? (SJ->nfiles + 1u) : 0u));
        usbfat_quiet = true;
        bool st;
        if (SJ->vol)
            st = fs_extents(SJ->vol, p, (&SJ->er), (SJ->ext + SJ->ext_used),
                            (SJ_EXT_MAX - SJ->ext_used), sj_op_done);
        else {
            sj_select_drive();
            st = usbfat_extents(p, (&SJ->er), (SJ->ext + SJ->ext_used),
                                (SJ_EXT_MAX - SJ->ext_used), sj_op_done);
        }
        if ((!st)) {
            usbfat_quiet = false;
            sj_finish(false, "could not start (the drive is busy)");
            return;
        }
        usbfat_quiet = false;
        return;
    collected:
        SJ->nout =
            ((SJ->join ? 1u
                       : (((SJ->total + SJ->part_size) - 1u) / SJ->part_size)));
        if (((!SJ->join) && (SJ->nout > 999u))) {
            sj_finish(false, "too many parts");
            return;
        }
        if (((!SJ->join) && (!SJ->total))) {
            sj_finish(false, "the file is empty");
            return;
        }
        SJ->out_i = 0;
        SJ->st = SJ_OUT;
        if ((SJ->join && sj_chain_ok())) { // 写さずに鎖をつなぐ（2026-11-20）
            SJ->chain = true;
            SJ->st = SJ_CHAIN;
            SJ->ch_step = 0;
            printf(
                "[fsplit] join %s: linking %u parts in place (%lu bytes, %lu-byte clusters)\n",
                SJ->base, SJ->nfiles, (unsigned long)SJ->total,
                (unsigned long)SJ->clus_bytes);
        }
    }
    if ((SJ->st == SJ_CHAIN)) {
        sj_chain_step();
        return;
    }
    if ((SJ->st == SJ_OUT)) {
        if (dev_busy())
            return;
        uint32_t size;
        if (SJ->join)
            size = SJ->total;
        else {
            const uint32_t off = ((SJ->out_i * SJ->part_size));
            size = ((((SJ->total - off) < SJ->part_size) ? (SJ->total - off)
                                                         : SJ->part_size));
        }
        sj_reset_source(SJ->join, SJ->out_i, SJ->part_size, size);
        sj_rel_name(SJ->final, sizeof SJ->final,
                    (SJ->join ? 0u : (SJ->out_i + 1u)));
        sj_tmp_name();
        SJ->op_done = false;
        SJ->commit_step = 0;
        SJ->has_bak = false;
        bool st;
        if (SJ->vol)
            st = fs_write(SJ->vol, SJ->tpath, size, sj_pull, sj_op_done);
        else {
            sj_select_drive();
            st = usbfat_write_stream(SJ->tpath, size, sj_pull, sj_op_done);
        }
        if ((!st)) {
            sj_finish(false, "could not start writing");
            return;
        }
        SJ->st = SJ_WAIT;
        return;
    }
    if (((SJ->st == SJ_WAIT) && SJ->op_done)) {
        SJ->op_done = false;
        if (SJ->commit_step) {
            sj_commit_next();
            return;
        }
        if (SJ->rerr) {
            sj_finish(false, "read error");
            return;
        }
        if ((!SJ->op_ok)) { // 書けなかった: 一時ファイルは残し、別名でやり直す
            printf("[fsplit] %s: left %s (%s)\n", (SJ->join ? "join" : "split"),
                   SJ->tpath, (SJ->op_why ? SJ->op_why : "write failed"));
            if ((SJ->retry < 2u)) {
                SJ->retry++;
                SJ->st = SJ_OUT;
                return;
            }
            sj_finish(false, (SJ->op_why ? SJ->op_why : "write failed"));
            return;
        }
        sj_commit_start(); // 書けた: 最終名を退避 -> rename -> 退避を削除
        return;
    }
}

static bool sj_last_ok;
static unsigned sj_last_parts;
static char sj_last_msg[100];
void fsplit_last(bool *ok, unsigned *parts, char *msg, unsigned n) {
    *ok = sj_last_ok;
    *parts = sj_last_parts;
    snprintf(msg, n, "%s", sj_last_msg);
}
bool fsplit_result(bool *ok, char *msg, unsigned n) {
    if (((!SJ) || (SJ->st != SJ_DONE)))
        return false;
    *ok = SJ->ok;
    if (SJ->ok) {
        if (SJ->join)
            snprintf(msg, n, "join: %s (%lu bytes)", SJ->base,
                     (unsigned long)SJ->total);
        else
            snprintf(msg, n, "split %s into %u parts (%lu bytes each)",
                     SJ->base, SJ->nout, (unsigned long)SJ->part_size);
    } else
        snprintf(msg, n, "%s %s: %s", (SJ->join ? "join" : "split"), SJ->base,
                 SJ->why);
    sj_last_ok = SJ->ok;
    sj_last_parts = ((SJ->join ? SJ->nfiles : SJ->nout));
    snprintf(sj_last_msg, sizeof sj_last_msg, "%s", (SJ->ok ? "" : SJ->why));
    if (SJ->fb_was)
        vga_set_fb_visible(true);
    if (SJ->vol_ours)
        fs_close(SJ->vol);
    app_free_psram(SJ->ext);
    app_free_psram(SJ->fsize);
    vmem_free(SJ->chunk);
    app_free(SJ);
    SJ = NULL;
    return true;
}
