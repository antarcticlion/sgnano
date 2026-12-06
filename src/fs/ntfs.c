// NTFS の読み出し（2026-10-09）。fsvol.h・fs_int.h を参照。フラッシュ・アプリ時間。
// ブートセクタ: "NTFS    "（+3）、1 セクタのバイト数（+0x0B、512 だけ扱う）、1 クラスタのセクタ数（+0x0D、0x80 より大きければ 2^(256-x)）、
//   $MFT の LCN（+0x30）、MFT のレコードの大きさ（+0x40、負なら 2^-n バイト）、INDX の大きさ（+0x44、同じ）
// MFT のレコード: "FILE"、修正配列（+4 の位置、+6 の数）、最初の属性（+0x14）。属性: 種類（0x10 標準情報、0x20 属性リスト、
//   0x30 ファイル名、0x60 ボリューム名、0x80 データ、0x90 INDEX_ROOT、0xA0 INDEX_ALLOCATION、0xB0 BITMAP、0xFFFFFFFF おしまい）
// データラン: 先頭の 1 バイトの下位 4 ビット = 長さのバイト数、上位 4 ビット = 位置（前からの差、符号つき）のバイト数。位置が 0 バイトなら疎
// ディレクトリ: INDEX_ROOT の項目と、INDEX_ALLOCATION の INDX ブロック（BITMAP で使用中のものだけ）の項目。キーは FILE_NAME
// 【扱わないもの（未対応と出す）】圧縮・暗号化されたファイル、属性リストで $DATA が分かれたファイル、1 セクタが 512 バイトでないもの
#include "fs/fs_int.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "mem/appmem.h"

#define MFT_ROOT 5u

static uint32_t clus_bytes(const fsvol_t *v) {
    return ((FS_SEC << v->clus_shift));
}

// 修正配列を当てる。おかしければ false
static bool fixup(uint8_t *r, unsigned bytes) {
    const unsigned off = fs_rd16((r + 4)), cnt = fs_rd16((r + 6));
    if (((((off + (cnt * 2u)) > bytes) || (cnt == 0)) ||
         (((cnt - 1u) * FS_SEC) > bytes)))
        return false;
    const uint16_t usn = fs_rd16((r + off));
    for (unsigned i = 1; (i < cnt); (i++)) {
        uint8_t *p = (((r + (i * FS_SEC)) - 2u));
        if ((fs_rd16(p) != usn))
            return false;
        p[0] = r[(off + (i * 2u))];
        p[1] = r[((off + (i * 2u)) + 1u)];
    }
    return true;
}

