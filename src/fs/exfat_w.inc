// exFAT の書き込み・消す（2026-10-09）。exfat.c に取り込む。フラッシュ・アプリ時間（fs_poll の step から）。
//
// 【書く順番】途中で止まっても（抜かれても）既存のファイルを壊さない（FAT の usbfat_write.inc と同じ考え）:
//   書く: 1. 大文字表を引いて名前のハッシュを作る（名前の文字の分だけ）
//         2. 親のディレクトリを調べる: 同じ名前の組と、空き項目の並び。足りなければディレクトリを 1 クラスタ伸ばして調べ直す
//         3. 空きクラスタを集める（ビットマップを読むだけ。まず 1 続きを探し、無ければ飛び飛びに集める）
//         4. データを書く（まだどこからも指されていないクラスタへ）
//         5. 飛び飛びなら FAT の鎖を書く（1 続きなら NoFatChain にして FAT は使わない）
//         6. ビットマップを立てる
//         7. 項目の組を書く（ここで初めて見える。置き換えなら同じ場所を書き換える。後ろのセクタから書き、85h のセクタを最後に）
//         8. 置き換えなら、古いクラスタをビットマップで返す
//   消す: 項目の組の InUse を下ろす（85h のセクタから）-> クラスタをビットマップで返す。フォルダは中が空のときだけ
//   フォルダを作る（2026-10-11）: 書くと同じ。中身は 0 で埋めた 1 クラスタ（exFAT のフォルダは . と .. を持たない）、属性はフォルダ
//   名前を変える（2026-10-11）: 古い組を写す -> 新しい名前で空きを探す（足りなければディレクトリを伸ばす）-> 新しい組を書く
//         （項目の数が同じなら同じ場所を書き換える）-> 古い組の InUse を下ろす。途中で止まると両方の名前が同じクラスタを指すことがある
//         （見えなくなるよりよい。chkdsk が直す）
//   ディレクトリを伸ばす: クラスタを取る -> 0 で埋める -> 鎖につなぐ（NoFatChain で隣でなければ鎖を書いて印を下ろす）
//         -> ビットマップを立てる -> 親の項目の大きさ（と印）を書き直す（ルートは大きさを持たない）
// 途中で止まると、ビットマップで使用中なのにどこからも指されないクラスタが残るだけ（chkdsk / fsck.exfat が回収する）。
// 【決めごと】日時は操作を始めたときの時計（v->w_stamp、src/fs/fstime.h）を日本時間で、時差の印（+9:00）も付けて書く。置き換えでは作った日時を
// 残し、アーカイブの印を立てる。ブートセクタの PercentInUse と VolumeDirty は触らない。
// 【属性（2026-10-16）】読み出し専用の印の付いたものは、置き換え・消す・名前の変更を断る。属性を変える: 組を読み、85h の属性を書き換えて
// チェックサムを作り直し、同じ場所へ書き戻す。
// ビットマップと大文字表は 1 続きのクラスタにあるものとする（mkfs.exfat も Windows もそう置く）。
// 1 つの読み書きが終わるまで次の段へ進まない（xw->sec・xw->buf を USB が読んでいる間に書き換えないため）。

#define XW_ENTS  19u                    // 項目の組の最大（85h + C0h + C1h x 17）
#define XW_BUF   (FS_STREAM_SECS * FS_SEC)

enum { W_UPCASE, W_SCAN, W_EXT_ALLOC, W_EXT_ZERO, W_EXT_WALK, W_EXT_FAT, W_EXT_BITMAP, W_EXT_LOCATE, W_EXT_LOAD, W_EXT_PUT,
       W_ALLOC, W_DATA, W_FAT, W_BITMAP, W_LOCATE, W_SET, W_OLDCHAIN, W_OLDFREE, W_FIN };
enum { D_SCAN = 100, D_EMPTY, D_LOCATE, D_CLEAR, D_CHAIN, D_FREE, D_FIN };
enum { R_SCAN_OLD = 200, R_LOC_OLD, R_LOAD_OLD, R_UPCASE, R_SCAN_NEW, R_LOC_NEW, R_PUT_NEW, R_LOC_CLR, R_CLR };
enum { A_SCAN = 300, A_LOC, A_LOAD, A_PUT };

typedef struct {
    int      ph;
    bool     init;
    uint16_t u16[255], up[255];         // 名前（UTF-16）と、その大文字
    unsigned nch, need;                 // 文字の数、項目の数
    uint32_t ut_byte, ut_ch; bool ut_skip;   // 大文字表を引く位置
    // 親のディレクトリを調べる
    uint32_t sc_clus, sc_off; uint64_t sc_bytes;
    uint32_t fr_clus, fr_off; unsigned fr_len;
    bool     have_run; uint32_t run_clus, run_off;
    bool     exists; uint32_t ex_clus, ex_off; unsigned ex_n; uint32_t ex_first; uint8_t ex_nofat, ex_dir; uint64_t ex_size;
    uint8_t  ex_attr, ex_c10, ex_coff; uint32_t ex_cts;   // 見つけた組の属性と、作った日時（置き換えで残す）
    unsigned grown;
    int      scan_ph;                   // ディレクトリを伸ばしたあと戻る段（W_SCAN・R_SCAN_NEW）
    // 名前の変更: 古い組
    uint32_t o_clus, o_off; unsigned o_n; bool inplace;
    uint8_t  oset[XW_ENTS][32];
    // 項目の組の場所と中身
    uint32_t lc_clus, lc_off; unsigned lc_k, lc_n; uint8_t lc_nofat;
    uint32_t lba[XW_ENTS]; uint16_t off[XW_ENTS];
    uint8_t  set[XW_ENTS][32];
    unsigned put_k;
    // 空きクラスタを集める（結果はクラスタの並び。v->ext に lba = 先頭のクラスタ、n = クラスタ数で入れる）
    uint32_t need_clus, al_bit, al_got, al_run, al_len; uint8_t al_pass;
    // ディレクトリを伸ばす
    uint32_t nclus, walk, wk, zsub;
    // データ
    uint32_t fill, ds; unsigned di; uint64_t done_bytes;
    // 鎖・ビットマップを書く位置
    unsigned ri; uint32_t rk;
    uint8_t  sec[FS_SEC];
    uint8_t  buf[XW_BUF];
} xw_t;

