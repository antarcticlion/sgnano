// exFAT の読み出し（2026-10-09）。fsvol.h・fs_int.h を参照。フラッシュ・アプリ時間。
// ブートセクタ: "EXFAT   "（+3）、FatOffset（+0x50）、ClusterHeapOffset（+0x58）、ClusterCount（+0x5C）、ルートのクラスタ（+0x60）、
//   BytesPerSectorShift（+0x6C、9 だけ扱う）、SectorsPerClusterShift（+0x6D）
// ディレクトリ: 32 バイトの項目。ファイル 1 つは組（85h File -> C0h Stream Extension -> C1h File Name x n）。最上位ビットが 0 なら
//   未使用・消した項目、00h でおしまい。83h はボリュームラベル
// ファイルの中身: Stream Extension の NoFatChain（flags bit1）が立っていれば連続、無ければ FAT（4 バイト）をたどる
#include "fs/fs_int.h"
#include "mem/appmem.h"

#include <stddef.h>
#include <string.h>

#define EOC 0xFFFFFFF8u

static uint32_t clus_bytes(const fsvol_t *v) {
    return ((FS_SEC << v->clus_shift));
}
static uint32_t clus_lba(const fsvol_t *v, uint32_t c) {
    return ((v->heap_lba + ((c - 2u) << v->clus_shift)));
}

// FAT の次のクラスタ。読み出し待ちなら false
static bool fat_next(fsvol_t *v, uint32_t c, uint32_t *next) {
    const uint8_t *s = fsc_sector(v, (v->fat_lba + ((c * 4u) / FS_SEC)));
    if ((!s))
        return false;
    *next = fs_rd32((s + ((c * 4u) % FS_SEC)));
    return true;
}

// ---- 開く ----
static int mount_step(fsvol_t *v) {
    if ((v->cur.phase == 0)) {
        const uint8_t *b = fsc_sector(v, v->part_lba);
        if ((!b))
            return FS_PENDING;
        if (memcmp((b + 3), "EXFAT   ", 8)) {
            v->err = "not exFAT";
            return FS_ERR;
        }
        if ((b[0x6C] != 9)) {
            v->err = "exFAT: only 512-byte sectors";
            return FS_ERR;
        }
        v->clus_shift = b[0x6D];
        if ((v->clus_shift > 16)) {
            v->err = "exFAT: clusters too large";
            return FS_ERR;
        } // 32MB まで
        v->fat_lba = ((v->part_lba + fs_rd32((b + 0x50))));
        v->heap_lba = ((v->part_lba + fs_rd32((b + 0x58))));
        v->clus_count = fs_rd32((b + 0x5C));
        v->root_clus = fs_rd32((b + 0x60));
        v->cur.phase = 1;
        return FS_MORE;
    }
    // ボリュームラベル（83h）・割り当てのビットマップ（81h）・大文字表（82h）。ルートの最初のセクタにある（mkfs も Windows も
    // ここに置く）。ビットマップと大文字表が無ければ書き込まない（fs_writable）
    const uint8_t *s = fsc_sector(v, clus_lba(v, v->root_clus));
    if ((!s))
        return FS_PENDING;
    for (unsigned o = 0; (o < FS_SEC); (o += 32u)) {
        if ((s[o] == 0x83))
            fs_utf16_to_utf8(((s + o) + 2u),
                             ((s[(o + 1)] > 11) ? 11u : s[(o + 1)]), v->label,
                             sizeof v->label);
        if (((s[o] == 0x81) && (!(s[(o + 1)] & 1u)))) {
            v->bm_clus = fs_rd32(((s + o) + 20u));
            v->bm_bytes = (uint32_t)fs_rd64(((s + o) + 24u));
        } // 1 つ目の FAT の分
        if ((s[o] == 0x82)) {
            v->up_clus = fs_rd32(((s + o) + 20u));
            v->up_bytes = (uint32_t)fs_rd64(((s + o) + 24u));
        }
        if ((s[o] == 0x00))
            break;
    }
    if (((v->bm_bytes < ((v->clus_count + 7u) / 8u)) ||
         (v->up_bytes > ((65536u * 2u) + 64u))))
        v->bm_clus = ((v->up_clus = 0)); // 合わない: 書かない
    return FS_DONE;
}

static void root(fsvol_t *v, fs_node_t *n) {
    memset(n, 0, sizeof *n);
    n->a = v->root_clus;
    n->dir = 1; // ent_clus = 0: ルート（大きさの項目を持たない）
}