// データランをエクステントへ（クラスタ -> LBA）。n 個まで。最後の VCN + 1（クラスタ数）を返す
static bool runs(const fsvol_t *v, const uint8_t *attr, fs_ext_t *out,
                 unsigned max, unsigned *n) {
    const uint8_t *p = ((attr + fs_rd16((attr + 0x20)))),
                  *end = ((attr + fs_rd32((attr + 4))));
    int64_t lcn = 0;
    *n = 0;
    while (((p < end) && (*p))) {
        const unsigned lb = (((*p) & 15u)), ob = (((*p) >> 4));
        p++;
        if (((((!lb) || (lb > 8u)) || (ob > 8u)) || (((p + lb) + ob) > end)))
            return false;
        uint64_t len = 0;
        for (unsigned i = 0; (i < lb); (i++))
            len |= (((uint64_t)p[i] << (8u * i)));
        p += lb;
        // 【2026-10-17】ずらす前に大きさを確かめる（大きい値をずらすと 64 ビットで回り込み、下の「2TB を越える」の確かめをすり抜けた）
        const uint64_t lim = ((
            0xFFFFFFFFull >>
            v->clus_shift)); // クラスタの数でこれを越えれば、セクタの数が 32 ビットを越える
        if ((len > lim))
            return false;
        fs_ext_t e;
        if (ob) {
            // 位置の差分（符号つき、ob バイト）。符号なしで組んでから符号を広げる（【2026-10-17】ob = 8 のとき 1 << 64、
            // 8 バイト目が 0x80 以上のとき符号つきの左シフトのあふれで、どちらも C では結果が決まらなかった）
            uint64_t u = 0;
            for (unsigned i = 0; (i < ob); (i++))
                u |= (((uint64_t)p[i] << (8u * i)));
            if (((ob < 8u) && (p[(ob - 1u)] & 0x80u)))
                u |= (((~0ull) << (8u * ob)));
            p += ob;
            int64_t nl;
            if (((__builtin_add_overflow(lcn, (int64_t)u, (&nl)) || (nl < 0)) ||
                 ((uint64_t)nl > lim)))
                return false;
            lcn = nl;
            const uint64_t lba =
                ((v->part_lba + ((uint64_t)lcn << v->clus_shift)));
            if (((lba + (len << v->clus_shift)) > 0xFFFFFFFFull))
                return false; // 2TB を越える
            e.lba = (uint32_t)lba;
        } else
            e.lba = FS_SPARSE;
        e.n = (uint32_t)(len << v->clus_shift);
        if (((((*n) && (out[((*n) - 1u)].lba != FS_SPARSE)) &&
              (e.lba != FS_SPARSE)) &&
             ((out[((*n) - 1u)].lba + out[((*n) - 1u)].n) == e.lba)))
            out[((*n) - 1u)].n += e.n;
        else {
            if (((*n) >= max))
                return false;
            out[((*n)++)] = e;
        }
    }
    return true;
}

// エクステントの並びの中のバイト位置 -> LBA（疎・範囲外なら 0）
static uint32_t ext_lba(const fs_ext_t *x, unsigned n, uint64_t byte) {
    uint64_t sec = ((byte / FS_SEC));
    for (unsigned i = 0; (i < n); (i++)) {
        if ((sec < x[i].n))
            return (
                ((x[i].lba == FS_SPARSE) ? 0u : (x[i].lba + (uint32_t)sec)));
        sec -= x[i].n;
    }
    return 0;
}

// MFT のレコードを v->rec へ（修正配列を当てて）。読み出し待ちは 0、壊れていれば -1、読めたら 1
static int read_mft(fsvol_t *v, uint32_t no) {
    const uint32_t lba =
        ext_lba(v->mft_ext, v->n_mft_ext, ((uint64_t)no * v->mft_rec_bytes));
    if ((!lba)) {
        v->err = "NTFS: the MFT record is out of range";
        return -1;
    }
    if ((!fsc_read(v, lba, (v->mft_rec_bytes / FS_SEC), v->rec)))
        return 0;
    if ((memcmp(v->rec, "FILE", 4) || (!fixup(v->rec, v->mft_rec_bytes)))) {
        v->err = "NTFS: broken MFT record";
        return -1;
    }
    return 1;
}

// レコードの中の属性を探す（name = NULL なら名前の無いもの）
static const uint8_t *find_attr(const uint8_t *r, unsigned bytes, uint32_t type,
                                bool unnamed) {
    unsigned off = fs_rd16((r + 0x14));
    while (((off + 16u) <= bytes)) {
        const uint8_t *a = ((r + off));
        const uint32_t t = fs_rd32(a), len = fs_rd32((a + 4));
        if ((((t == 0xFFFFFFFFu) || (len < 16u)) || ((off + len) > bytes)))
            return NULL;
        if (((t == type) && ((!unnamed) || (a[9] == 0))))
            return a;
        off += len;
    }
    return NULL;
}