static bool is_eoc(uint32_t c) { return c < 2u || c >= EOC; }
static uint32_t bm_lba(const fsvol_t *v, uint32_t bit) { return clus_lba(v, v->bm_clus) + bit / (FS_SEC * 8u); }

// 1 項目ぶん進める（クラスタの境では次のクラスタへ）。FAT の読み出し待ちなら false
static bool step32(fsvol_t *v, bool nofat, uint32_t *clus, uint32_t *off) {
    uint32_t o = *off + 32u, c = *clus;
    if (o >= clus_bytes(v)) {
        if (nofat) c++;
        else if (!fat_next(v, c, &c)) return false;
        o = 0;
    }
    *clus = c; *off = o;
    return true;
}

// ---- 空きクラスタを集める ----
static int alloc_step(fsvol_t *v, xw_t *x) {
    for (unsigned guard = 0; guard < 8u; guard++) {         // 1 段で最大 8 セクタ（3.2 万クラスタ）
        if (x->al_bit >= v->clus_count) {
            if (x->al_pass == 0) { x->al_pass = 1; x->al_bit = 0; x->al_got = 0; v->n_ext = 0; continue; }   // 1 続きが無い: 飛び飛びに
            v->err = "the disk is full"; return FS_ERR;
        }
        const uint8_t *s = fsc_sector(v, bm_lba(v, x->al_bit));
        if (!s) return FS_PENDING;
        const uint32_t per = FS_SEC * 8u;
        uint32_t end = (x->al_bit / per + 1u) * per;
        if (end > v->clus_count) end = v->clus_count;
        for (uint32_t b = x->al_bit; b < end; b++) {
            const unsigned byte = (b % per) / 8u;
            if ((b & 7u) == 0 && s[byte] == 0xFFu && b + 8u <= end) { b += 7u; if (!x->al_pass) x->al_len = 0; continue; }   // 8 個とも使用中
            const bool used = (s[byte] >> (b & 7u)) & 1u;
            if (x->al_pass == 0) {
                if (used) { x->al_len = 0; continue; }
                if (!x->al_len) x->al_run = b;
                if (++x->al_len == x->need_clus) { v->ext[0].lba = x->al_run + 2u; v->ext[0].n = x->need_clus; v->n_ext = 1; return FS_DONE; }
            } else {
                if (used) continue;
                fs_ext_t *last = v->n_ext ? &v->ext[v->n_ext - 1u] : NULL;
                if (last && last->lba + last->n == b + 2u) last->n++;
                else {
                    if (v->n_ext >= FS_EXT_MAX) { v->err = "exFAT: the free space is too fragmented"; return FS_ERR; }
                    v->ext[v->n_ext].lba = b + 2u; v->ext[v->n_ext].n = 1u; v->n_ext++;
                }
                if (++x->al_got == x->need_clus) return FS_DONE;
            }
        }
        x->al_bit = end;
    }
    return FS_MORE;
}
static void alloc_begin(xw_t *x, uint32_t need) { x->need_clus = need; x->al_bit = 0; x->al_pass = 0; x->al_len = 0; x->al_got = 0; }

// ---- ビットマップ・FAT を書く（v->ext のクラスタの並び）----
static int bitmap_step(fsvol_t *v, xw_t *x, bool set) {
    if (x->ri >= v->n_ext) return FS_DONE;
    const uint32_t per = FS_SEC * 8u;
    const uint32_t bit0 = v->ext[x->ri].lba - 2u + x->rk, lba = bm_lba(v, bit0);
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return FS_PENDING;
    memcpy(x->sec, s, FS_SEC);
    unsigned ri = x->ri; uint32_t rk = x->rk;
    while (ri < v->n_ext) {                                 // 同じセクタに入る分をまとめて
        const uint32_t bit = v->ext[ri].lba - 2u + rk;
        if (bit / per != bit0 / per) break;
        if (set) x->sec[(bit % per) / 8u] |= (uint8_t)(1u << (bit & 7u));
        else     x->sec[(bit % per) / 8u] &= (uint8_t)~(1u << (bit & 7u));
        if (++rk >= v->ext[ri].n) { ri++; rk = 0; }
    }
    if (!fsc_write(v, lba, 1, x->sec)) return FS_PENDING;
    x->ri = ri; x->rk = rk;
    return FS_PENDING;                                      // 書き終わるのを待つ
}

static int fat_step(fsvol_t *v, xw_t *x) {                 // 並びを 1 本の鎖にする（最後は EOC）
    if (x->ri >= v->n_ext) return FS_DONE;
    const uint32_t c0 = v->ext[x->ri].lba + x->rk, lba = v->fat_lba + (c0 * 4u) / FS_SEC;
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return FS_PENDING;
    memcpy(x->sec, s, FS_SEC);
    unsigned ri = x->ri; uint32_t rk = x->rk;
    while (ri < v->n_ext) {
        const uint32_t c = v->ext[ri].lba + rk;
        if (v->fat_lba + (c * 4u) / FS_SEC != lba) break;
        uint32_t nx;
        if (rk + 1u < v->ext[ri].n) nx = c + 1u;
        else nx = ri + 1u < v->n_ext ? v->ext[ri + 1u].lba : 0xFFFFFFFFu;
        uint8_t *p = x->sec + (c * 4u) % FS_SEC;
        p[0] = (uint8_t)nx; p[1] = (uint8_t)(nx >> 8); p[2] = (uint8_t)(nx >> 16); p[3] = (uint8_t)(nx >> 24);
        if (++rk >= v->ext[ri].n) { ri++; rk = 0; }
    }
    if (!fsc_write(v, lba, 1, x->sec)) return FS_PENDING;
    x->ri = ri; x->rk = rk;
    return FS_PENDING;
}