// ---- 列挙 ----
// 位置: c->a = クラスタ、c->b = クラスタの中のバイト位置、c->e = 先頭からのバイト数（大きさの分かるディレクトリ用）
// c->b がクラスタの大きさに達したら「次のクラスタへ移る」段（項目を処理したあと、読み出し待ちでも二度処理しないよう分ける）
static bool advance_pos(fsvol_t *v, const fs_node_t *dir, uint32_t *clus,
                        uint32_t *off, int *pending) {
    *off += 32u;
    if (((*off) < clus_bytes(v)))
        return true;
    uint32_t next;
    if (dir->b)
        next = (((*clus) + 1u)); // NoFatChain: 続き
    else if ((!fat_next(v, (*clus), (&next)))) {
        *pending = 1;
        return false;
    }
    *clus = next;
    *off = 0;
    return true;
}

static int enum_step(fsvol_t *v, const fs_node_t *dir, fs_cur_t *c,
                     fs_ent_cb cb) {
    if ((!c->phase)) {
        c->a = dir->a;
        c->b = 0;
        c->e = 0;
        c->phase = 1;
    }
    for (unsigned done = 0; (done < 32u); (done++)) {
        if ((c->b >= clus_bytes(v))) { // 次のクラスタへ
            uint32_t next;
            if (dir->b)
                next = ((c->a + 1u));
            else if ((!fat_next(v, c->a, (&next))))
                return FS_PENDING;
            c->a = next;
            c->b = 0;
        }
        if (((c->a < 2u) || (c->a >= EOC)))
            return FS_DONE;
        if ((dir->size && (c->e >= dir->size)))
            return FS_DONE;
        const uint8_t *s = fsc_sector(v, (clus_lba(v, c->a) + (c->b / FS_SEC)));
        if ((!s))
            return FS_PENDING;
        const uint8_t *e = ((s + (c->b % FS_SEC)));
        const uint8_t type = e[0];
        if ((type == 0x00))
            return FS_DONE;
        unsigned take = 1;
        if ((type == 0x85)) { // ファイルの組を集める（クラスタをまたいでよい）
            const unsigned sc = e[1];
            const uint32_t set_clus = c->a, set_off = c->b;
            if (((sc < 2u) || (sc > 18u))) {
                take = 1;
                goto next;
            }
            // 組と名前はボリュームの作業領域（v->rec、4KB。exFAT ではほかに使わない）に置く。スタックに置くと 1.2KB になり、
            // core0 のスタック（4KB）があふれて、すぐ下の core1 のスタックを壊した（描画が止まった。2026-10-09）
            uint8_t (*set)[32] = (uint8_t (*)[32])(void *)v->rec;
            memcpy(set[0], e, 32);
            uint32_t tc = c->a, to = c->b;
            for (unsigned k = 1; (k <= sc); (k++)) {
                int pending = 0;
                if ((!advance_pos(v, dir, (&tc), (&to), (&pending))))
                    return FS_PENDING; // まだ何も渡していないのでやり直せる
                const uint8_t *t =
                    fsc_sector(v, (clus_lba(v, tc) + (to / FS_SEC)));
                if ((!t))
                    return FS_PENDING;
                memcpy(set[k], (t + (to % FS_SEC)), 32);
            }
            take = ((sc + 1u));
            if ((set[1][0] != 0xC0)) {
                c->a = tc;
                c->b = ((to + 32u));
                c->e += ((take * 32u));
                continue;
            } // 壊れた組: 読み飛ばす
            {
                fs_node_t n;
                memset((&n), 0, sizeof n);
                n.dir = (((fs_rd16((set[0] + 4)) & 0x10u) != 0));
                n.a = fs_rd32((set[1] + 0x14));
                n.b = (((set[1][1] & 0x02u) != 0));
                n.size = fs_rd64((set[1] + 0x18));
                n.attr = (uint8_t)fs_rd16((set[0] + 4));
                n.ctime = fs_utc_from_dos(fs_rd32((set[0] + 8)),
                                          fs_exfat_off_min(set[0][22]));
                n.mtime = fs_utc_from_dos(fs_rd32((set[0] + 12)),
                                          fs_exfat_off_min(set[0][23]));
                n.atime = fs_utc_from_dos(fs_rd32((set[0] + 16)),
                                          fs_exfat_off_min(set[0][24]));
                if ((n.ctime && (set[0][20] >= 100u)))
                    n.ctime++; // 10ms 単位の端数（1 秒まで）
                if ((n.mtime && (set[0][21] >= 100u)))
                    n.mtime++;
                n.ent_clus = set_clus;
                n.ent_off = set_off;
                n.ent_nofat = (uint8_t)dir->b;
                unsigned nl = set[1][3], len = 0;
                uint8_t *u16 =
                    ((v->rec +
                      (19u * 32u))); // 名前（UTF-16、510 バイト）も作業領域に
                for (unsigned k = 2; ((k <= sc) && nl); (k++)) {
                    if ((set[k][0] != 0xC1))
                        break;
                    const unsigned m = (((nl < 15u) ? nl : 15u));
                    memcpy((u16 + (len * 2u)), (set[k] + 2), (m * 2u));
                    len += m;
                    nl -= m;
                }
                const unsigned ul =
                    fs_utf16_to_utf8(u16, len, v->name, FS_NAME_MAX);
                // 組の最後の項目（tc, to）の次へ進める。クラスタの境なら、次の周の頭で次のクラスタへ移る（読み出し待ちでも渡し直さない）
                c->a = tc;
                c->b = ((to + 32u));
                c->e += ((take * 32u));
                if ((!cb(v, v->name, ul, (&n))))
                    return FS_STOP;
                continue;
            }
        }
    next:
        c->b += ((32u * take));
        c->e +=
            ((32u *
              take)); // 1 項目（クラスタの境なら、次の周の頭で次のクラスタへ）
    }
    return FS_MORE;
}