// ---- 開く ----
static int mount_step(fsvol_t *v) {
    if ((v->cur.phase == 0)) {
        const uint8_t *b = fsc_sector(v, v->part_lba);
        if ((!b))
            return FS_PENDING;
        if (memcmp((b + 3), "NTFS    ", 8)) {
            v->err = "not NTFS";
            return FS_ERR;
        }
        if ((fs_rd16((b + 0x0B)) != FS_SEC)) {
            v->err = "NTFS: only 512-byte sectors";
            return FS_ERR;
        }
        // クラスタあたりのセクタ数（2 のべき乗、128 まで）。0x80 を越える値は 2^(256 - 値)（大きいクラスタ）。
        // 【2026-10-17】2 の何乗かを直接求める（以前は 1u << (256 - 値) を先に作っていて、0x81..0xE0 では 32 以上ずらす
        // ことになり、C では結果が決まらなかった。壊れた・細工されたボリュームで起こり得る）
        const unsigned raw = b[0x0D];
        unsigned sh = 0;
        if ((raw > 0x80u))
            sh = ((256u - raw)); // 1..127
        else
            while (((sh < 8u) && ((1u << sh) < raw)))
                sh++;
        if ((((!raw) || (sh > 7u)) ||
             ((raw <= 0x80u) && ((1u << sh) != raw)))) {
            v->err = "NTFS: bad cluster size";
            return FS_ERR;
        }
        v->clus_shift = sh;
        v->mft_lcn = fs_rd64((b + 0x30));
        v->mftmirr_lcn = fs_rd64((b + 0x38));
        {
            const uint64_t cc = ((fs_rd64((b + 0x28)) >> sh));
            v->clus_count =
                (((cc > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)cc));
        }
        const int8_t mr = (int8_t)b[0x40], ir = (int8_t)b[0x44];
        // 負の値は 2^(-値) バイト。【2026-10-17】-値が 31 を越える（-32..-128）と C では結果が決まらないので、先に断る
        // （下で FS_REC_BYTES までに限っている）
        if (((((mr < -24) || (ir < -24)) || (mr == 0)) || (ir == 0))) {
            v->err = "NTFS: unsupported record size";
            return FS_ERR;
        }
        v->mft_rec_bytes = (((mr > 0) ? ((uint32_t)mr * clus_bytes(v))
                                      : (1u << (unsigned)(-mr))));
        v->idx_rec_bytes = (((ir > 0) ? ((uint32_t)ir * clus_bytes(v))
                                      : (1u << (unsigned)(-ir))));
        if (((((v->mft_rec_bytes < FS_SEC) ||
               (v->mft_rec_bytes > FS_REC_BYTES)) ||
              (v->idx_rec_bytes < FS_SEC)) ||
             (v->idx_rec_bytes > FS_REC_BYTES))) {
            v->err = "NTFS: unsupported record size";
            return FS_ERR;
        }
        if ((!v->mft_ext)) {
            // $MFT の並び（PSRAM）。最初はレコード 0 の位置だけを仮に置く
            v->mft_ext = app_alloc_psram_any((1024u * sizeof(fs_ext_t)), 4,
                                             "ntfs mft runs");
            if ((!v->mft_ext)) {
                v->err = "no memory";
                return FS_ERR;
            }
        }
        const uint64_t lba = ((v->part_lba + (v->mft_lcn << v->clus_shift)));
        if ((lba > 0xFFFFFFF0ull)) {
            v->err = "NTFS: the MFT is beyond 2 TB";
            return FS_ERR;
        }
        v->mft_ext[0].lba = (uint32_t)lba;
        v->mft_ext[0].n = 64u;
        v->n_mft_ext = 1;
        v->cur.phase = 1;
        return FS_MORE;
    }
    if ((v->cur.phase ==
         1)) { // レコード 0（$MFT）の $DATA から、MFT 全体の並び
        const int r = read_mft(v, 0);
        if ((r <= 0))
            return ((r ? FS_ERR : FS_PENDING));
        const uint8_t *d = find_attr(v->rec, v->mft_rec_bytes, 0x80, true);
        if (((!d) || (!d[8]))) {
            v->err = "NTFS: no $MFT data";
            return FS_ERR;
        }
        unsigned n;
        if (((!runs(v, d, v->mft_ext, 1024, (&n))) || (!n))) {
            v->err = "NTFS: bad $MFT runs";
            return FS_ERR;
        }
        v->n_mft_ext = n;
        v->cur.phase = 2;
        return FS_MORE;
    }
    // ボリューム名（$Volume = 3 の 0x60）。無くてもよい
    const int r = read_mft(v, 3);
    if ((!r))
        return FS_PENDING;
    if ((r > 0)) {
        const uint8_t *a = find_attr(v->rec, v->mft_rec_bytes, 0x60, false);
        if ((a && (!a[8])))
            fs_utf16_to_utf8((a + fs_rd16((a + 0x14))),
                             (fs_rd32((a + 0x10)) / 2u), v->label,
                             sizeof v->label);
    }
    v->err = NULL;
    return FS_DONE;
}