// ---- 鎖をクラスタの並びにする（v->ext へ。古いクラスタを返すときに使う）----
static int chain_step(fsvol_t *v, xw_t *x, uint32_t first, bool nofat, uint64_t size) {
    const uint32_t count = (uint32_t)((size + clus_bytes(v) - 1u) / clus_bytes(v));
    if (!count || is_eoc(first)) { v->n_ext = 0; return FS_DONE; }
    if (nofat) { v->ext[0].lba = first; v->ext[0].n = count; v->n_ext = 1; return FS_DONE; }
    if (!x->wk) { x->walk = first; v->n_ext = 0; }
    for (unsigned k = 0; k < 256u; k++) {
        if (is_eoc(x->walk) || x->walk >= v->clus_count + 2u) { v->err = "exFAT: a broken cluster chain"; return FS_ERR; }
        uint32_t nx = 0;
        if (x->wk + 1u < count && !fat_next(v, x->walk, &nx)) return FS_PENDING;   // 次を先に（待つならこのクラスタはまだ数えない）
        fs_ext_t *last = v->n_ext ? &v->ext[v->n_ext - 1u] : NULL;
        if (last && last->lba + last->n == x->walk) last->n++;
        else {
            if (v->n_ext >= FS_EXT_MAX) { v->err = "exFAT: the file is too fragmented"; return FS_ERR; }
            v->ext[v->n_ext].lba = x->walk; v->ext[v->n_ext].n = 1u; v->n_ext++;
        }
        if (++x->wk >= count) return FS_DONE;
        x->walk = nx;
    }
    return FS_MORE;
}

// ---- 項目の組の場所（lc_clus / lc_off から lc_n 項目）----
static int locate_step(fsvol_t *v, xw_t *x) {
    while (x->lc_k < x->lc_n) {
        x->lba[x->lc_k] = clus_lba(v, x->lc_clus) + x->lc_off / FS_SEC;
        x->off[x->lc_k] = (uint16_t)(x->lc_off % FS_SEC);
        if (x->lc_k + 1u < x->lc_n && !step32(v, x->lc_nofat, &x->lc_clus, &x->lc_off)) return FS_PENDING;
        x->lc_k++;
    }
    return FS_DONE;
}
static void locate_begin(xw_t *x, uint32_t clus, uint32_t off, unsigned n, bool nofat) {
    x->lc_clus = clus; x->lc_off = off; x->lc_n = n; x->lc_k = 0; x->lc_nofat = (uint8_t)nofat; x->put_k = 0;
}

static int load_set_step(fsvol_t *v, xw_t *x) {             // 組の中身を x->set へ
    for (unsigned k = 0; k < x->lc_n; k++) {
        const uint8_t *s = fsc_sector(v, x->lba[k]);
        if (!s) return FS_PENDING;
        memcpy(x->set[k], s + x->off[k], 32);
    }
    return FS_DONE;
}

// 組を書く（clear = InUse を下ろす）。書くときは後ろのセクタから（85h のセクタを最後に）、消すときは 85h のセクタから
static int put_set_step(fsvol_t *v, xw_t *x, bool clear) {
    uint32_t lbas[XW_ENTS]; unsigned nl = 0;
    for (unsigned k = 0; k < x->lc_n; k++) if (!nl || lbas[nl - 1u] != x->lba[k]) lbas[nl++] = x->lba[k];
    if (x->put_k >= nl) return FS_DONE;
    const uint32_t lba = clear ? lbas[x->put_k] : lbas[nl - 1u - x->put_k];
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return FS_PENDING;
    memcpy(x->sec, s, FS_SEC);
    for (unsigned k = 0; k < x->lc_n; k++) {
        if (x->lba[k] != lba) continue;
        if (clear) x->sec[x->off[k]] &= 0x7Fu;
        else memcpy(x->sec + x->off[k], x->set[k], 32);
    }
    if (!fsc_write(v, lba, 1, x->sec)) return FS_PENDING;
    x->put_k++;
    return FS_PENDING;
}

static uint16_t set_checksum(const xw_t *x, unsigned n) {
    uint16_t c = 0;
    for (unsigned k = 0; k < n; k++)
        for (unsigned i = 0; i < 32u; i++) {
            if (k == 0 && (i == 2u || i == 3u)) continue;
            c = (uint16_t)(((c & 1u) ? 0x8000u : 0u) + (c >> 1) + x->set[k][i]);
        }
    return c;
}
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

static uint16_t name_hash(const xw_t *x) {                 // 名前のハッシュ（大文字にした UTF-16 の各バイト）
    uint16_t h = 0;
    for (unsigned i = 0; i < x->nch; i++) {
        const uint8_t b[2] = { (uint8_t)x->up[i], (uint8_t)(x->up[i] >> 8) };
        for (unsigned j = 0; j < 2u; j++) h = (uint16_t)(((h & 1u) ? 0x8000u : 0u) + (h >> 1) + b[j]);
    }
    return h;
}

static void put_name(xw_t *x) {                             // C1h の項目（set[2..]）
    for (unsigned i = 0; i < x->nch; i++) {
        uint8_t *e = x->set[2u + i / 15u];
        e[0] = 0xC1;
        put16(e + 2u + (i % 15u) * 2u, x->u16[i]);
    }
}