// ---- ファイルのエクステント ----
static int extents_step(fsvol_t *v, const fs_node_t *f, fs_cur_t *c) {
    const uint32_t cb = clus_bytes(v);
    const uint32_t clusters = (uint32_t)(((f->size + cb) - 1u) / cb);
    if ((!clusters)) {
        v->n_ext = 0;
        return FS_DONE;
    }
    if (((f->a < 2u) || (f->a >= EOC))) {
        v->err = "exFAT: bad first cluster";
        return FS_ERR;
    }
    if (f->b) { // 連続
        v->ext[0].lba = clus_lba(v, f->a);
        v->ext[0].n = ((clusters << v->clus_shift));
        v->n_ext = 1;
        return FS_DONE;
    }
    if ((!c->phase)) {
        c->a = f->a;
        c->b = 0;
        c->phase = 1;
        v->n_ext = 0;
    } // c->a = いまのクラスタ、c->b = 済んだクラスタ数
    for (unsigned k = 0; (k < 256u); (k++)) {
        if ((c->b >= clusters))
            return FS_DONE;
        if (((c->a < 2u) || (c->a >= EOC))) {
            v->err = "exFAT: the cluster chain is shorter than the file";
            return FS_ERR;
        }
        const uint32_t lba = clus_lba(v, c->a);
        fs_ext_t *last = ((v->n_ext ? (&v->ext[(v->n_ext - 1u)]) : NULL));
        if (((c->b + 1u) <
             clusters)) { // 次を先に引く（読み出し待ちなら、このクラスタはまだ数えない）
            uint32_t next;
            if ((!fat_next(v, c->a, (&next))))
                return FS_PENDING;
            if ((last && ((last->lba + last->n) == lba)))
                last->n += ((1u << v->clus_shift));
            else {
                if ((v->n_ext >= FS_EXT_MAX)) {
                    v->err = "exFAT: the file is too fragmented";
                    return FS_ERR;
                }
                v->ext[v->n_ext].lba = lba;
                v->ext[v->n_ext].n = ((1u << v->clus_shift));
                v->n_ext++;
            }
            c->a = next;
        } else {
            if ((last && ((last->lba + last->n) == lba)))
                last->n += ((1u << v->clus_shift));
            else {
                if ((v->n_ext >= FS_EXT_MAX)) {
                    v->err = "exFAT: the file is too fragmented";
                    return FS_ERR;
                }
                v->ext[v->n_ext].lba = lba;
                v->ext[v->n_ext].n = ((1u << v->clus_shift));
                v->n_ext++;
            }
        }
        c->b++;
    }
    return FS_MORE;
}

#include "exfat_w.inc"

// 空きクラスタを数える（2026-10-18）: 割り当てのビットマップ（ビット i = クラスタ i + 2）の 0 のビット。1 回に 8 セクタ（キャッシュの 1 ブロック）まで。
// c->a = 次に見るセクタ、c->e = 数えた空き
static int free_step(fsvol_t *v, fs_cur_t *c) {
    if ((!v->bm_clus)) {
        v->err = "exFAT: no allocation bitmap";
        return FS_ERR;
    }
    const uint32_t per = ((FS_SEC * 8u)),
                   secs = ((((v->clus_count + per) - 1u) / per));
    for (unsigned k = 0; ((k < 8u) && (c->a < secs)); (k++)) {
        const uint8_t *sp = fsc_sector(v, bm_lba(v, (c->a * per)));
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

const fs_ops_t fs_exfat_ops = {mount_step, root,        enum_step, extents_step,
                               write_step, delete_step, write_end, free_step};