static void root(fsvol_t *v, fs_node_t *n) {
    (void)v;
    memset(n, 0, sizeof *n);
    n->a = MFT_ROOT;
    n->dir = 1;
}

// ---- 列挙 ----
// 索引の項目を 1 つ処理する。おしまいの項目なら false
static bool index_entry(fsvol_t *v, const fs_node_t *dir, const uint8_t *e,
                        fs_ent_cb cb, int *stop) {
    const unsigned flags = fs_rd16((e + 12)), klen = fs_rd16((e + 10));
    if ((flags & 2u))
        return false; // おしまい
    if ((klen < 0x42u))
        return true;
    const uint8_t *k = ((e + 16));
    const unsigned ns = k[0x41], nl = k[0x40];
    if ((ns == 2))
        return true; // DOS の 8.3 の名前は出さない（Win32 の名前の組がある）
    const uint32_t no =
        fs_rd32(e); // MFT の番号（下位 48 ビットのうち 32 ビットまで扱う）
    if (((dir->a == MFT_ROOT) && (no < 16u)))
        return true; // $MFT などのシステムのファイル
    fs_node_t n;
    memset((&n), 0, sizeof n);
    n.a = no;
    n.size = fs_rd64((k + 0x30));
    const uint32_t fl = fs_rd32((k + 0x38));
    n.dir = (((fl & 0x10000000u) != 0));
    n.attr =
        (uint8_t)(fl &
                  USBFAT_ATTR_CHANGE); // 索引の項目の写し（$FILE_NAME の印。$STANDARD_INFORMATION と同じに保たれる）
    n.ctime = fs_utc_from_nt(fs_rd64((k + 0x08)));
    n.mtime = fs_utc_from_nt(fs_rd64((k + 0x10)));
    n.atime = fs_utc_from_nt(fs_rd64((k + 0x20)));
    const unsigned ul = fs_utf16_to_utf8((k + 0x42), nl, v->name, FS_NAME_MAX);
    if ((!cb(v, v->name, ul, (&n))))
        *stop = 1;
    return true;
}

// 索引の項目を並べた所（hdr = 索引のヘッダ）の、begin バイト目から先を全部処理する
static void index_entries(fsvol_t *v, const fs_node_t *dir, const uint8_t *hdr,
                          const uint8_t *end, fs_ent_cb cb, int *stop) {
    const uint8_t *e = ((hdr + fs_rd32(hdr))),
                  *last = ((hdr + fs_rd32((hdr + 4))));
    if ((last > end))
        last = end;
    while ((((e + 16u) <= last) && (!(*stop)))) {
        const unsigned len = fs_rd16((e + 8));
        if (((len < 16u) || (!index_entry(v, dir, e, cb, stop))))
            break;
        e += len;
    }
}