static void build_set(const fsvol_t *v, xw_t *x, uint32_t first, bool nofat) {
    memset(x->set, 0, sizeof x->set);
    uint8_t *f = x->set[0], *s = x->set[1];
    f[0] = 0x85; f[1] = (uint8_t)(x->need - 1u);
    put16(f + 4, v->w_kind == FS_WK_MKDIR ? 0x10 : 0x20);  // Directory / Archive
    const uint32_t ts = fs_dos_from_utc(v->w_stamp);
    put32(f + 8, ts); put32(f + 12, ts); put32(f + 16, ts);
    f[20] = f[21] = (uint8_t)((v->w_stamp % 2u) * 100u);   // 10ms 単位の端数（2 秒の端数の 1 秒）
    f[22] = f[23] = f[24] = FS_EXFAT_OFF_JST;
    if (x->exists) {                                        // 置き換え: 作った日時と、隠し・システムの印は元のまま
        put32(f + 8, x->ex_cts); f[20] = x->ex_c10; f[22] = x->ex_coff;
        put16(f + 4, (uint16_t)((x->ex_attr & (USBFAT_ATTR_HIDDEN | USBFAT_ATTR_SYSTEM)) | USBFAT_ATTR_ARCHIVE));
    }
    s[0] = 0xC0; s[1] = (uint8_t)(0x01u | (nofat ? 0x02u : 0u)); s[3] = (uint8_t)x->nch;
    put16(s + 4, name_hash(x));
    put64(s + 8, v->w_size); put32(s + 20, first); put64(s + 24, v->w_size);
    put_name(x);
    put16(f + 2, set_checksum(x, x->need));
}

// 名前を変えた組: 古い 85h（属性・日付）と C0h（大きさ・クラスタ）を引き継ぎ、名前の長さ・ハッシュ・C1h を新しく
static void build_rename_set(xw_t *x) {
    memset(x->set, 0, sizeof x->set);
    memcpy(x->set[0], x->oset[0], 32);
    memcpy(x->set[1], x->oset[1], 32);
    x->set[0][1] = (uint8_t)(x->need - 1u);
    x->set[1][3] = (uint8_t)x->nch;
    put16(x->set[1] + 4, name_hash(x));
    put_name(x);
    put16(x->set[0] + 2, set_checksum(x, x->need));
}

// ---- 親のディレクトリを調べる（同じ名前の組と、need 項目ぶんの空きの並び）----
static bool name_match(const xw_t *x, const uint8_t *u16, unsigned n) {
    if (n != x->nch) return false;
    for (unsigned i = 0; i < n; i++) {
        uint16_t a = fs_rd16(u16 + i * 2u), b = x->u16[i];
        if (a >= 'a' && a <= 'z') a = (uint16_t)(a - 32u);
        if (b >= 'a' && b <= 'z') b = (uint16_t)(b - 32u);
        if (a != b) return false;
    }
    return true;
}

static void scan_begin(fsvol_t *v, xw_t *x) {
    x->sc_clus = v->node.a; x->sc_off = 0; x->sc_bytes = 0;
    x->fr_len = 0; x->have_run = false; x->exists = false;
}

static int scan_step(fsvol_t *v, xw_t *x) {
    const fs_node_t *d = &v->node;
    for (unsigned guard = 0; guard < 64u; guard++) {
        if (x->sc_off >= clus_bytes(v)) {                   // 次のクラスタへ
            uint32_t nx;
            if (d->b) nx = x->sc_clus + 1u;
            else if (!fat_next(v, x->sc_clus, &nx)) return FS_PENDING;
            x->sc_clus = nx; x->sc_off = 0;
        }
        if (is_eoc(x->sc_clus) || (d->size && x->sc_bytes >= d->size)) return FS_DONE;
        const uint8_t *s = fsc_sector(v, clus_lba(v, x->sc_clus) + x->sc_off / FS_SEC);
        if (!s) return FS_PENDING;
        const uint8_t *e = s + x->sc_off % FS_SEC;
        const uint8_t type = e[0];
        if (type < 0x80u) {                                 // 空き（00h の後ろも空き）
            if (!x->fr_len) { x->fr_clus = x->sc_clus; x->fr_off = x->sc_off; }
            if (++x->fr_len >= x->need && !x->have_run) { x->have_run = true; x->run_clus = x->fr_clus; x->run_off = x->fr_off; }
            x->sc_off += 32u; x->sc_bytes += 32u;
            continue;
        }
        x->fr_len = 0;
        if (type == 0x85 && e[1] >= 2u && e[1] <= 18u) {    // 組を集めて名前を比べる（作業領域 v->rec）
            const unsigned sc = e[1];
            uint8_t (*set)[32] = (uint8_t (*)[32])(void *)v->rec;
            memcpy(set[0], e, 32);
            uint32_t tc = x->sc_clus, to = x->sc_off;
            for (unsigned k = 1; k <= sc; k++) {
                if (!step32(v, d->b, &tc, &to)) return FS_PENDING;
                const uint8_t *t = fsc_sector(v, clus_lba(v, tc) + to / FS_SEC);
                if (!t) return FS_PENDING;
                memcpy(set[k], t + to % FS_SEC, 32);
            }
            if (set[1][0] == 0xC0) {
                uint8_t *u16 = v->rec + 19u * 32u;
                unsigned nl = set[1][3], len = 0;
                for (unsigned k = 2; k <= sc && nl; k++) {
                    if (set[k][0] != 0xC1) break;
                    const unsigned m = nl < 15u ? nl : 15u;
                    memcpy(u16 + len * 2u, set[k] + 2, m * 2u);
                    len += m; nl -= m;
                }
                if (name_match(x, u16, len) && !x->exists) {
                    x->exists = true; x->ex_clus = x->sc_clus; x->ex_off = x->sc_off; x->ex_n = sc + 1u;
                    x->ex_first = fs_rd32(set[1] + 0x14); x->ex_nofat = (set[1][1] & 0x02u) != 0;
                    x->ex_size = fs_rd64(set[1] + 0x18); x->ex_dir = (fs_rd16(set[0] + 4) & 0x10u) != 0;
                    x->ex_attr = (uint8_t)fs_rd16(set[0] + 4);
                    x->ex_cts = fs_rd32(set[0] + 8); x->ex_c10 = set[0][20]; x->ex_coff = set[0][22];
                }
            }
            x->sc_clus = tc; x->sc_off = to + 32u; x->sc_bytes += (sc + 1u) * 32u;
            continue;
        }
        x->sc_off += 32u; x->sc_bytes += 32u;               // ほかの使用中の項目（81h・82h・83h・A0h など）
    }
    return FS_MORE;
}