// c->phase: 1 = INDEX_ROOT を済ませた（INDX の並びを v->ext に、BITMAP を v->resident に用意した）。c->a = INDX の数、c->b = 次の INDX
static int enum_step(fsvol_t *v, const fs_node_t *dir, fs_cur_t *c,
                     fs_ent_cb cb) {
    int stop = 0;
    if ((!c->phase)) {
        const int r = read_mft(v, dir->a);
        if ((r <= 0))
            return ((r ? FS_ERR : FS_PENDING));
        const uint8_t *ir = find_attr(v->rec, v->mft_rec_bytes, 0x90, false);
        if (((!ir) || ir[8])) {
            v->err = "NTFS: not a directory";
            return FS_ERR;
        }
        const uint8_t *val = ((ir + fs_rd16((ir + 0x14))));
        // INDX の並びと BITMAP を先に用意する（項目を渡す前に。渡したあとで読み出し待ちになっても渡し直さないよう）
        c->a = 0;
        c->b = 0;
        const uint8_t *ia = find_attr(v->rec, v->mft_rec_bytes, 0xA0, false);
        const uint8_t *bm = find_attr(v->rec, v->mft_rec_bytes, 0xB0, false);
        if ((ia && ia[8])) {
            unsigned n;
            if ((!runs(v, ia, v->ext, FS_EXT_MAX, (&n)))) {
                v->err = "NTFS: bad index runs";
                return FS_ERR;
            }
            v->n_ext = n;
            c->a = (uint32_t)(fs_rd64((ia + 0x30)) / v->idx_rec_bytes);
            memset(
                v->resident, 0xFF,
                sizeof v
                    ->resident); // BITMAP が読めなければ全部使用中とみなす（INDX の印で確かめる）
            if ((bm && (!bm[8]))) {
                const unsigned bl = fs_rd32((bm + 0x10));
                memcpy(v->resident, (bm + fs_rd16((bm + 0x14))),
                       ((bl < sizeof v->resident) ? bl : sizeof v->resident));
            }
            if ((c->a > (sizeof v->resident * 8u)))
                c->a = ((sizeof v->resident * 8u));
        }
        index_entries(v, dir, (val + 16), (v->rec + v->mft_rec_bytes), cb,
                      (&stop));
        c->phase = 1;
        if (stop)
            return FS_STOP;
        return FS_MORE;
    }
    while ((c->b < c->a)) {
        if ((!(v->resident[(c->b / 8u)] & (1u << (c->b % 8u))))) {
            c->b++;
            continue;
        } // 使っていない INDX
        const uint32_t lba =
            ext_lba(v->ext, v->n_ext, ((uint64_t)c->b * v->idx_rec_bytes));
        if ((!lba)) {
            c->b++;
            continue;
        }
        if ((!fsc_read(v, lba, (v->idx_rec_bytes / FS_SEC), v->rec)))
            return FS_PENDING;
        c->b++;
        if ((memcmp(v->rec, "INDX", 4) || (!fixup(v->rec, v->idx_rec_bytes))))
            continue; // 壊れた・使っていないブロック
        index_entries(v, dir, (v->rec + 0x18), (v->rec + v->idx_rec_bytes), cb,
                      (&stop));
        if (stop)
            return FS_STOP;
        return FS_MORE; // 1 ブロックずつ（アプリ時間の残りを見るため）
    }
    return FS_DONE;
}

// ---- ファイル ----
static int extents_step(fsvol_t *v, const fs_node_t *f, fs_cur_t *c) {
    (void)c;
    const int r = read_mft(v, f->a);
    if ((r <= 0))
        return ((r ? FS_ERR : FS_PENDING));
    const uint8_t *d = find_attr(v->rec, v->mft_rec_bytes, 0x80, true);
    if ((!d)) {
        v->err = ((
            find_attr(v->rec, v->mft_rec_bytes, 0x20, false)
                ? "NTFS: fragmented file (attribute list) is not supported yet"
                : "NTFS: no data"));
        return FS_ERR;
    }
    fs_node_t *n = (&v->node);
    if ((!d[8])) { // 常駐（小さいファイル）
        const unsigned len = fs_rd32((d + 0x10));
        if ((len > sizeof v->resident)) {
            v->err = "NTFS: resident data too large";
            return FS_ERR;
        }
        memcpy(v->resident, (d + fs_rd16((d + 0x14))), len);
        v->n_resident = len;
        v->is_resident = true;
        n->size = len;
        return FS_DONE;
    }
    const unsigned fl = fs_rd16((d + 12));
    if ((fl & 0x0001u)) {
        v->err = "NTFS: compressed file is not supported";
        return FS_ERR;
    }
    if ((fl & 0x4000u)) {
        v->err = "NTFS: encrypted file is not supported";
        return FS_ERR;
    }
    if ((fs_rd64((d + 0x10)) != 0)) {
        v->err = "NTFS: fragmented file (attribute list) is not supported yet";
        return FS_ERR;
    }
    unsigned cnt;
    if ((!runs(v, d, v->ext, FS_EXT_MAX, (&cnt)))) {
        v->err = "NTFS: bad data runs (or beyond 2 TB)";
        return FS_ERR;
    }
    const uint64_t clusters = ((fs_rd64((d + 0x18)) + 1u)),
                   alloc = ((fs_rd64((d + 0x28)) / clus_bytes(v)));
    if ((clusters < alloc)) {
        v->err = "NTFS: fragmented file (attribute list) is not supported yet";
        return FS_ERR;
    }
    v->n_ext = cnt;
    n->size = fs_rd64((d + 0x30));
    return FS_DONE;
}

#include "ntfs_w.inc"

// 空きクラスタを数える（2026-10-18）: $Bitmap（レコード 6 の $DATA。ビット i = LCN i）の 0 のビット。
// c->phase 0 = $Bitmap の並び（v->ext に LBA の並び）を求める、1 = 1 セクタずつ数える（c->a = 次に見るセクタ）。c->e = 数えた空き
static int free_step(fsvol_t *v, fs_cur_t *c) {
    if ((c->phase == 0)) {
        if (((v->mft_rec_bytes > FS_REC_BYTES) || (!v->ext))) {
            v->err = "NTFS: cannot read $Bitmap";
            return FS_ERR;
        }
        const int r = read_rec(v, 6, v->rec);
        if ((r <= 0))
            return ((r ? FS_ERR : FS_PENDING));
        const uint8_t *d = attr_at(v->rec, v->mft_rec_bytes, 0x80, false);
        unsigned n;
        if (((((!d) || (!d[8])) || (!runs(v, d, v->ext, FS_EXT_MAX, (&n)))) ||
             (!n))) {
            v->err = "NTFS: bad $Bitmap";
            return FS_ERR;
        }
        v->n_ext = n;
        c->phase = 1;
        c->a = 0;
        c->e = 0;
        return FS_MORE;
    }
    const uint32_t per = ((FS_SEC * 8u)),
                   secs = ((((v->clus_count + per) - 1u) / per));
    for (unsigned k = 0; ((k < 8u) && (c->a < secs)); (k++)) {
        const uint32_t lba =
            ext_lba(v->ext, v->n_ext, ((uint64_t)c->a * FS_SEC));
        if ((!lba)) {
            v->err = "NTFS: bad $Bitmap";
            return FS_ERR;
        }
        const uint8_t *sp = fsc_sector(v, lba);
        if ((!sp))
            return FS_PENDING;
        const uint32_t b0 = ((c->a * per)),
                       b1 = ((((b0 + per) < v->clus_count) ? (b0 + per)
                                                           : v->clus_count));
        c->e += fs_count_free_bits(sp, (b1 - b0));
        c->a++;
    }
    return (((c->a >= secs) ? FS_DONE : FS_MORE));
}

const fs_ops_t fs_ntfs_ops = {mount_step,   root,          enum_step,
                              extents_step, nt_write_step, nt_delete_step,
                              nw_end,       free_step};