// ---- 名前を UTF-16 にし、大文字表を引く ----
static bool name_setup(const fsvol_t *v, xw_t *x) {
    if ((v->w_name_len == 1 && v->w_name[0] == '.') || (v->w_name_len == 2 && v->w_name[0] == '.' && v->w_name[1] == '.')) return false;
    x->nch = fs_utf8_to_utf16(v->w_name, v->w_name_len, x->u16, 255);
    if (!x->nch) return false;
    for (unsigned i = 0; i < x->nch; i++) {
        const uint16_t c = x->u16[i];
        if (c < 0x20u || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|') return false;
        x->up[i] = c;                                       // 表に無い文字は自分自身
    }
    x->need = 2u + (x->nch + 14u) / 15u;
    return true;
}

static int upcase_step(fsvol_t *v, xw_t *x) {               // 大文字表（圧縮: FFFFh n で n 文字とばす = 自分自身）を 1 セクタずつ
    for (unsigned guard = 0; guard < 4u; guard++) {
        if (x->ut_byte + 1u >= v->up_bytes || x->ut_ch >= 0x10000u) return FS_DONE;
        const uint8_t *s = fsc_sector(v, clus_lba(v, v->up_clus) + x->ut_byte / FS_SEC);
        if (!s) return FS_PENDING;
        const uint32_t end = (x->ut_byte / FS_SEC + 1u) * FS_SEC;
        for (; x->ut_byte + 1u < v->up_bytes && x->ut_byte < end; x->ut_byte += 2u) {
            const uint16_t val = fs_rd16(s + x->ut_byte % FS_SEC);
            if (x->ut_skip) { x->ut_ch += val; x->ut_skip = false; continue; }
            if (val == 0xFFFFu) { x->ut_skip = true; continue; }
            for (unsigned i = 0; i < x->nch; i++) if (x->u16[i] == x->ut_ch) x->up[i] = val;
            x->ut_ch++;
        }
    }
    return FS_MORE;
}

static xw_t *xw_get(fsvol_t *v) {
    if (!v->xw) {
        // フル構成で SRAM の最大空きが 19KB を切る。足りなければ PSRAM に取る（2026-11-05）
        const size_t xw_bytes = sizeof(xw_t);
        if (app_sram_largest() < xw_bytes) v->xw = app_alloc_psram(xw_bytes, 4, "exfat write");
        else                                 v->xw = app_alloc(xw_bytes, 4, "exfat write");
        if (!v->xw && app_sram_reclaim()) v->xw = app_alloc(xw_bytes, 4, "exfat write");   // 足りなければファイラーの一覧の置き場を返してもらう（2026-10-31）
        if (!v->xw) return NULL;
        memset(v->xw, 0, offsetof(xw_t, sec));
    }
    return (xw_t *)v->xw;
}

static void write_end(fsvol_t *v) {
    if (!v->xw) return;
    if (v->io_on && v->io_kind == 2 && !v->free_on_io) v->free_on_io = (uint8_t *)v->xw;   // USB がまだ読んでいる: 届いてから返す
    else if (!(v->io_on && v->io_kind == 2)) app_free(v->xw);
    v->xw = NULL;
}

// ---- 書く ----
static int write_step(fsvol_t *v) {
    if (v->io_on) return FS_PENDING;                        // 前の読み書きが終わってから
    xw_t *x = xw_get(v);
    if (!x) { v->err = "no memory"; return FS_ERR; }
    fs_node_t *d = &v->node;
    if (!x->init) {
        x->init = true;
        x->scan_ph = W_SCAN;
        if (v->w_kind == FS_WK_RENAME || v->w_kind == FS_WK_ATTR) {   // 古い名前を探す（比べるのは ASCII の大文字小文字を除いて。大文字表は要らない）
            if (!name_setup(v, x)) { v->err = "not found"; return FS_ERR; }
            x->need = 0;
            scan_begin(v, x); x->ph = v->w_kind == FS_WK_ATTR ? A_SCAN : R_SCAN_OLD;
            return FS_MORE;
        }
        if (!name_setup(v, x)) { v->err = "the name cannot be used"; return FS_ERR; }
        if (v->w_kind == FS_WK_MKDIR) v->w_size = clus_bytes(v);   // フォルダ: 0 で埋めた 1 クラスタ
        x->ph = W_UPCASE;
    }
    int r;
    switch (x->ph) {
    case W_UPCASE:
        if ((r = upcase_step(v, x)) != FS_DONE) return r;
        scan_begin(v, x); x->ph = W_SCAN; return FS_MORE;
    case W_SCAN:
        if ((r = scan_step(v, x)) != FS_DONE) return r;
        if (x->exists && v->w_kind == FS_WK_MKDIR) { v->err = "already exists"; return FS_ERR; }
        if (x->exists && x->ex_dir) { v->err = "a folder has that name"; return FS_ERR; }
        if (x->exists && (x->ex_attr & USBFAT_ATTR_RO)) { v->err = "the file is read-only"; return FS_ERR; }
        if (x->exists && x->ex_n != x->need) { v->err = "exFAT: the old entry does not match"; return FS_ERR; }
        if (x->exists || x->have_run) {
            alloc_begin(x, (uint32_t)((v->w_size + clus_bytes(v) - 1u) / clus_bytes(v)));
            v->n_ext = 0; x->ri = 0; x->rk = 0;
            x->ph = x->need_clus ? W_ALLOC : W_BITMAP;          // 空のファイル: クラスタは要らない（W_BITMAP は何もせず組を作る）
            return FS_MORE;
        }
        if (x->grown >= 2u) { v->err = "exFAT: the folder is full"; return FS_ERR; }
        alloc_begin(x, 1u); x->ph = W_EXT_ALLOC; return FS_MORE;
    // ---- ディレクトリを 1 クラスタ伸ばす ----
    case W_EXT_ALLOC:
        if ((r = alloc_step(v, x)) != FS_DONE) return r;
        x->nclus = v->ext[0].lba; x->zsub = 0;
        memset(x->buf, 0, XW_BUF);
        x->ph = W_EXT_ZERO; return FS_MORE;
    case W_EXT_ZERO: {
        const uint32_t secs = 1u << v->clus_shift;
        if (x->zsub < secs) {
            uint32_t n = secs - x->zsub;
            if (n > XW_BUF / FS_SEC) n = XW_BUF / FS_SEC;
            if (!fsc_write(v, clus_lba(v, x->nclus) + x->zsub, n, x->buf)) return FS_PENDING;
            x->zsub += n;
            return FS_PENDING;
        }
        const uint32_t n = (uint32_t)(d->size / clus_bytes(v));
        if (d->b && d->ent_clus) {                          // NoFatChain のフォルダ
            if (x->nclus == d->a + n) { x->ri = 0; x->rk = 0; v->ext[0].lba = x->nclus; v->ext[0].n = 1; v->n_ext = 1; x->ph = W_EXT_BITMAP; return FS_MORE; }
            v->ext[0].lba = d->a; v->ext[0].n = n;          // 隣でない: 鎖を書いて印を下ろす
            v->ext[1].lba = x->nclus; v->ext[1].n = 1; v->n_ext = 2;
            x->ri = 0; x->rk = 0; x->ph = W_EXT_FAT; return FS_MORE;
        }
        x->walk = d->a; x->wk = 0; x->ph = W_EXT_WALK; return FS_MORE;
    }
    case W_EXT_WALK:                                        // 鎖の最後のクラスタ
        for (unsigned k = 0; k < 256u; k++) {
            uint32_t nx;
            if (!fat_next(v, x->walk, &nx)) return FS_PENDING;
            if (is_eoc(nx)) {
                v->ext[0].lba = x->walk; v->ext[0].n = 1; v->ext[1].lba = x->nclus; v->ext[1].n = 1; v->n_ext = 2;
                x->ri = 0; x->rk = 0; x->ph = W_EXT_FAT; return FS_MORE;
            }
            if (++x->wk > v->clus_count) { v->err = "exFAT: a broken cluster chain"; return FS_ERR; }
            x->walk = nx;
        }
        return FS_MORE;
    case W_EXT_FAT:
        if ((r = fat_step(v, x)) != FS_DONE) return r;
        d->b = 0;
        v->ext[0].lba = x->nclus; v->ext[0].n = 1; v->n_ext = 1; x->ri = 0; x->rk = 0;
        x->ph = W_EXT_BITMAP; return FS_MORE;
    case W_EXT_BITMAP:
        if ((r = bitmap_step(v, x, true)) != FS_DONE) return r;
        if (!d->ent_clus) { x->grown++; scan_begin(v, x); x->ph = x->scan_ph; return FS_MORE; }   // ルート: 大きさを持たない
        {
            const uint8_t *s = fsc_sector(v, clus_lba(v, d->ent_clus) + d->ent_off / FS_SEC);
            if (!s) return FS_PENDING;
            const unsigned sc = s[d->ent_off % FS_SEC + 1u];
            if (sc < 1u || sc > 18u) { v->err = "exFAT: the folder entry is broken"; return FS_ERR; }
            locate_begin(x, d->ent_clus, d->ent_off, sc + 1u, d->ent_nofat);
        }
        x->ph = W_EXT_LOCATE; return FS_MORE;
    case W_EXT_LOCATE:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = W_EXT_LOAD; return FS_MORE;
    case W_EXT_LOAD: {
        if ((r = load_set_step(v, x)) != FS_DONE) return r;
        if (x->set[1][0] != 0xC0) { v->err = "exFAT: the folder entry is broken"; return FS_ERR; }
        const uint64_t sz = d->size + clus_bytes(v);
        x->set[1][1] = (uint8_t)((x->set[1][1] & ~0x02u) | (d->b ? 0x02u : 0u));
        put64(x->set[1] + 8, sz); put64(x->set[1] + 24, sz);
        put16(x->set[0] + 2, set_checksum(x, x->lc_n));
        x->ph = W_EXT_PUT; return FS_MORE;
    }
    case W_EXT_PUT:
        if ((r = put_set_step(v, x, false)) != FS_DONE) return r;
        d->size += clus_bytes(v);
        x->grown++; scan_begin(v, x); x->ph = x->scan_ph; return FS_MORE;
    // ---- データ ----
    case W_ALLOC:
        if ((r = alloc_step(v, x)) != FS_DONE) return r;
        x->di = 0; x->ds = 0; x->fill = 0; x->done_bytes = 0;
        x->ph = W_DATA; return FS_MORE;
    case W_DATA: {
        const uint64_t left = v->w_size - x->done_bytes;
        if (!left) { x->ri = 0; x->rk = 0; x->ph = v->n_ext > 1u ? W_FAT : W_BITMAP; return FS_MORE; }
        if (x->di >= v->n_ext) { v->err = "exFAT: BUG: out of clusters"; return FS_ERR; }
        const uint32_t run_secs = v->ext[x->di].n << v->clus_shift;
        uint64_t want = (uint64_t)(run_secs - x->ds) * FS_SEC;
        if (want > XW_BUF) want = XW_BUF;
        if (want > left) want = left;
        if (v->w_kind == FS_WK_MKDIR) { memset(x->buf, 0, (size_t)want); x->fill = (uint32_t)want; }   // フォルダ: 0 で埋める
        while (x->fill < want) {                            // 出し元から引き取る（無ければ次のフレームへ）
            const uint32_t got = v->w_pull(x->buf + x->fill, (uint32_t)want - x->fill);
            if (!got) return FS_PENDING;
            x->fill += got;
        }
        const uint32_t secs = (uint32_t)((want + FS_SEC - 1u) / FS_SEC);
        if (secs * FS_SEC > want) memset(x->buf + want, 0, secs * FS_SEC - (uint32_t)want);
        if (!fsc_write(v, clus_lba(v, v->ext[x->di].lba) + x->ds, secs, x->buf)) return FS_PENDING;
        x->done_bytes += want; x->fill = 0; x->ds += secs;
        if (x->ds >= run_secs) { x->di++; x->ds = 0; }
        return FS_PENDING;
    }
    case W_FAT:
        if ((r = fat_step(v, x)) != FS_DONE) return r;
        x->ri = 0; x->rk = 0; x->ph = W_BITMAP; return FS_MORE;
    case W_BITMAP:
        if ((r = bitmap_step(v, x, true)) != FS_DONE) return r;
        build_set(v, x, v->n_ext ? v->ext[0].lba : 0u, v->n_ext == 1u);
        if (x->exists) locate_begin(x, x->ex_clus, x->ex_off, x->ex_n, d->b);
        else locate_begin(x, x->run_clus, x->run_off, x->need, d->b);
        x->ph = W_LOCATE; return FS_MORE;
    case W_LOCATE:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = W_SET; return FS_MORE;
    case W_SET:
        if ((r = put_set_step(v, x, false)) != FS_DONE) return r;
        x->wk = 0; x->ph = x->exists ? W_OLDCHAIN : W_FIN; return FS_MORE;
    case W_OLDCHAIN:
        if ((r = chain_step(v, x, x->ex_first, x->ex_nofat, x->ex_size)) != FS_DONE) return r;
        x->ri = 0; x->rk = 0; x->ph = W_OLDFREE; return FS_MORE;
    case W_OLDFREE:
        if ((r = bitmap_step(v, x, false)) != FS_DONE) return r;
        x->ph = W_FIN; return FS_MORE;
    // ---- 名前を変える ----
    case R_SCAN_OLD:
        if ((r = scan_step(v, x)) != FS_DONE) return r;
        if (!x->exists) { v->err = "not found"; return FS_ERR; }
        if (x->ex_attr & USBFAT_ATTR_RO) { v->err = "the file is read-only"; return FS_ERR; }
        if (x->ex_n != 2u + (x->nch + 14u) / 15u || x->ex_n > XW_ENTS) { v->err = "exFAT: the entry has extra parts (not supported)"; return FS_ERR; }
        x->o_clus = x->ex_clus; x->o_off = x->ex_off; x->o_n = x->ex_n;
        locate_begin(x, x->o_clus, x->o_off, x->o_n, d->b);
        x->ph = R_LOC_OLD; return FS_MORE;
    case R_LOC_OLD:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = R_LOAD_OLD; return FS_MORE;
    case R_LOAD_OLD:
        if ((r = load_set_step(v, x)) != FS_DONE) return r;
        if (x->set[0][0] != 0x85 || x->set[1][0] != 0xC0) { v->err = "exFAT: the entry is broken"; return FS_ERR; }
        memcpy(x->oset, x->set, sizeof x->oset);
        v->w_name = v->w_new; v->w_name_len = v->w_new_len;   // ここから新しい名前
        if (!name_setup(v, x)) { v->err = "the name cannot be used"; return FS_ERR; }
        x->ut_byte = 0; x->ut_ch = 0; x->ut_skip = false;
        x->ph = R_UPCASE; return FS_MORE;
    case R_UPCASE:
        if ((r = upcase_step(v, x)) != FS_DONE) return r;
        x->scan_ph = R_SCAN_NEW; scan_begin(v, x); x->ph = R_SCAN_NEW; return FS_MORE;
    case R_SCAN_NEW: {
        if ((r = scan_step(v, x)) != FS_DONE) return r;
        const bool same = x->exists && x->ex_clus == x->o_clus && x->ex_off == x->o_off;   // 大文字小文字だけの変更
        if (x->exists && !same) { v->err = "already exists"; return FS_ERR; }
        x->inplace = x->need == x->o_n;
        if (!x->inplace && !x->have_run) {                  // 空きが無い: ディレクトリを伸ばして調べ直す
            if (x->grown >= 2u) { v->err = "exFAT: the folder is full"; return FS_ERR; }
            alloc_begin(x, 1u); x->ph = W_EXT_ALLOC; return FS_MORE;
        }
        build_rename_set(x);
        if (x->inplace) locate_begin(x, x->o_clus, x->o_off, x->need, d->b);
        else locate_begin(x, x->run_clus, x->run_off, x->need, d->b);
        x->ph = R_LOC_NEW; return FS_MORE;
    }
    case R_LOC_NEW:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = R_PUT_NEW; return FS_MORE;
    case R_PUT_NEW:
        if ((r = put_set_step(v, x, false)) != FS_DONE) return r;
        if (x->inplace) { x->ph = W_FIN; return FS_MORE; }
        locate_begin(x, x->o_clus, x->o_off, x->o_n, d->b);
        x->ph = R_LOC_CLR; return FS_MORE;
    case R_LOC_CLR:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = R_CLR; return FS_MORE;
    case R_CLR:
        if ((r = put_set_step(v, x, true)) != FS_DONE) return r;
        x->ph = W_FIN; return FS_MORE;
    // ---- 属性を変える（2026-10-16）: 組を読み、85h の属性を書き換えてチェックサムを作り直し、同じ場所へ ----
    case A_SCAN:
        if ((r = scan_step(v, x)) != FS_DONE) return r;
        if (!x->exists) { v->err = "not found"; return FS_ERR; }
        if (x->ex_n > XW_ENTS) { v->err = "exFAT: the entry has extra parts (not supported)"; return FS_ERR; }
        locate_begin(x, x->ex_clus, x->ex_off, x->ex_n, d->b);
        x->ph = A_LOC; return FS_MORE;
    case A_LOC:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = A_LOAD; return FS_MORE;
    case A_LOAD: {
        if ((r = load_set_step(v, x)) != FS_DONE) return r;
        if (x->set[0][0] != 0x85 || x->set[1][0] != 0xC0) { v->err = "exFAT: the entry is broken"; return FS_ERR; }
        uint8_t *f = x->set[0];
        const uint16_t a = fs_rd16(f + 4);
        if (v->w_attr != USBFAT_ATTR_KEEP) put16(f + 4, (uint16_t)((a & ~USBFAT_ATTR_CHANGE) | (v->w_attr & USBFAT_ATTR_CHANGE)));
        if (v->w_ctime) { put32(f + 8, fs_dos_from_utc(v->w_ctime)); f[20] = (uint8_t)((v->w_ctime % 2u) * 100u); f[22] = FS_EXFAT_OFF_JST; }
        if (v->w_mtime) { put32(f + 12, fs_dos_from_utc(v->w_mtime)); f[21] = (uint8_t)((v->w_mtime % 2u) * 100u); f[23] = FS_EXFAT_OFF_JST; }
        if (v->w_atime) { put32(f + 16, fs_dos_from_utc(v->w_atime)); f[24] = FS_EXFAT_OFF_JST; }
        put16(f + 2, set_checksum(x, x->lc_n));
        x->ph = A_PUT; return FS_MORE;
    }
    case A_PUT:
        if ((r = put_set_step(v, x, false)) != FS_DONE) return r;
        x->ph = W_FIN; return FS_MORE;
    default:
        return FS_DONE;                                     // W_FIN（最後の書き込みは冒頭で待った）
    }
}

// ---- 消す ----
static int empty_cb(fsvol_t *v, const char *name, unsigned len, const fs_node_t *n) { (void)v; (void)name; (void)len; (void)n; return 0; }

static int delete_step(fsvol_t *v) {
    if (v->io_on) return FS_PENDING;
    xw_t *x = xw_get(v);
    if (!x) { v->err = "no memory"; return FS_ERR; }
    const fs_node_t *d = &v->node;
    if (!x->init) {
        x->init = true;
        if (!name_setup(v, x)) { v->err = "not found"; return FS_ERR; }
        x->need = 0;
        scan_begin(v, x); x->ph = D_SCAN;
    }
    int r;
    switch (x->ph) {
    case D_SCAN:
        if ((r = scan_step(v, x)) != FS_DONE) return r;
        if (!x->exists) { v->err = "not found"; return FS_ERR; }
        if (x->ex_attr & USBFAT_ATTR_RO) { v->err = "the file is read-only"; return FS_ERR; }
        memset(&v->cur, 0, sizeof v->cur);
        x->ph = x->ex_dir ? D_EMPTY : D_LOCATE;
        if (!x->ex_dir) locate_begin(x, x->ex_clus, x->ex_off, x->ex_n, d->b);
        return FS_MORE;
    case D_EMPTY: {
        fs_node_t sub;
        memset(&sub, 0, sizeof sub);
        sub.a = x->ex_first; sub.b = x->ex_nofat; sub.size = x->ex_size; sub.dir = 1;
        r = enum_step(v, &sub, &v->cur, empty_cb);
        if (r == FS_STOP) { v->err = "the folder is not empty"; return FS_ERR; }
        if (r != FS_DONE) return r;
        locate_begin(x, x->ex_clus, x->ex_off, x->ex_n, d->b);
        x->ph = D_LOCATE; return FS_MORE;
    }
    case D_LOCATE:
        if ((r = locate_step(v, x)) != FS_DONE) return r;
        x->ph = D_CLEAR; return FS_MORE;
    case D_CLEAR:
        if ((r = put_set_step(v, x, true)) != FS_DONE) return r;
        x->wk = 0; x->ph = D_CHAIN; return FS_MORE;
    case D_CHAIN:
        if ((r = chain_step(v, x, x->ex_first, x->ex_nofat, x->ex_size)) != FS_DONE) return r;
        x->ri = 0; x->rk = 0; x->ph = D_FREE; return FS_MORE;
    case D_FREE:
        if ((r = bitmap_step(v, x, false)) != FS_DONE) return r;
        x->ph = D_FIN; return FS_MORE;
    default:
        return FS_DONE;
    }
}
