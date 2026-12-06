// NTFS の書き込み・消す（2026-10-09）。ntfs.c に取り込む。フラッシュ・アプリ時間（fs_poll の step から）。
//
// 【安全のための約束】ボリュームごとに最初に一度確かめ、だめなら書かない:
//   - $Volume（3）の VOLUME_INFORMATION が NTFS 3.x で、dirty の印が無いこと
//   - $LogFile（2）のリスタート領域が「きれいに閉じた」こと（使用中のクライアントが無いか、clean の印）。全部 0xFF（空の記録。mkntfs や
//     ntfs-3g のあと）もきれいとみなす。Windows の高速スタートアップ・休止状態のあとは、ログに書きかけの記録があるので書かない
//   ログ（$LogFile）は書かない。きれいに閉じたボリュームでは Windows はログをやり直さないので、こちらが書いた中身はそのまま使われる
// 【作る順番】データ -> $Bitmap -> MFT のレコード -> $MFT の $BITMAP -> 親の索引（ここで初めて見える）
// 【置き換え】データ（新しいクラスタ）-> $Bitmap -> レコードの $DATA と $FILE_NAME の大きさ -> 索引の項目の大きさ -> 古いクラスタを返す
// 【消す】索引から名前を外す（DOS の名前も）-> クラスタを返す -> レコードを未使用にして順番号を進める -> $MFT の $BITMAP
// 【索引（$I30、B 木）】項目は大文字表（$UpCase）で比べた順。各項目の子（subnode）はその項目より小さい名前を持ち、おしまいの項目の子は残り。
//   挿入: 葉に入れる。入らなければ分割して中央の項目を親へ上げる（親も入らなければ繰り返す）。INDEX_ROOT（MFT のレコードの中）が
//   あふれたら、中身を新しい INDX ブロックへ移し、ルートは「おしまいの項目 + 子」だけにする（INDEX_ALLOCATION と $BITMAP が無ければ作る）。
//   削除: 葉ならそのまま外す。内側の項目は、左の部分木のいちばん右の項目で置き換える。空になった葉はそのまま残す
// 【フォルダを作る（2026-10-11）】作ると同じ順番。レコードはフォルダの印（0x16 の bit1）、$FILE_NAME の印に「索引あり」（0x10000000）、
//   $DATA の代わりに空の $I30 の INDEX_ROOT（索引の型・ブロックの大きさは親のものを写す）
// 【名前を変える（2026-10-11、同じフォルダの中）】古い名前でファイルを見つける -> レコードを読む -> 新しい名前が他のファイルに無いか確かめる
//   -> レコードの $FILE_NAME（このフォルダの名前。DOS の名前も）を新しい名前 1 つ（POSIX）に置き換えて書く -> 索引から古い名前を外す（消すと同じ段）
//   -> 新しい名前を索引に入れる（作ると同じ段）。途中で止まると索引に名前が無いことがある（chkdsk が直す）。
// 【属性（2026-10-16）】読み出し専用の印（$STANDARD_INFORMATION の 0x20 の bit0）の付いたものは、置き換え・消す・名前の変更を断る。
//   属性を変える: 名前で見つける -> レコードの $STANDARD_INFORMATION（とこのフォルダの $FILE_NAME）の印を書き換えて書く
//   -> 索引の項目の印（$FILE_NAME の写し）を書き換えて書く。DOS の名前の項目の写しは直さない（Windows も読むとき直す）
//   大文字小文字だけの変更も、外してから入れるので同じ手順でよい
// 【決めごと】日時は操作を始めたときの時計（v->w_stamp、src/fs/fstime.h。NTFS は UTC）。置き換えでは作った日時を残し、書いた日時・
//   アーカイブの印を直す（レコードの $STANDARD_INFORMATION と索引の項目）。新しいファイルのセキュリティ ID は親のものを使う。8.3（DOS）の名前は作らない（名前空間は
//   POSIX。ntfs-3g と同じ）。
//   512 バイト以下は常駐のデータにする。クラスタが MFT のレコード・INDX ブロックより小さいボリュームには書かない
// 【断るもの】属性リスト（$ATTRIBUTE_LIST）を持つレコード（親・対象とも）、圧縮・暗号化、MFT に空きが無い（MFT を伸ばすのは未対応）、
//   名前の項目が大きすぎて分割しても入らないとき
// 1 つの読み書きが終わるまで次の段へ進まない（作業領域を USB が読んでいる間に書き換えないため）

#define NW_BUF        (FS_STREAM_SECS * FS_SEC)
#define NW_REC        4096u
#define NW_DEPTH      8u
#define NW_RES_MAX    512u              // これ以下は常駐のデータにする
#define NW_RUNS_MAX   128u
#define NT_NOW(v)     fs_nt_from_utc((v)->w_stamp)   // 書く日時（100ns 単位、1601 年から）
#define NT_FIRST_REC  24u               // 新しいレコードはここから探す（0〜23 はシステムと予約）

enum {
    N_START, N_VOL, N_LOG, N_LOG2, N_LOG_FIX1, N_LOG_WAIT1, N_LOG_FIX2, N_LOG_WAIT2, N_VOL_FIX, N_VOL_MIRR, N_VOL_MIRR_WAIT, N_UPCASE, N_BITMAPS, N_PARENT, N_SEARCH, N_DECIDE,
    // 作る
    C_SPACE, C_MFT, C_MFTREAD, C_ALLOC, C_DATA, C_BITMAP, C_RECORD, C_MFTBMP, C_ENTRY,
    // 置き換え
    R_READ, R_RECORD, R_INDEX, R_OLDRUNS, R_OLDFREE,
    // 索引に入れる
    I_LOAD, I_INSERT, I_NEWBLK, I_EXTEND_ALLOC, I_EXTEND_BITMAP, I_WRITE_NB, I_WRITE_N, I_WRITE_P, I_NEXT,
    // 消す
    D_READ, D_NAME, D_SEARCH, D_PRED, D_REMOVE, D_WRITE_LEAF, D_WRITE_NODE, D_FREE, D_RECORD, D_MFTBMP,
    D_PRUNE, D_PRUNE_C, D_PRUNE_W1, D_PRUNE_W2, D_PRUNE_W3,
    D_EMPTY,                            // 消すフォルダの INDX ブロックを見て、中が空かを確かめる（2026-10-16）
    // 属性を変える（2026-10-16）
    A_READ, A_RECORD, A_INDEX,
    // 名前を変える（2026-10-11）
    RN_READ, RN_RECORD,
    N_FIN
};

typedef struct { int32_t blk; uint32_t off; } nw_step_t;   // blk = -1 はルート。off = その節の中の項目の位置（降りた所・入れる所）

typedef struct {
    int      ph;
    bool     del;
    bool     vol_dirty;                 // $Volume の dirty の印（2026-11-09）
    bool     log_fix;                   // $LogFile の clean 印を書く（2026-11-09）
    uint32_t log_lba;                   // $LogFile の先頭（リスタートページ 1）
    uint16_t log_ps;                    // リスタートページの大きさ
    uint16_t u16[255]; unsigned nch;
    // 親
    uint32_t pno; uint16_t pseq; uint32_t psec;
    uint8_t  prec[NW_REC];
    bool     has_ia;
    fs_ext_t ia[NW_RUNS_MAX]; unsigned ia_n;   // INDEX_ALLOCATION（LCN, クラスタ数）
    uint64_t ia_bytes;
    // B 木をたどる
    nw_step_t path[NW_DEPTH]; unsigned depth;
    int32_t  cur;                       // いま見ている節（-1 = ルート）
    bool     found; uint64_t found_ref; uint8_t found_ns; bool found_dir;
    uint8_t  node[NW_REC];              // INDX ブロック（修正配列を当てたもの）
    int32_t  node_blk;
    uint8_t  node2[NW_REC];             // 分割で作る新しいブロック / 削除の葉
    int32_t  node2_blk;
    uint8_t  ent[640]; unsigned ent_len;   // 入れる項目
    // スタックを食う作業場（2026-11-19）。NTFS の書き込みを 4KB のアプリスタックでも
    // 走らせられるように、関数のローカル配列をここへ移した。nw_t は必要なら PSRAM。
    uint8_t  fn[0x42 + 510];            // $FILE_NAME の値（build_new_record / rename）
    uint8_t  si[0x48];                  // $STANDARD_INFORMATION の値
    uint8_t  tmp[640];                  // 索引の項目・名前の入れ替えの作業場（同時には使わない）
    uint16_t offs[256];                 // 分割のときの項目の位置（NW_BUF は 16KB なので 16 ビットで足りる）
    unsigned lvl;                       // いま入れている段（path の添字）
    // 対象のレコード
    uint32_t tno; uint16_t tseq;
    uint8_t  trec[NW_REC];
    uint8_t  oldattr[600]; unsigned oldattr_len;   // 置き換えの古い $DATA（クラスタを返すため）
    // 消す名前（$FILE_NAME の値、親がこのフォルダのもの）
    uint8_t  dnames[2][0x42 + 510]; unsigned dname_len[2], n_dnames, dname_i;
    // 空になった葉を外す（2026-10-09）: 葉 prune_leaf、それを指す項目 Q（節 prune_par の prune_qoff）
    bool     prune_on; int32_t prune_leaf, prune_par; uint32_t prune_qoff;
    int32_t  pp_blk; uint32_t pp_off;    // 前の項目を探して降りたときの、葉の親（の項目）
    int32_t  prune_c; bool prune_next;   // 項目を下ろす兄弟の葉、右（true）か左か
    // ビットマップ
    fs_ext_t bm[NW_RUNS_MAX]; unsigned bm_n;   // $Bitmap（LBA の並び）
    fs_ext_t mb[32]; unsigned mb_n;            // $MFT の $BITMAP（LBA）
    uint32_t nrec;
    // 割り当て（結果は v->ext に LCN の並びで）
    uint32_t need_clus, al_bit, al_got, al_run, al_len; uint8_t al_pass;
    uint32_t mft_bit;
    // データ
    uint32_t fill, ds; unsigned di; uint64_t done_bytes;
    unsigned ri; uint32_t rk;
    bool     resident;
    uint32_t k;                         // 汎用の位置
    // 名前を変える（2026-10-11）: 段（0 古い名前を探す・1 レコード・2 新しい名前を確かめる・3 古い名前を外す・4 新しい名前を入れる）
    uint8_t  rn_stage;
    uint16_t nu16[255]; unsigned nnch;  // 新しい名前
    // 消すフォルダが空か（2026-10-16）: ルートが「おしまい + 子」だけのとき、使っている INDX ブロックを全部見る。範囲は v->ext（LCN）
    bool     empty_ok; uint32_t eb_n;
    uint8_t  dup[0x38];                 // 古い索引の項目の $FILE_NAME の 08h〜3Fh（日付・大きさ・印。レコードの写しは古いことがある）
    // 2026-11-05（積み残し 40）: 作成の途中で索引の空きが無くなったときの巻き戻し。
    // レコードを書いた後・索引をまだ書いていない間だけ、レコードを未使用に戻してデータクラスタを返す。
    fs_ext_t data_ext[NW_RUNS_MAX]; unsigned data_n;
    bool     rec_done, idx_written, space_checked;
    uint8_t  rb_phase; const char *rb_err;
    uint8_t  out[NW_REC];               // 修正配列を当てた書き出し用
    uint8_t  sec[FS_SEC];
    uint8_t  buf[NW_BUF];
} nw_t;

static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static uint32_t lcn_lba(const fsvol_t *v, uint32_t lcn) { return v->part_lba + (lcn << v->clus_shift); }

// ---- 大文字表で比べる（$UpCase、PSRAM）----
static uint16_t up1(const fsvol_t *v, uint16_t c) { return v->upcase_ok ? v->upcase[c] : (c >= 'a' && c <= 'z' ? (uint16_t)(c - 32u) : c); }
// 照合（COLLATION_FILE_NAME）: 大文字で比べ、同じなら大文字小文字の違いで比べる。*ieq = 大文字で同じ
static int collate(const fsvol_t *v, const uint16_t *a, unsigned an, const uint8_t *b16, unsigned bn, bool *ieq) {
    const unsigned n = an < bn ? an : bn;
    for (unsigned i = 0; i < n; i++) {
        const uint16_t x = up1(v, a[i]), y = up1(v, fs_rd16(b16 + 2u * i));
        if (x != y) { *ieq = false; return x < y ? -1 : 1; }
    }
    if (an != bn) { *ieq = false; return an < bn ? -1 : 1; }
    *ieq = true;
    for (unsigned i = 0; i < n; i++) {
        const uint16_t x = a[i], y = fs_rd16(b16 + 2u * i);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

// ---- 修正配列を当てて書く（buf は作業の写し。書き出しは x->out へ写してから）----
static bool put_fixed(fsvol_t *v, nw_t *x, uint8_t *buf, unsigned bytes, uint32_t lba) {
    const unsigned uo = fs_rd16(buf + 4), uc = fs_rd16(buf + 6);
    const uint16_t old = fs_rd16(buf + uo);
    const uint16_t usn = old >= 0xFFFEu ? 1u : (uint16_t)(old + 1u);   // 0 と 0xFFFF は使わない
    wr16(buf + uo, usn);                                    // 作業の写しにも（次に書くときに進める）
    memcpy(x->out, buf, bytes);
    for (unsigned i = 1; i < uc && i * FS_SEC <= bytes; i++) {
        uint8_t *p = x->out + i * FS_SEC - 2u;
        x->out[uo + 2u * i] = p[0]; x->out[uo + 2u * i + 1u] = p[1];
        wr16(p, usn);
    }
    return fsc_write(v, lba, bytes / FS_SEC, x->out);
}

// MFT のレコード no の LBA（レコードは 1 続きのセクタにある: クラスタ >= レコード）
static uint32_t rec_lba(const fsvol_t *v, uint32_t no) { return ext_lba(v->mft_ext, v->n_mft_ext, (uint64_t)no * v->mft_rec_bytes); }

// レコードを読んで dst へ（修正配列を当てて）。待ちは 0、壊れていれば -1
static int read_rec(fsvol_t *v, uint32_t no, uint8_t *dst) {
    const uint32_t lba = rec_lba(v, no);
    if (!lba) { v->err = "NTFS: the MFT record is out of range"; return -1; }
    if (!fsc_read(v, lba, v->mft_rec_bytes / FS_SEC, dst)) return 0;
    if (memcmp(dst, "FILE", 4) || !fixup(dst, v->mft_rec_bytes)) { v->err = "NTFS: broken MFT record"; return -1; }
    return 1;
}

static uint8_t *attr_at(uint8_t *r, unsigned bytes, uint32_t type, bool i30) {
    unsigned off = fs_rd16(r + 0x14);
    while (off + 16u <= bytes) {
        uint8_t *a = r + off;
        const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
        if (t == 0xFFFFFFFFu || len < 16u || off + len > bytes) return NULL;
        if (t == type && (i30 ? a[9] == 4 : a[9] == 0)) return a;
        off += len;
    }
    return NULL;
}

// ---- 非常駐属性のデータランを LCN の並びへ（v->ext と同じ形: lba = LCN、n = クラスタ数）----
// $STANDARD_INFORMATION の印（0x20。無ければ 0）
static uint32_t si_attr(const fsvol_t *v, uint8_t *rec) {
    const uint8_t *a = attr_at(rec, v->mft_rec_bytes, 0x10, false);
    if (!a || a[8] || fs_rd32(a + 0x10) < 0x24u) return 0;
    return fs_rd32(a + fs_rd16(a + 0x14) + 0x20);
}

static bool runs_lcn(const uint8_t *attr, fs_ext_t *out, unsigned max, unsigned *n) {
    const uint8_t *p = attr + fs_rd16(attr + 0x20), *end = attr + fs_rd32(attr + 4);
    int64_t lcn = 0;
    *n = 0;
    while (p < end && *p) {
        const unsigned lb = *p & 15u, ob = *p >> 4;
        p++;
        if (!lb || lb > 8u || ob > 8u || p + lb + ob > end) return false;
        uint64_t len = 0;
        for (unsigned i = 0; i < lb; i++) len |= (uint64_t)p[i] << (8u * i);
        p += lb;
        if (!ob) { p += 0; if (*n >= max) return false; out[*n].lba = FS_SPARSE; out[*n].n = (uint32_t)len; (*n)++; continue; }
        int64_t d = 0;
        for (unsigned i = 0; i < ob; i++) d |= (int64_t)p[i] << (8u * i);
        if (p[ob - 1u] & 0x80u) d -= (int64_t)1 << (8u * ob);
        p += ob;
        lcn += d;
        if (lcn < 0 || lcn > 0xFFFFFFFFll || len > 0xFFFFFFFFull || *n >= max) return false;
        out[*n].lba = (uint32_t)lcn; out[*n].n = (uint32_t)len; (*n)++;
    }
    return true;
}

// LCN の並び -> データラン（符号つきで最小のバイト数）。書いたバイト数（終わりの 0 を含む）。入らなければ 0
static unsigned sbytes(int64_t x) { unsigned n = 1; while (n < 8u && (x < -((int64_t)1 << (8u * n - 1u)) || x >= ((int64_t)1 << (8u * n - 1u)))) n++; return n; }
static unsigned encode_runs(const fs_ext_t *r, unsigned n, uint8_t *out, unsigned max) {
    unsigned k = 0; int64_t prev = 0;
    for (unsigned i = 0; i < n; i++) {
        const int64_t d = (int64_t)r[i].lba - prev;
        const unsigned lb = sbytes((int64_t)r[i].n), ob = sbytes(d);
        if (k + 1u + lb + ob + 1u > max) return 0;
        out[k++] = (uint8_t)(lb | (ob << 4));
        for (unsigned j = 0; j < lb; j++) out[k++] = (uint8_t)((uint64_t)r[i].n >> (8u * j));
        for (unsigned j = 0; j < ob; j++) out[k++] = (uint8_t)((uint64_t)d >> (8u * j));
        prev = (int64_t)r[i].lba;
    }
    out[k++] = 0;
    return k;
}

// ---- ビットマップ（$Bitmap・$MFT の $BITMAP。ext は LBA の並び）----
static int bit_get(fsvol_t *v, const fs_ext_t *e, unsigned n, uint32_t bit, int *val) {
    const uint32_t lba = ext_lba(e, n, bit / 8u);
    if (!lba) return -1;
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return 0;
    *val = (s[(bit / 8u) % FS_SEC] >> (bit & 7u)) & 1u;
    return 1;
}

// v->ext のクラスタの並び（LCN）のビットを立てる・下ろす。1 セクタ書いたら FS_PENDING、終われば FS_DONE
static int clus_bits_step(fsvol_t *v, nw_t *x, bool set) {
    if (x->ri >= v->n_ext) return FS_DONE;
    if (v->ext[x->ri].lba == FS_SPARSE) { x->ri++; x->rk = 0; return FS_MORE; }
    const uint32_t per = FS_SEC * 8u;
    const uint32_t c0 = v->ext[x->ri].lba + x->rk;
    const uint32_t lba = ext_lba(x->bm, x->bm_n, c0 / 8u);
    if (!lba) { v->err = "NTFS: the cluster is beyond the bitmap"; return FS_ERR; }
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return FS_PENDING;
    memcpy(x->sec, s, FS_SEC);
    unsigned ri = x->ri; uint32_t rk = x->rk;
    while (ri < v->n_ext) {
        if (v->ext[ri].lba == FS_SPARSE) { ri++; rk = 0; continue; }
        const uint32_t c = v->ext[ri].lba + rk;
        if (c / per != c0 / per) break;
        if (set) x->sec[(c % per) / 8u] |= (uint8_t)(1u << (c & 7u));
        else     x->sec[(c % per) / 8u] &= (uint8_t)~(1u << (c & 7u));
        if (++rk >= v->ext[ri].n) { ri++; rk = 0; }
    }
    if (!fsc_write(v, lba, 1, x->sec)) return FS_PENDING;
    x->ri = ri; x->rk = rk;
    return FS_PENDING;
}

static int one_bit_step(fsvol_t *v, nw_t *x, const fs_ext_t *e, unsigned n, uint32_t bit, bool set) {
    const uint32_t lba = ext_lba(e, n, bit / 8u);
    if (!lba) { v->err = "NTFS: the bit is beyond the bitmap"; return FS_ERR; }
    const uint8_t *s = fsc_sector(v, lba);
    if (!s) return FS_PENDING;
    memcpy(x->sec, s, FS_SEC);
    if (set) x->sec[(bit / 8u) % FS_SEC] |= (uint8_t)(1u << (bit & 7u));
    else     x->sec[(bit / 8u) % FS_SEC] &= (uint8_t)~(1u << (bit & 7u));
    if (!fsc_write(v, lba, 1, x->sec)) return FS_PENDING;
    return FS_DONE;                                         // 呼び出し側は次の段へ（書き終わりは冒頭の io_on で待つ）
}

// ---- 空きクラスタを集める（$Bitmap。まず 1 続き、無ければ飛び飛び）----
static int nalloc_step(fsvol_t *v, nw_t *x) {
    const uint32_t per = FS_SEC * 8u;
    for (unsigned guard = 0; guard < 8u; guard++) {
        if (x->al_bit >= v->clus_count) {
            if (x->al_pass == 0) { x->al_pass = 1; x->al_bit = 0; x->al_got = 0; v->n_ext = 0; continue; }
            v->err = "the disk is full"; return FS_ERR;
        }
        const uint32_t lba = ext_lba(x->bm, x->bm_n, x->al_bit / 8u);
        if (!lba) { v->err = "NTFS: bad $Bitmap"; return FS_ERR; }
        const uint8_t *s = fsc_sector(v, lba);
        if (!s) return FS_PENDING;
        uint32_t end = (x->al_bit / per + 1u) * per;
        if (end > v->clus_count) end = v->clus_count;
        for (uint32_t b = x->al_bit; b < end; b++) {
            const unsigned byte = (b % per) / 8u;
            if ((b & 7u) == 0 && s[byte] == 0xFFu && b + 8u <= end) { b += 7u; if (!x->al_pass) x->al_len = 0; continue; }
            const bool used = (s[byte] >> (b & 7u)) & 1u;
            if (x->al_pass == 0) {
                if (used) { x->al_len = 0; continue; }
                if (!x->al_len) x->al_run = b;
                if (++x->al_len == x->need_clus) { v->ext[0].lba = x->al_run; v->ext[0].n = x->need_clus; v->n_ext = 1; return FS_DONE; }
            } else {
                if (used) continue;
                fs_ext_t *last = v->n_ext ? &v->ext[v->n_ext - 1u] : NULL;
                if (last && last->lba + last->n == b) last->n++;
                else {
                    if (v->n_ext >= NW_RUNS_MAX) { v->err = "NTFS: the free space is too fragmented"; return FS_ERR; }
                    v->ext[v->n_ext].lba = b; v->ext[v->n_ext].n = 1u; v->n_ext++;
                }
                if (++x->al_got == x->need_clus) return FS_DONE;
            }
        }
        x->al_bit = end;
    }
    return FS_MORE;
}
static void nalloc_begin(nw_t *x, uint32_t need) { x->need_clus = need; x->al_bit = 0; x->al_pass = 0; x->al_len = 0; x->al_got = 0; }

// ---- 索引の節 ----
// ルートの属性（INDEX_ROOT）と、その中の索引のヘッダ
static uint8_t *root_attr(nw_t *x, const fsvol_t *v) { return attr_at(x->prec, v->mft_rec_bytes, 0x90, true); }
static uint8_t *node_hdr(nw_t *x, const fsvol_t *v, int32_t blk, uint8_t *buf) {
    if (blk < 0) { uint8_t *a = root_attr(x, v); return a ? a + fs_rd16(a + 0x14) + 0x10 : NULL; }
    return buf + 0x18;
}
static bool hdr_has_sub(const uint8_t *h) { return (h[12] & 1u) != 0; }

// INDX ブロック blk の LBA（クラスタ >= ブロック）
static uint32_t blk_lba(const fsvol_t *v, const nw_t *x, uint32_t blk) {
    uint64_t byte = (uint64_t)blk * v->idx_rec_bytes;
    const uint32_t cb = FS_SEC << v->clus_shift;
    for (unsigned i = 0; i < x->ia_n; i++) {
        const uint64_t rb = (uint64_t)x->ia[i].n * cb;
        if (byte < rb) return lcn_lba(v, x->ia[i].lba) + (uint32_t)(byte / FS_SEC);
        byte -= rb;
    }
    return 0;
}
static uint64_t blk_vcn(const fsvol_t *v, uint32_t blk) { return ((uint64_t)blk * v->idx_rec_bytes) >> (9u + v->clus_shift); }
static int32_t vcn_blk(const fsvol_t *v, uint64_t vcn) { return (int32_t)((vcn << (9u + v->clus_shift)) / v->idx_rec_bytes); }

// INDX ブロックを読む（修正配列を当てて dst へ）
static int read_blk(fsvol_t *v, const nw_t *x, uint32_t blk, uint8_t *dst) {
    const uint32_t lba = blk_lba(v, x, blk);
    if (!lba) { v->err = "NTFS: the index block is out of range"; return -1; }
    if (!fsc_read(v, lba, v->idx_rec_bytes / FS_SEC, dst)) return 0;
    if (memcmp(dst, "INDX", 4) || !fixup(dst, v->idx_rec_bytes)) { v->err = "NTFS: broken index block"; return -1; }
    return 1;
}

static unsigned ent_len_of(const uint8_t *e) { return fs_rd16(e + 8); }
static bool ent_last(const uint8_t *e) { return (fs_rd16(e + 12) & 2u) != 0; }
static bool ent_sub(const uint8_t *e) { return (fs_rd16(e + 12) & 1u) != 0; }
static uint64_t ent_vcn(const uint8_t *e) { return fs_rd64(e + ent_len_of(e) - 8u); }

// 節の中で key を探す。found（同じ名前、大文字で）・降りる子（*sub_vcn、無ければ葉）・入れる位置（*off、ヘッダからの位置）
static int node_search(fsvol_t *v, nw_t *x, uint8_t *hdr, const uint16_t *key, unsigned kn, bool exact_ns, uint8_t ns,
                       uint32_t *off, bool *found, uint64_t *sub_vcn, bool *has_sub) {
    uint32_t o = fs_rd32(hdr);
    const uint32_t end = fs_rd32(hdr + 4);
    *found = false; *has_sub = false;
    while (o + 16u <= end) {
        uint8_t *e = hdr + o;
        const unsigned len = ent_len_of(e);
        if (len < 16u || o + len > end) { v->err = "NTFS: broken index entry"; return -1; }
        if (ent_last(e)) break;
        const unsigned kl = fs_rd16(e + 10);
        if (kl < 0x42u) { v->err = "NTFS: broken index key"; return -1; }
        const uint8_t *k = e + 16;
        bool ieq;
        const int c = collate(v, key, kn, k + 0x42, k[0x40], &ieq);
        if (exact_ns) {                                     // 消す: 名前（大文字小文字も）と名前空間がそろうもの
            if (c == 0 && k[0x41] == ns) { *found = true; *off = o; return 0; }
        } else if (ieq) { *found = true; *off = o; return 0; }
        if (c < 0) break;
        o += len;
    }
    *off = o;
    const uint8_t *e = hdr + o;
    if (o + 16u <= end && ent_sub(e)) { *has_sub = true; *sub_vcn = ent_vcn(e); }
    (void)x;
    return 0;
}

static bool blk_empty(const uint8_t *b) {
    const uint8_t *hdr = b + 0x18;
    return ent_last(hdr + fs_rd32(hdr));
}

// ---- 名前 ----
static bool nt_name_setup(const fsvol_t *v, nw_t *x) {
    if ((v->w_name_len == 1 && v->w_name[0] == '.') || (v->w_name_len == 2 && v->w_name[0] == '.' && v->w_name[1] == '.')) return false;
    x->nch = fs_utf8_to_utf16(v->w_name, v->w_name_len, x->u16, 255);
    if (!x->nch) return false;
    for (unsigned i = 0; i < x->nch; i++) {
        const uint16_t c = x->u16[i];
        if (c < 0x20u || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|') return false;
    }
    const uint16_t last = x->u16[x->nch - 1u];
    return last != ' ' && last != '.';                      // Win32 の名前は空白・点で終われない
}

// $FILE_NAME の値を dst へ。長さを返す
static unsigned build_fn(const fsvol_t *v, const nw_t *x, uint8_t *dst, uint64_t alloc, uint64_t size, uint32_t flags) {
    memset(dst, 0, 0x42);
    wr64(dst, (uint64_t)x->pno | ((uint64_t)x->pseq << 48));
    for (unsigned i = 0; i < 4u; i++) wr64(dst + 8u + 8u * i, NT_NOW(v));
    wr64(dst + 0x28, alloc); wr64(dst + 0x30, size);
    wr32(dst + 0x38, flags);                                // ARCHIVE（0x20）/ フォルダは「索引あり」（0x10000000）
    // 名前空間は POSIX（0）。Win32（1）は「別に DOS の名前がある長い名前」の意味で、8.3 の名前を作らないので使えない
    // （libntfs-3g は Win32 の名前の対の DOS の名前を探し、無いと消せなかった。ntfs-3g も POSIX で作る）
    dst[0x40] = (uint8_t)x->nch; dst[0x41] = 0;
    for (unsigned i = 0; i < x->nch; i++) wr16(dst + 0x42 + 2u * i, x->u16[i]);
    (void)v;
    return 0x42u + 2u * x->nch;
}

// 索引の項目（子なし）を x->ent へ
static void build_entry(nw_t *x, uint64_t ref, const uint8_t *fn, unsigned fnlen) {
    const unsigned len = (16u + fnlen + 7u) & ~7u;
    memset(x->ent, 0, len);
    wr64(x->ent, ref);
    wr16(x->ent + 8, len); wr16(x->ent + 10, fnlen); wr16(x->ent + 12, 0);
    memcpy(x->ent + 16, fn, fnlen);
    x->ent_len = len;
}

// ---- 属性を組み立てる ----
static unsigned put_resident(uint8_t *a, uint32_t type, uint16_t id, const uint8_t *val, unsigned vlen, bool indexed) {
    const unsigned len = (0x18u + vlen + 7u) & ~7u;
    memset(a, 0, len);
    wr32(a, type); wr32(a + 4, len);
    a[8] = 0; a[9] = 0; wr16(a + 10, 0x18); wr16(a + 12, 0); wr16(a + 14, id);
    wr32(a + 0x10, vlen); wr16(a + 0x14, 0x18); a[0x16] = indexed ? 1 : 0;
    if (vlen) memcpy(a + 0x18, val, vlen);
    return len;
}

// 非常駐の $DATA（名前なし）。入らなければ 0
static unsigned put_nonres_data(const fsvol_t *v, uint8_t *a, uint16_t id, const fs_ext_t *r, unsigned n, uint64_t size, int max) {
    uint64_t clus = 0;
    for (unsigned i = 0; i < n; i++) clus += r[i].n;
    if (max < 0x50) return 0;
    memset(a, 0, 0x40);
    const unsigned rl = encode_runs(r, n, a + 0x40, (unsigned)max - 0x40u - 8u);
    if (!rl) return 0;
    const unsigned len = (0x40u + rl + 7u) & ~7u;
    memset(a + 0x40 + rl, 0, len - 0x40u - rl);
    wr32(a, 0x80); wr32(a + 4, len); a[8] = 1; a[9] = 0; wr16(a + 10, 0x40); wr16(a + 12, 0); wr16(a + 14, id);
    wr64(a + 0x10, 0); wr64(a + 0x18, clus - 1u); wr16(a + 0x20, 0x40); wr16(a + 0x22, 0);
    const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
    wr64(a + 0x28, clus * cb); wr64(a + 0x30, size); wr64(a + 0x38, size);
    return len;
}

// 新しいファイルのレコードを x->trec に作る
static bool build_new_record(fsvol_t *v, nw_t *x) {
    uint8_t *r = x->trec;
    const unsigned rb = v->mft_rec_bytes, uc = rb / FS_SEC + 1u;
    memset(r, 0, rb);
    memcpy(r, "FILE", 4); wr16(r + 4, 0x30); wr16(r + 6, uc);
    wr16(r + 0x10, x->tseq); wr16(r + 0x12, 1);
    const unsigned first = (0x30u + 2u * uc + 7u) & ~7u;
    wr16(r + 0x14, first); wr16(r + 0x16, 1);
    wr32(r + 0x1C, rb);
    wr32(r + 0x2C, x->tno);
    wr16(r + 0x30, 1);                                      // 修正配列の番号（書くときに進める）
    unsigned off = first; uint16_t id = 0;
    uint8_t *si = x->si;
    memset(si, 0, sizeof x->si);
    for (unsigned i = 0; i < 4u; i++) wr64(si + 8u * i, NT_NOW(v));
    wr32(si + 0x20, v->w_kind == FS_WK_MKDIR ? 0u : 0x20u); wr32(si + 0x34, x->psec);   // フォルダは ARCHIVE を付けない
    off += put_resident(r + off, 0x10, id++, si, sizeof x->si, false);
    uint64_t alloc = 0;
    const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
    if (!x->resident) for (unsigned i = 0; i < v->n_ext; i++) alloc += (uint64_t)v->ext[i].n * cb;
    else alloc = (v->w_size + 7u) & ~7ull;
    uint8_t *fn = x->fn;
    const bool dir = v->w_kind == FS_WK_MKDIR;
    const unsigned fl = build_fn(v, x, fn, alloc, v->w_size, dir ? 0x10000000u : 0x20u);
    off += put_resident(r + off, 0x30, id++, fn, fl, true);
    if (dir) {                                              // フォルダ: 空の $I30 の INDEX_ROOT（$DATA は無い）
        const uint8_t *pra = root_attr(x, v);
        if (!pra || off + 0x50u + 8u > rb) return false;
        uint8_t *a = r + off;
        memset(a, 0, 0x50);
        wr32(a, 0x90); wr32(a + 4, 0x50); a[8] = 0; a[9] = 4; wr16(a + 10, 0x18); wr16(a + 14, id++);
        wr32(a + 0x10, 0x30); wr16(a + 0x14, 0x20);
        wr16(a + 0x18, '$'); wr16(a + 0x1A, 'I'); wr16(a + 0x1C, '3'); wr16(a + 0x1E, '0');
        uint8_t *val = a + 0x20;
        memcpy(val, pra + fs_rd16(pra + 0x14), 16);         // 索引の型（$FILE_NAME・照合）とブロックの大きさ
        wr32(val + 0x10, 0x10); wr32(val + 0x14, 0x20); wr32(val + 0x18, 0x20); val[0x1C] = 0;   // 索引のヘッダ（小さい索引、子なし）
        wr16(val + 0x20 + 8, 0x10); wr16(val + 0x20 + 12, 2);   // おしまいの項目
        off += 0x50u;
        if (off + 8u > rb) return false;
        wr32(r + off, 0xFFFFFFFFu); off += 8;
        wr16(r + 0x16, 3);                                  // 使用中 + フォルダ
        wr32(r + 0x18, off); wr16(r + 0x28, id);
        build_entry(x, (uint64_t)x->tno | ((uint64_t)x->tseq << 48), fn, fl);
        return true;
    }
    unsigned dl;
    if (x->resident) { if (off + 0x18u + (unsigned)v->w_size + 16u > rb) return false; dl = put_resident(r + off, 0x80, id++, x->buf, (unsigned)v->w_size, false); }
    else { dl = put_nonres_data(v, r + off, id++, v->ext, v->n_ext, v->w_size, (int)rb - (int)off - 8); if (!dl) return false; }
    off += dl;
    if (off + 8u > rb) return false;
    wr32(r + off, 0xFFFFFFFFu); off += 8;
    wr32(r + 0x18, off); wr16(r + 0x28, id);
    build_entry(x, (uint64_t)x->tno | ((uint64_t)x->tseq << 48), fn, fl);
    return true;
}

// 置き換え: 古いレコード（x->trec）の名前なし $DATA を新しいものにし、$FILE_NAME の大きさを直したレコードを x->node2 に作り、x->trec へ戻す
static bool rebuild_record(fsvol_t *v, nw_t *x) {
    const unsigned rb = v->mft_rec_bytes;
    uint8_t *src = x->trec, *dst = x->node2;
    const unsigned first = fs_rd16(src + 0x14);
    memcpy(dst, src, first);
    unsigned so = first, d = first;
    uint16_t id = fs_rd16(src + 0x28);
    bool put = false;
    uint64_t alloc = 0;
    const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
    if (!x->resident) for (unsigned i = 0; i < v->n_ext; i++) alloc += (uint64_t)v->ext[i].n * cb;
    else alloc = (v->w_size + 7u) & ~7ull;
    x->oldattr_len = 0;
    while (so + 16u <= rb) {
        const uint8_t *a = src + so;
        const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
        if (t == 0xFFFFFFFFu) break;
        if (len < 16u || so + len > rb) return false;
        const bool is_data = t == 0x80 && a[9] == 0;
        if (!put && (t > 0x80 || is_data || (t == 0x80 && a[9]))) {   // 名前なし $DATA の場所（種類の順、名前なしが先）
            unsigned dl;
            if (x->resident) { if (d + 0x18u + (unsigned)v->w_size + 16u > rb) return false; dl = put_resident(dst + d, 0x80, id, x->buf, (unsigned)v->w_size, false); }
            else dl = put_nonres_data(v, dst + d, id, v->ext, v->n_ext, v->w_size, (int)rb - (int)d - 8);
            if (!dl) return false;
            id++; d += dl; put = true;
        }
        if (is_data) {                                      // 古い $DATA は覚えて捨てる（クラスタを返すため）
            if (len > sizeof x->oldattr) return false;
            memcpy(x->oldattr, a, len); x->oldattr_len = len;
        } else {
            if (d + len + 8u > rb) return false;
            memcpy(dst + d, a, len);
            if (t == 0x30 && !a[8]) {                       // $FILE_NAME の大きさ
                uint8_t *val = dst + d + fs_rd16(a + 0x14);
                wr64(val + 0x28, alloc); wr64(val + 0x30, v->w_size);
            }
            if (t == 0x10 && !a[8] && fs_rd32(a + 0x10) >= 0x24u) {   // $STANDARD_INFORMATION: 書いた日時（作った日時は残す）とアーカイブの印
                uint8_t *val = dst + d + fs_rd16(a + 0x14);
                wr64(val + 0x08, NT_NOW(v)); wr64(val + 0x10, NT_NOW(v)); wr64(val + 0x18, NT_NOW(v));
                wr32(val + 0x20, fs_rd32(val + 0x20) | USBFAT_ATTR_ARCHIVE);
            }
            d += len;
        }
        so += len;
    }
    if (!put) {
        unsigned dl;
        if (x->resident) { if (d + 0x18u + (unsigned)v->w_size + 16u > rb) return false; dl = put_resident(dst + d, 0x80, id, x->buf, (unsigned)v->w_size, false); }
        else dl = put_nonres_data(v, dst + d, id, v->ext, v->n_ext, v->w_size, (int)rb - (int)d - 8);
        if (!dl) return false;
        id++; d += dl;
    }
    if (d + 8u > rb) return false;
    wr32(dst + d, 0xFFFFFFFFu); d += 8;
    memset(dst + d, 0, rb - d);
    wr32(dst + 0x18, d); wr16(dst + 0x28, id);
    memcpy(x->trec, dst, rb);
    return true;
}

// ---- 索引の節に項目を入れる・外す ----
// ルートへ（親のレコードの中）: 入らなければ false
static bool root_insert(const fsvol_t *v, nw_t *x, uint32_t off, const uint8_t *e, unsigned len) {
    uint8_t *r = x->prec;
    const unsigned used = fs_rd32(r + 0x18);
    if (used + len > v->mft_rec_bytes) return false;
    uint8_t *a = root_attr(x, v);
    uint8_t *hdr = a + fs_rd16(a + 0x14) + 0x10;
    uint8_t *at = hdr + off;
    memmove(at + len, at, (size_t)(r + used - at));
    memcpy(at, e, len);
    wr32(a + 4, fs_rd32(a + 4) + len); wr32(a + 0x10, fs_rd32(a + 0x10) + len);
    wr32(hdr + 4, fs_rd32(hdr + 4) + len); wr32(hdr + 8, fs_rd32(hdr + 8) + len);
    wr32(r + 0x18, used + len);
    return true;
}
static void root_remove(const fsvol_t *v, nw_t *x, uint32_t off, unsigned len) {
    uint8_t *r = x->prec;
    const unsigned used = fs_rd32(r + 0x18);
    uint8_t *a = root_attr(x, v);
    uint8_t *hdr = a + fs_rd16(a + 0x14) + 0x10;
    uint8_t *at = hdr + off;
    memmove(at, at + len, (size_t)(r + used - at - len));
    memset(r + used - len, 0, len);
    wr32(a + 4, fs_rd32(a + 4) - len); wr32(a + 0x10, fs_rd32(a + 0x10) - len);
    wr32(hdr + 4, fs_rd32(hdr + 4) - len); wr32(hdr + 8, fs_rd32(hdr + 8) - len);
    wr32(r + 0x18, used - len);
}
static bool blk_insert(fsvol_t *v, uint8_t *b, uint32_t off, const uint8_t *e, unsigned len) {
    uint8_t *hdr = b + 0x18;
    const uint32_t il = fs_rd32(hdr + 4), al = fs_rd32(hdr + 8);
    if (il + len > al) return false;
    memmove(hdr + off + len, hdr + off, il - off);
    memcpy(hdr + off, e, len);
    wr32(hdr + 4, il + len);
    (void)v;
    return true;
}
static void blk_remove(uint8_t *b, uint32_t off, unsigned len) {
    uint8_t *hdr = b + 0x18;
    const uint32_t il = fs_rd32(hdr + 4);
    memmove(hdr + off, hdr + off + len, il - off - len);
    memset(hdr + il - len, 0, len);
    wr32(hdr + 4, il - len);
}

// 新しい INDX ブロックの空の形（ヘッダと、おしまいの項目）
static void blk_init(const fsvol_t *v, uint8_t *b, uint32_t blk, bool internal, uint64_t end_sub) {
    const unsigned ib = v->idx_rec_bytes, uc = ib / FS_SEC + 1u;
    memset(b, 0, ib);
    memcpy(b, "INDX", 4); wr16(b + 4, 0x28); wr16(b + 6, uc);
    wr64(b + 0x10, blk_vcn(v, blk));
    wr16(b + 0x28, 1);
    const unsigned eo = ((0x28u + 2u * uc + 7u) & ~7u) - 0x18u;
    uint8_t *hdr = b + 0x18;
    wr32(hdr, eo); wr32(hdr + 8, ib - 0x18u); hdr[12] = internal ? 1 : 0;
    uint8_t *e = hdr + eo;
    const unsigned el = internal ? 0x18u : 0x10u;
    wr16(e + 8, el); wr16(e + 12, internal ? 3u : 2u);
    if (internal) wr64(e + 0x10, end_sub);
    wr32(hdr + 4, eo + el);
}

// 項目の写しを作る（子を付ける・外す）。dst に書いた長さ
static unsigned ent_with_sub(uint8_t *dst, const uint8_t *e, bool sub, uint64_t vcn) {
    const unsigned len = ent_len_of(e), base = ent_sub(e) ? len - 8u : len;
    memcpy(dst, e, base);
    uint16_t fl = (uint16_t)(fs_rd16(e + 12) & ~1u);
    if (sub) { fl |= 1u; wr64(dst + base, vcn); wr16(dst + 8, base + 8u); }
    else wr16(dst + 8, base);
    wr16(dst + 12, fl);
    return sub ? base + 8u : base;
}

// ---- 書く ----
static void nw_end(fsvol_t *v) {
    if (!v->xw) return;
    if (v->io_on && v->io_kind == 2 && !v->free_on_io) v->free_on_io = (uint8_t *)v->xw;
    else if (!(v->io_on && v->io_kind == 2)) app_free(v->xw);
    v->xw = NULL;
}

static nw_t *nw_get(fsvol_t *v) {
    if (!v->xw) {
        // フル構成で SRAM の最大空きが 45KB を切る。足りなければ PSRAM に取る（2026-11-05）
        const size_t nw_bytes = sizeof(nw_t);
        if (app_sram_largest() < nw_bytes) v->xw = app_alloc_psram(nw_bytes, 4, "ntfs write");
        else                                 v->xw = app_alloc(nw_bytes, 4, "ntfs write");
        if (!v->xw && app_sram_reclaim()) v->xw = app_alloc(nw_bytes, 4, "ntfs write");   // 45KB: ファイラーの一覧の置き場を返してもらって取り直す（2026-10-31）
        if (!v->xw) return NULL;
        memset(v->xw, 0, offsetof(nw_t, out));
    }
    return (nw_t *)v->xw;
}

// 確かめ・下ごしらえ（作る・消すで共通）。FS_DONE で N_DECIDE へ
static int nw_common(fsvol_t *v, nw_t *x) {
    int r;
    switch (x->ph) {
    case N_START:
        if ((FS_SEC << v->clus_shift) < v->idx_rec_bytes || (FS_SEC << v->clus_shift) < v->mft_rec_bytes) {
            v->err = "NTFS: writing needs clusters >= 4 KB"; return FS_ERR;
        }
        if (!nt_name_setup(v, x)) { v->err = x->del ? "not found" : "the name cannot be used"; return FS_ERR; }
        x->ph = v->nt_checked ? N_UPCASE : N_VOL;
        if (v->nt_checked && v->nt_refuse) { v->err = v->nt_refuse; return FS_ERR; }
        return FS_MORE;
    case N_VOL: {                                           // $Volume: NTFS 3.x。dirty はここでは断らず、$LogFile を見てから決める
        if ((r = read_rec(v, 3, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        const uint8_t *a = attr_at(x->trec, v->mft_rec_bytes, 0x70, false);
        if (!a || a[8] || fs_rd32(a + 0x10) < 12u) { v->nt_checked = true; v->nt_refuse = "NTFS: no volume information"; v->err = v->nt_refuse; return FS_ERR; }
        const uint8_t *val = a + fs_rd16(a + 0x14);
        if (val[8] != 3) { v->nt_checked = true; v->nt_refuse = "NTFS: only version 3.x can be written"; v->err = v->nt_refuse; return FS_ERR; }
        x->vol_dirty = (fs_rd16(val + 0x0A) & 0x0001u) != 0;
        x->ph = N_LOG;
        return FS_MORE;
    }
    case N_LOG: {                                           // $LogFile: きれいに閉じたか。空なら安全に clean 印を直す（2026-11-09）
        if (!x->k) {
            if ((r = read_rec(v, 2, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
            const uint8_t *d = attr_at(x->trec, v->mft_rec_bytes, 0x80, false);
            unsigned n;
            if (!d || !d[8] || !runs_lcn(d, x->bm, NW_RUNS_MAX, &n) || !n || x->bm[0].lba == FS_SPARSE) {
                v->nt_checked = true; v->nt_refuse = "NTFS: no $LogFile"; v->err = v->nt_refuse; return FS_ERR;
            }
            x->k = lcn_lba(v, x->bm[0].lba);
        }
        if (!fsc_read(v, x->k, 8, x->node)) return FS_PENDING;
        x->log_lba = x->k; x->k = 0;
        bool all_ff = true;
        for (unsigned i = 0; i < 4096u; i++) if (x->node[i] != 0xFFu) { all_ff = false; break; }
        bool clean = all_ff, empty = all_ff, parsed = all_ff;
        uint64_t cur = 0, restart = 0, oldest = 0;
        unsigned inuse = 0xFFFFu, flags = 0, ps = 0;
        if (!all_ff && !memcmp(x->node, "RSTR", 4)) {
            ps = fs_rd32(x->node + 0x10);
            if (ps >= FS_SEC && ps <= 4096u && fixup(x->node, ps)) {
                const unsigned ra = fs_rd16(x->node + 0x18);
                if (ra + 0x30u <= ps) {
                    parsed = true;
                    const uint8_t *p = x->node + ra;
                    cur = fs_rd64(p);
                    inuse = fs_rd16(p + 12);
                    flags = fs_rd16(p + 14);
                    clean = (inuse == 0xFFFFu) || (flags & 0x0002u);
                    empty = false;
                    if (!clean) {                           // クライアントの再開位置と現在位置が同じなら、やり直す記録は無い
                        const unsigned caoff = fs_rd16(p + 22);
                        if (inuse != 0xFFFFu && caoff + (inuse + 1u) * 0xA0u <= ps - ra) {
                            const uint8_t *c = p + caoff + inuse * 0xA0u;
                            oldest = fs_rd64(c);
                            restart = fs_rd64(c + 8);
                            empty = (restart == cur && oldest == cur);
                        }
                    }
                }
            }
        }
        if (!parsed) {
            v->nt_checked = true;
            v->nt_refuse = "NTFS: cannot read the $LogFile restart area";
            v->err = v->nt_refuse;
            return FS_ERR;
        }
        x->log_ps = (uint16_t)ps;
        x->log_fix = (!clean && empty);
        if (!clean && !empty) {
            snprintf(v->nt_reason, sizeof v->nt_reason,
                     "NTFS: unclean log with pending records (cur=%llx restart=%llx oldest=%llx inuse=%u flags=%x) -- run chkdsk /f on Windows",
                     (unsigned long long)cur, (unsigned long long)restart, (unsigned long long)oldest, inuse, flags);
            v->nt_checked = true; v->nt_refuse = v->nt_reason; v->err = v->nt_refuse;
            return FS_ERR;
        }
        if (x->log_fix && ((uint64_t)x->bm[0].n << v->clus_shift) < 2u * (ps / FS_SEC)) {   // 2 枚目のリスタートページが同じ連続した所に無い
            snprintf(v->nt_reason, sizeof v->nt_reason, "NTFS: the $LogFile restart pages are not contiguous (%lu clusters)", (unsigned long)x->bm[0].n);
            v->nt_checked = true; v->nt_refuse = v->nt_reason; v->err = v->nt_refuse;
            return FS_ERR;
        }
        if (x->log_fix) { x->ph = N_LOG2; return FS_MORE; }
        if (x->vol_dirty) { x->ph = N_VOL_FIX; return FS_MORE; }
        v->nt_checked = true;
        x->ph = N_UPCASE;
        return FS_MORE;
    }
    case N_LOG2: {                                          // 2 枚目のリスタートページも確かめてから、両方の clean 印を書く
        if (!fsc_read(v, x->log_lba + x->log_ps / FS_SEC, x->log_ps / FS_SEC, x->node2)) return FS_PENDING;
        const unsigned ra2 = memcmp(x->node2, "RSTR", 4) ? 0u : fs_rd16(x->node2 + 0x18);
        if (!ra2 || ra2 + 0x30u > x->log_ps || !fixup(x->node2, x->log_ps)) {
            v->nt_checked = true;
            v->nt_refuse = "NTFS: cannot read the second $LogFile restart page";
            v->err = v->nt_refuse;
            return FS_ERR;
        }
        uint8_t *p2 = x->node2 + ra2;
        {   // 2 枚目も「やり直す記録が無い」ことを確かめる（1 枚目だけ見て直さない）
            const uint64_t cur2 = fs_rd64(p2);
            const unsigned inuse2 = fs_rd16(p2 + 12), flags2 = fs_rd16(p2 + 14);
            bool ok2 = (inuse2 == 0xFFFFu) || (flags2 & 0x0002u);
            if (!ok2) {
                const unsigned caoff2 = fs_rd16(p2 + 22);
                if (inuse2 != 0xFFFFu && caoff2 + (inuse2 + 1u) * 0xA0u <= x->log_ps - ra2) {
                    const uint8_t *c2 = p2 + caoff2 + inuse2 * 0xA0u;
                    ok2 = (fs_rd64(c2) == cur2) && (fs_rd64(c2 + 8) == cur2);
                }
            }
            if (!ok2) {
                v->nt_checked = true;
                v->nt_refuse = "NTFS: the second $LogFile restart page has pending records -- run chkdsk /f on Windows";
                v->err = v->nt_refuse;
                return FS_ERR;
            }
        }
        uint8_t *p1 = x->node + fs_rd16(x->node + 0x18);
        wr16(p1 + 14, fs_rd16(p1 + 14) | 0x0002u);
        wr16(p2 + 14, fs_rd16(p2 + 14) | 0x0002u);
        x->ph = N_LOG_FIX1;
        return FS_MORE;
    }
    case N_LOG_FIX1:
        if (v->io_on) return FS_PENDING;                 // x->out を書き込み中に上書きしない
        if (!put_fixed(v, x, x->node, x->log_ps, x->log_lba)) return FS_PENDING;
        x->ph = N_LOG_WAIT1;
        return FS_MORE;
    case N_LOG_WAIT1:
        if (v->io_on) return FS_PENDING;
        x->ph = N_LOG_FIX2;
        return FS_MORE;
    case N_LOG_FIX2:
        if (v->io_on) return FS_PENDING;
        if (!put_fixed(v, x, x->node2, x->log_ps, x->log_lba + x->log_ps / FS_SEC)) return FS_PENDING;
        x->ph = N_LOG_WAIT2;
        return FS_MORE;
    case N_LOG_WAIT2:
        if (v->io_on) return FS_PENDING;
        printf("[ntfs] repaired the $LogFile clean flag (no pending records)\n");
        if (x->vol_dirty) { x->ph = N_VOL_FIX; return FS_MORE; }
        v->nt_checked = true; v->nt_refuse = NULL;
        x->ph = N_UPCASE;
        return FS_MORE;
    case N_VOL_FIX: {                                       // dirty の印を消す（ログにやり直す記録が無いことを確かめたあとだけ）
        if (v->io_on) return FS_PENDING;                 // 直前の書き込みが終わるまで x->out を触らない
        if ((r = read_rec(v, 3, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        uint8_t *a = attr_at(x->trec, v->mft_rec_bytes, 0x70, false);
        if (!a || a[8] || fs_rd32(a + 0x10) < 12u) {
            v->nt_checked = true; v->nt_refuse = "NTFS: no volume information"; v->err = v->nt_refuse; return FS_ERR;
        }
        uint8_t *val = a + fs_rd16(a + 0x14);
        wr16(val + 0x0A, fs_rd16(val + 0x0A) & ~0x0001u);
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, 3))) return FS_PENDING;
        printf("[ntfs] cleared the volume dirty flag\n");
        x->ph = N_VOL_MIRR;
        return FS_MORE;
    }
    case N_VOL_MIRR: {                                      // $MFTMirr のレコード 3 も同じ中身に（2026-11-13 精査: 本体だけ直すと
        if (v->io_on) return FS_PENDING;                    // chkdsk が写しの違いを直しに行き、古い dirty の印を戻すことがあった）
        const uint64_t off = 3ull * v->mft_rec_bytes;       // 写しは 4 レコードが続けて並ぶ（先頭のクラスタから）
        if (v->mftmirr_lcn && v->mft_rec_bytes >= FS_SEC) {
            const uint32_t lba = (uint32_t)(v->part_lba + (v->mftmirr_lcn << v->clus_shift) + off / FS_SEC);
            if (!fsc_write(v, lba, v->mft_rec_bytes / FS_SEC, x->out)) return FS_PENDING;   // x->out は本体へ書いたのと同じ（USN も同じ）
        }
        x->ph = N_VOL_MIRR_WAIT;
        return FS_MORE;
    }
    case N_VOL_MIRR_WAIT:
        if (v->io_on) return FS_PENDING;
        v->nt_checked = true; v->nt_refuse = NULL;
        x->ph = N_UPCASE;
        return FS_MORE;
    case N_UPCASE:                                          // $UpCase（10）を PSRAM へ（最初に書くとき 1 回）
        if (!v->upcase_ok) {                                // 【2026-10-09】読み出し待ちから戻ったら続きを読む（upcase があっても途中のことがある）
            if (!x->k) {
                if ((r = read_rec(v, 10, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
                const uint8_t *d = attr_at(x->trec, v->mft_rec_bytes, 0x80, false);
                unsigned n;
                if (!d || !d[8] || fs_rd64(d + 0x30) < 131072u || !runs(v, d, x->mb, 32, &n) || !n) { v->err = "NTFS: no $UpCase"; return FS_ERR; }
                x->mb_n = n;
                if (!v->upcase) v->upcase = app_alloc_psram_any(131072u, 4, "ntfs upcase");
                if (!v->upcase) { v->err = "no memory (PSRAM)"; return FS_ERR; }
                x->k = 1;
            }
            for (unsigned guard = 0; guard < 4u && x->k - 1u < 131072u; guard++) {
                const uint32_t off = x->k - 1u;
                const uint32_t lba = ext_lba(x->mb, x->mb_n, off);
                if (!lba) { v->err = "NTFS: bad $UpCase"; return FS_ERR; }
                if (!fsc_read(v, lba, 8, x->node)) return FS_PENDING;
                memcpy((uint8_t *)v->upcase + off, x->node, 4096);
                x->k += 4096u;
            }
            if (x->k - 1u < 131072u) return FS_MORE;
            x->k = 0;
            v->upcase_ok = true;
        }
        x->ph = N_BITMAPS;
        return FS_MORE;
    case N_BITMAPS: {                                       // $MFT の $BITMAP と $Bitmap の場所
        if ((r = read_rec(v, 0, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        const uint8_t *b = attr_at(x->trec, v->mft_rec_bytes, 0xB0, false);
        const uint8_t *d = attr_at(x->trec, v->mft_rec_bytes, 0x80, false);
        unsigned n;
        if (!b || !b[8] || !d || !d[8] || !runs(v, b, x->mb, 32, &n) || !n) { v->err = "NTFS: unsupported $MFT bitmap"; return FS_ERR; }
        x->mb_n = n;
        x->nrec = (uint32_t)(fs_rd64(d + 0x30) / v->mft_rec_bytes);
        const uint32_t bmbytes = (uint32_t)fs_rd64(b + 0x30);
        if (bmbytes * 8u < x->nrec) x->nrec = bmbytes * 8u;
        if ((r = read_rec(v, 6, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        const uint8_t *bd = attr_at(x->trec, v->mft_rec_bytes, 0x80, false);
        if (!bd || !bd[8] || !runs(v, bd, x->bm, NW_RUNS_MAX, &n) || !n) { v->err = "NTFS: bad $Bitmap"; return FS_ERR; }
        x->bm_n = n;
        x->ph = N_PARENT;
        return FS_MORE;
    }
    case N_PARENT: {                                        // 親のフォルダのレコード
        x->pno = v->node.a;
        if ((r = read_rec(v, x->pno, x->prec)) <= 0) return r ? FS_ERR : FS_PENDING;
        if (attr_at(x->prec, v->mft_rec_bytes, 0x20, false)) { v->err = "NTFS: the folder has an attribute list (not supported)"; return FS_ERR; }
        x->pseq = fs_rd16(x->prec + 0x10);
        const uint8_t *si = attr_at(x->prec, v->mft_rec_bytes, 0x10, false);
        x->psec = si && !si[8] && fs_rd32(si + 0x10) >= 0x48u ? fs_rd32(si + fs_rd16(si + 0x14) + 0x34) : 0;
        uint8_t *ra = root_attr(x, v);
        if (!ra || ra[8] || fs_rd32(ra + fs_rd16(ra + 0x14)) != 0x30 || fs_rd32(ra + fs_rd16(ra + 0x14) + 4) != 1) { v->err = "NTFS: not a file name index"; return FS_ERR; }
        if (fs_rd32(ra + fs_rd16(ra + 0x14) + 8) != v->idx_rec_bytes) { v->err = "NTFS: unexpected index block size"; return FS_ERR; }
        const uint8_t *ia = attr_at(x->prec, v->mft_rec_bytes, 0xA0, true);
        x->has_ia = ia != NULL; x->ia_n = 0; x->ia_bytes = 0;
        if (ia) {
            if (!ia[8] || !runs_lcn(ia, x->ia, NW_RUNS_MAX, &x->ia_n)) { v->err = "NTFS: bad index allocation"; return FS_ERR; }
            x->ia_bytes = fs_rd64(ia + 0x30);
            const uint8_t *ib = attr_at(x->prec, v->mft_rec_bytes, 0xB0, true);
            if (!ib || ib[8]) { v->err = "NTFS: unsupported index bitmap"; return FS_ERR; }
        }
        x->ph = N_SEARCH; x->cur = -1; x->depth = 0; x->node_blk = -2;
        return FS_MORE;
    }
    case N_SEARCH: {                                        // B 木をたどって、同じ名前か入れる所を探す
        uint8_t *hdr;
        if (x->cur >= 0) {
            if (x->node_blk != x->cur) {
                if ((r = read_blk(v, x, (uint32_t)x->cur, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
                x->node_blk = x->cur;
            }
            hdr = x->node + 0x18;
        } else hdr = node_hdr(x, v, -1, NULL);
        if (!hdr) { v->err = "NTFS: no index root"; return FS_ERR; }   // 壊れたレコード（GCC の -fanalyzer、2026-11-01）
        uint32_t off; bool found, has_sub; uint64_t sub = 0;
        if (node_search(v, x, hdr, x->u16, x->nch, x->del && x->n_dnames, x->del && x->n_dnames ? x->dnames[x->dname_i][0x41] : 0,
                        &off, &found, &sub, &has_sub) < 0) return FS_ERR;
        if (x->depth >= NW_DEPTH) { v->err = "NTFS: the index is too deep"; return FS_ERR; }
        x->path[x->depth].blk = x->cur; x->path[x->depth].off = off; x->depth++;
        if (found) {
            const uint8_t *e = hdr + off;
            x->found = true; x->found_ref = fs_rd64(e) & 0xFFFFFFFFFFFFull; x->found_ns = e[16 + 0x41];
            x->found_dir = (fs_rd32(e + 16 + 0x38) & 0x10000000u) != 0;
            x->tseq = (uint16_t)(fs_rd64(e) >> 48);
            return FS_DONE;
        }
        if (has_sub) { x->cur = vcn_blk(v, sub); return FS_MORE; }
        x->found = false;
        return FS_DONE;
    }
    default:
        return FS_DONE;
    }
}

// ---- 索引に x->ent を入れる（x->path[x->lvl] の節の off の前へ）。I_* の段 ----
static int nw_insert(fsvol_t *v, nw_t *x) {
    int r;
    switch (x->ph) {
    case I_LOAD: {
        const nw_step_t *s = &x->path[x->lvl];
        if (s->blk >= 0 && x->node_blk != s->blk) {
            if ((r = read_blk(v, x, (uint32_t)s->blk, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
            x->node_blk = s->blk;
        }
        x->ph = I_INSERT;
        return FS_MORE;
    }
    case I_INSERT: {
        const nw_step_t *s = &x->path[x->lvl];
        if (s->blk < 0) {
            if (root_insert(v, x, s->off, x->ent, x->ent_len)) { x->ph = I_WRITE_P; x->k = 0; return FS_MORE; }
            // ルートに入らない: 中身を新しいブロック（x->node に組み、番号は I_WRITE_NB で決める）へ移し、ルートは「おしまいの項目 + 子」
            // だけにする。【2026-10-09】先にルートを縮める（縮めないと、INDEX_ALLOCATION・$BITMAP を足す空きが親のレコードに無い）
            uint8_t *ra = root_attr(x, v), *hdr = ra + fs_rd16(ra + 0x14) + 0x10;
            const bool internal = hdr_has_sub(hdr);
            const uint32_t eo = fs_rd32(hdr), il = fs_rd32(hdr + 4);
            blk_init(v, x->node, 0, internal, 0);
            uint8_t *nh = x->node + 0x18;
            const uint32_t neo = fs_rd32(nh);
            if (neo + (il - eo) > fs_rd32(nh + 8)) { v->err = "NTFS: the index root is too large"; return FS_ERR; }
            memcpy(nh + neo, hdr + eo, il - eo);            // おしまいの項目まで
            wr32(nh + 4, neo + (il - eo));
            x->node_blk = -3;                               // ブロックとしてはまだ番号が無い
            x->k = blk_insert(v, x->node, s->off - eo + neo, x->ent, x->ent_len) ? 1u : 3u;   // 3 = 移しても入らない: あとで探し直す
            uint8_t endent[0x18];
            memset(endent, 0, sizeof endent);
            wr16(endent + 8, 0x18); wr16(endent + 12, 3);
            root_remove(v, x, eo, il - eo);
            hdr = root_attr(x, v); hdr = hdr + fs_rd16(hdr + 0x14) + 0x10;
            hdr[12] |= 1u;
            if (!root_insert(v, x, eo, endent, sizeof endent)) { v->err = "NTFS: the folder record is full"; return FS_ERR; }
        } else {
            if (blk_insert(v, x->node, s->off, x->ent, x->ent_len)) { x->ph = I_WRITE_N; x->k = 0; return FS_MORE; }
            x->k = 2;                                       // 2 = ブロックを分ける
        }
        x->ph = I_NEWBLK;
        return FS_MORE;
    }
    case I_NEWBLK: {                                        // 空いている INDX ブロックを探す（無ければ伸ばす）
        if (!x->has_ia) { x->ph = I_EXTEND_ALLOC; nalloc_begin(x, v->idx_rec_bytes >> (9u + v->clus_shift)); return FS_MORE; }
        uint8_t *ib = attr_at(x->prec, v->mft_rec_bytes, 0xB0, true);
        const uint8_t *bv = ib + fs_rd16(ib + 0x14);
        const uint32_t nblk = (uint32_t)(x->ia_bytes / v->idx_rec_bytes), bl = fs_rd32(ib + 0x10);
        x->node2_blk = -1;
        for (uint32_t b = 0; b < nblk && b / 8u < bl; b++) if (!(bv[b / 8u] & (1u << (b & 7u)))) { x->node2_blk = (int32_t)b; break; }
        if (x->node2_blk < 0) { x->ph = I_EXTEND_ALLOC; nalloc_begin(x, v->idx_rec_bytes >> (9u + v->clus_shift)); return FS_MORE; }
        x->ph = I_WRITE_NB;                                 // 分ける・移すのは I_WRITE_NB の手前で
        x->rk = 0;
        return FS_MORE;
    }
    case I_EXTEND_ALLOC:                                    // INDEX_ALLOCATION を 1 ブロック伸ばす: クラスタを取る
        if ((r = nalloc_step(v, x)) != FS_DONE) return r;
        x->ri = 0; x->rk = 0;
        x->ph = I_EXTEND_BITMAP;
        return FS_MORE;
    case I_EXTEND_BITMAP: {                                 // $Bitmap を立て、親のレコードの INDEX_ALLOCATION と $BITMAP を伸ばす
        if ((r = clus_bits_step(v, x, true)) != FS_DONE) return r;
        const uint32_t nb = (uint32_t)(x->ia_bytes / v->idx_rec_bytes);
        for (unsigned i = 0; i < v->n_ext; i++) {           // ランを足す（前のランの隣ならつなぐ）
            if (x->ia_n && x->ia[x->ia_n - 1u].lba + x->ia[x->ia_n - 1u].n == v->ext[i].lba) x->ia[x->ia_n - 1u].n += v->ext[i].n;
            else { if (x->ia_n >= NW_RUNS_MAX) { v->err = "NTFS: the index is too fragmented"; return FS_ERR; } x->ia[x->ia_n++] = v->ext[i]; }
        }
        x->ia_bytes += v->idx_rec_bytes;
        // 親のレコードを組み直す: INDEX_ALLOCATION と $BITMAP（無ければ作る）を新しい形にし、ほかの属性はそのまま。
        // 並び: 種類の順（0xA0 の前に置く属性 -> INDEX_ALLOCATION -> 0xA0 と 0xB0 の間 -> $BITMAP -> 残り）
        uint8_t *rr = x->prec; const unsigned rb = v->mft_rec_bytes;
        uint8_t *nr = x->node2;
        const uint8_t *old_ia = attr_at(rr, rb, 0xA0, true), *old_bm = attr_at(rr, rb, 0xB0, true);
        uint16_t id = fs_rd16(rr + 0x28);
        const uint16_t ia_id = old_ia ? fs_rd16(old_ia + 14) : id++;
        const uint16_t bm_id = old_bm ? fs_rd16(old_bm + 14) : id++;
        uint8_t *bmval = x->tmp;                            // 作業場は nw_t（スタックを食わない。2026-11-19）
        const unsigned bmcap = 8u * 16u;
        unsigned bml = 0;
        if (old_bm) { bml = fs_rd32(old_bm + 0x10); if (bml > bmcap) { v->err = "NTFS: the index bitmap is too large"; return FS_ERR; } memcpy(bmval, old_bm + fs_rd16(old_bm + 0x14), bml); }
        if (nb / 8u >= bml) { if (bml + 8u > bmcap) { v->err = "NTFS: the index bitmap is too large"; return FS_ERR; } memset(bmval + bml, 0, 8); bml += 8; }
        // 新しい INDEX_ALLOCATION と $BITMAP（x->out を作業に使う。書き出しの途中ではない: 冒頭で読み書きの終わりを待っている）
        uint8_t *iab = x->out, *bmb = x->out + 2048;
        memset(iab, 0, 0x48);
        const unsigned rl = encode_runs(x->ia, x->ia_n, iab + 0x48, 2048u - 0x48u - 8u);
        if (!rl) { v->err = "NTFS: the index is too fragmented"; return FS_ERR; }
        const unsigned ial = (0x48u + rl + 7u) & ~7u;
        memset(iab + 0x48 + rl, 0, ial - 0x48u - rl);
        wr32(iab, 0xA0); wr32(iab + 4, ial); iab[8] = 1; iab[9] = 4; wr16(iab + 10, 0x40); wr16(iab + 14, ia_id);
        wr64(iab + 0x18, (x->ia_bytes >> (9u + v->clus_shift)) - 1u); wr16(iab + 0x20, 0x48);
        wr64(iab + 0x28, x->ia_bytes); wr64(iab + 0x30, x->ia_bytes); wr64(iab + 0x38, x->ia_bytes);
        wr16(iab + 0x40, '$'); wr16(iab + 0x42, 'I'); wr16(iab + 0x44, '3'); wr16(iab + 0x46, '0');
        const unsigned bmlen = (0x20u + bml + 7u) & ~7u;
        memset(bmb, 0, bmlen);
        wr32(bmb, 0xB0); wr32(bmb + 4, bmlen); bmb[9] = 4; wr16(bmb + 10, 0x18); wr16(bmb + 14, bm_id);
        wr32(bmb + 0x10, bml); wr16(bmb + 0x14, 0x20);
        wr16(bmb + 0x18, '$'); wr16(bmb + 0x1A, 'I'); wr16(bmb + 0x1C, '3'); wr16(bmb + 0x1E, '0');
        memcpy(bmb + 0x20, bmval, bml);
        const unsigned first = fs_rd16(rr + 0x14);
        memcpy(nr, rr, first);
        unsigned so = first, d = first;
        bool done_ia = false, done_bm = false;
        for (;;) {
            const uint8_t *a = so + 16u <= rb ? rr + so : NULL;
            const uint32_t t = a ? fs_rd32(a) : 0xFFFFFFFFu, len = a ? fs_rd32(a + 4) : 0;
            if (!done_ia && t > 0xA0) {                     // ここで INDEX_ALLOCATION を置く
                if (d + ial + 8u > rb) { v->err = "NTFS: the folder record is full"; return FS_ERR; }
                memcpy(nr + d, iab, ial); d += ial; done_ia = true;
            }
            if (!done_bm && t > 0xB0) {
                if (d + bmlen + 8u > rb) { v->err = "NTFS: the folder record is full"; return FS_ERR; }
                memcpy(nr + d, bmb, bmlen); d += bmlen; done_bm = true;
            }
            if (t == 0xFFFFFFFFu) break;
            if (len < 16u || so + len > rb) { v->err = "NTFS: broken folder record"; return FS_ERR; }
            if (!((t == 0xA0 || t == 0xB0) && a[9] == 4)) {   // 元の $I30 の 2 つは作り直したものに替える
                if (d + len + 8u > rb) { v->err = "NTFS: the folder record is full"; return FS_ERR; }
                memcpy(nr + d, a, len); d += len;
            }
            so += len;
        }
        wr32(nr + d, 0xFFFFFFFFu); d += 8;
        memset(nr + d, 0, rb - d);
        wr32(nr + 0x18, d); wr16(nr + 0x28, id);
        memcpy(x->prec, nr, rb);
        x->has_ia = true;
        x->node2_blk = (int32_t)nb;
        x->ph = I_WRITE_NB;
        x->rk = 0;
        return FS_MORE;
    }
    case I_WRITE_NB: {
        // 新しいブロック x->node2_blk を作る（ルートを移す / ブロックを分ける）。親のレコードの $BITMAP に印を付ける
        if (x->rk == 0) {
            uint8_t *ib = attr_at(x->prec, v->mft_rec_bytes, 0xB0, true);
            uint8_t *bv = ib + fs_rd16(ib + 0x14);
            bv[(uint32_t)x->node2_blk / 8u] |= (uint8_t)(1u << ((uint32_t)x->node2_blk & 7u));
            const nw_step_t *s = &x->path[x->lvl];
            if (x->k == 1 || x->k == 3) {                   // ルートを移す: I_INSERT で組んだ x->node に番号を入れ、ルートのおしまいの項目の子を指す
                memcpy(x->node2, x->node, v->idx_rec_bytes);
                wr64(x->node2 + 0x10, blk_vcn(v, (uint32_t)x->node2_blk));
                uint8_t *ra = root_attr(x, v), *hdr = ra + fs_rd16(ra + 0x14) + 0x10;
                uint8_t *e = hdr + fs_rd32(hdr);
                wr64(e + ent_len_of(e) - 8u, blk_vcn(v, (uint32_t)x->node2_blk));
                x->node_blk = -2;
            } else {                                        // ブロックを分ける: x->node（x->path[lvl] の節）+ 入れる項目を、左（新）と右（元）へ
                uint8_t *hdr = x->node + 0x18;
                const bool internal = hdr_has_sub(hdr);
                const uint32_t eo = fs_rd32(hdr), il = fs_rd32(hdr + 4);
                // 全部の項目（入れる項目を含む）を tmp に並べる
                unsigned tl = 0, cnt = 0;
                uint32_t o = eo; bool ins_done = false;
                uint16_t *offs = x->offs;                   // 作業場は nw_t（2026-11-19）
                while (o < il) {
                    if (!ins_done && o == s->off) { memcpy(x->buf + tl, x->ent, x->ent_len); offs[cnt++] = tl; tl += x->ent_len; ins_done = true; continue; }
                    const uint8_t *e = hdr + o;
                    const unsigned len = ent_len_of(e);
                    if (cnt >= 255u || tl + len > NW_BUF) { v->err = "NTFS: too many index entries"; return FS_ERR; }
                    memcpy(x->buf + tl, e, len); offs[cnt++] = tl; tl += len;
                    if (ent_last(e)) break;
                    o += len;
                }
                if (cnt < 3u) { v->err = "NTFS: the index entry is too large"; return FS_ERR; }
                // 真ん中（バイト数で半分の所）の項目 m を親へ上げる。左 = 0..m-1、右 = m+1..（おしまいの項目まで）
                unsigned m = 1;
                while (m + 2u < cnt && offs[m] < tl / 2u) m++;
                const uint8_t *me = x->buf + offs[m];   // 分割の作業はデータの受け場を使う（データはもう書き終えている）
                // 左（新しいブロック）: 0..m-1 と、おしまいの項目（中の節なら、m の子をその子に）
                blk_init(v, x->node2, (uint32_t)x->node2_blk, internal, internal ? ent_vcn(me) : 0);
                uint8_t *nh = x->node2 + 0x18;
                const uint32_t neo = fs_rd32(nh);
                if (neo + offs[m] + 0x18u > fs_rd32(nh + 8)) { v->err = "NTFS: the index entry is too large"; return FS_ERR; }
                const uint32_t endlen = fs_rd32(nh + 4) - neo;
                uint8_t endent[0x18]; memcpy(endent, nh + neo, endlen);
                memcpy(nh + neo, x->buf, offs[m]);
                memcpy(nh + neo + offs[m], endent, endlen);
                wr32(nh + 4, neo + offs[m] + endlen);
                // 右（元のブロック）: m+1.. を詰め直す
                const unsigned rstart = offs[m + 1u], rlen = tl - rstart;
                if (eo + rlen > fs_rd32(hdr + 8)) { v->err = "NTFS: the index entry is too large"; return FS_ERR; }
                memcpy(hdr + eo, x->buf + rstart, rlen);
                if (il > eo + rlen) memset(hdr + eo + rlen, 0, il - (eo + rlen));
                wr32(hdr + 4, eo + rlen);
                // 上げる項目: m に子（新しいブロック）を付ける
                uint8_t *up = x->tmp;   // 作業場は nw_t（2026-11-19）
                x->ent_len = ent_with_sub(up, me, true, blk_vcn(v, (uint32_t)x->node2_blk));
                memcpy(x->ent, up, x->ent_len);
            }
            x->rk = 1;
        }
        if (put_fixed(v, x, x->node2, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)x->node2_blk)) == false) return FS_PENDING;
        x->idx_written = true;
        x->ph = x->k == 2 ? I_WRITE_N : I_WRITE_P;
        x->rk = 0;
        return FS_PENDING;
    }
    case I_WRITE_N:                                         // 元のブロックを書く
        if (!put_fixed(v, x, x->node, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)x->node_blk))) return FS_PENDING;
        x->idx_written = true;
        x->ph = x->k == 2 ? I_WRITE_P : N_FIN;              // 分けたなら、親のレコード（$BITMAP）と、上げる項目へ
        return FS_PENDING;
    case I_WRITE_P:                                         // 親のレコードを書く
        if (!put_fixed(v, x, x->prec, v->mft_rec_bytes, rec_lba(v, x->pno))) return FS_PENDING;
        x->idx_written = true;
        if (x->k == 2) {                                    // 分けた: 中央の項目を一つ上の節へ（降りた所の前へ）
            if (!x->lvl) { v->err = "NTFS: BUG: split without a parent"; return FS_ERR; }
            x->lvl--; x->ph = I_LOAD; x->node_blk = -2;
            return FS_PENDING;
        }
        if (x->k == 3) {                                    // ルートを移したが入らなかった: 探し直して入れる
            x->ph = N_SEARCH; x->cur = -1; x->depth = 0; x->node_blk = -2;
            return FS_PENDING;
        }
        x->ph = N_FIN;
        return FS_PENDING;
    default:
        return FS_DONE;
    }
}

// 2026-11-05（積み残し 40）: レコードを書いた後に索引の挿入が失敗したときの巻き戻し。
// 索引をまだ 1 バイトも書いていない場合だけ、レコードを未使用にし、$MFT:$BITMAP とデータクラスタを返す。
static int nw_rollback(fsvol_t *v, nw_t *x) {
    int r;
    switch (x->rb_phase) {
    case 1:                                                 // レコードを未使用に（D_RECORD と同じ順番）
        if (!x->rec_done) { x->rb_phase = 3; return FS_MORE; }
        wr16(x->trec + 0x16, fs_rd16(x->trec + 0x16) & ~3u);
        {
            const uint16_t old = fs_rd16(x->trec + 0x10);
            const uint16_t seq = old == 0xFFFFu ? 1u : (uint16_t)(old + 1u);
            wr16(x->trec + 0x10, seq);
        }
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->rb_phase = 2;
        return FS_PENDING;
    case 2:                                                 // $MFT の $BITMAP を戻す
        if ((r = one_bit_step(v, x, x->mb, x->mb_n, x->tno, false)) != FS_DONE) return r;
        x->rb_phase = 3;
        return FS_MORE;
    case 3:                                                 // データクラスタを返す準備
        if (!x->data_n) { x->rb_phase = 5; v->err = x->rb_err ? x->rb_err : "NTFS: could not update the index"; return FS_ERR; }
        v->n_ext = x->data_n;
        memcpy(v->ext, x->data_ext, sizeof(fs_ext_t) * x->data_n);
        x->ri = 0; x->rk = 0;
        x->rb_phase = 4;
        return FS_MORE;
    case 4:                                                 // データクラスタの $Bitmap を戻す
        if ((r = clus_bits_step(v, x, false)) != FS_DONE) return r;
        x->rb_phase = 5;
        v->err = x->rb_err ? x->rb_err : "NTFS: could not update the index";
        return FS_ERR;
    default:
        v->err = x->rb_err ? x->rb_err : "NTFS: could not update the index";
        return FS_ERR;
    }
}

static int nt_delete_step(fsvol_t *v);
static int nt_rename_step(fsvol_t *v, nw_t *x);
static int nt_attr_step(fsvol_t *v, nw_t *x);

static int nt_write_step(fsvol_t *v) {
    if (v->io_on) return FS_PENDING;
    nw_t *x = nw_get(v);
    if (!x) { v->err = "no memory"; return FS_ERR; }
    if (x->rb_phase) return nw_rollback(v, x);
    if (v->w_kind == FS_WK_RENAME) return nt_rename_step(v, x);
    if (v->w_kind == FS_WK_ATTR) return nt_attr_step(v, x);
    int r;
    if (x->ph <= N_SEARCH) {
        r = nw_common(v, x);
        if (r != FS_DONE) return r;
        if (x->ph != N_SEARCH) return FS_MORE;
        x->ph = N_DECIDE;
        if (x->k == 3) {                                    // ルートを移したあとの探し直し: 入れる所が決まった
            x->k = 0; x->lvl = x->depth - 1u; x->ph = I_LOAD;
            return FS_MORE;
        }
    }
    if (x->ph >= I_LOAD && x->ph <= I_NEXT) {
        r = nw_insert(v, x);
        if (r == FS_ERR && x->rec_done && !x->idx_written && !x->rb_phase) {
            x->rb_err = v->err;
            x->rb_phase = 1;
            return FS_MORE;
        }
        return r;
    }
    switch (x->ph) {
    case N_DECIDE:
        x->resident = v->w_size <= NW_RES_MAX;
        if (x->found && v->w_kind == FS_WK_MKDIR) { v->err = "already exists"; return FS_ERR; }
        if (x->found) {
            if (x->found_dir) { v->err = "a folder has that name"; return FS_ERR; }
            if (x->found_ns == 2) { v->err = "the name is a DOS name of another file"; return FS_ERR; }
            x->tno = (uint32_t)x->found_ref;
            x->ph = R_READ;
        } else x->ph = C_SPACE;
        x->k = NT_FIRST_REC;
        return FS_MORE;
    // ---- 作る ----
    case C_SPACE:
        // 2026-11-05（積み残し 40）: 索引の分割で必要になり得る空き（NW_DEPTH クラスタ）が
        // 無ければ、MFT のレコードを書く前に断る。レコードを書いた後に索引のためのクラスタが
        // 無いと、索引に載らないレコードが残るため。
        if (!x->space_checked) { nalloc_begin(x, NW_DEPTH); x->space_checked = true; }
        if ((r = nalloc_step(v, x)) != FS_DONE) return r;
        v->n_ext = 0;
        x->ph = C_MFT; x->k = NT_FIRST_REC;
        return FS_MORE;
    case C_MFT:                                             // 空いている MFT のレコード
        for (unsigned guard = 0; guard < 4096u; guard++) {
            if (x->k >= x->nrec) { v->err = "NTFS: the MFT is full (growing it is not supported)"; return FS_ERR; }
            int b;
            const int g = bit_get(v, x->mb, x->mb_n, x->k, &b);
            if (g < 0) { v->err = "NTFS: bad MFT bitmap"; return FS_ERR; }
            if (!g) return FS_PENDING;
            if (!b) { x->tno = x->k; x->ph = C_MFTREAD; return FS_MORE; }
            x->k++;
        }
        return FS_MORE;
    case C_MFTREAD: {                                       // 順番号（使ったことがあればそのレコードのもの）
        const uint32_t lba = rec_lba(v, x->tno);
        if (!lba) { v->err = "NTFS: the MFT record is out of range"; return FS_ERR; }
        if (!fsc_read(v, lba, v->mft_rec_bytes / FS_SEC, x->trec)) return FS_PENDING;
        x->tseq = 1;
        if (!memcmp(x->trec, "FILE", 4) && fixup(x->trec, v->mft_rec_bytes)) {
            if (fs_rd16(x->trec + 0x16) & 1u) { x->k = x->tno + 1u; x->ph = C_MFT; return FS_MORE; }   // 印が無いのに使用中: 飛ばす
            x->tseq = fs_rd16(x->trec + 0x10);
            if (!x->tseq) x->tseq = 1;
        }
        v->n_ext = 0;
        if (!x->resident) {
            const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
            nalloc_begin(x, (uint32_t)((v->w_size + cb - 1u) / cb));
            x->ph = C_ALLOC;
        } else { x->fill = 0; x->ph = C_DATA; }
        return FS_MORE;
    }
    case C_ALLOC:
        if ((r = nalloc_step(v, x)) != FS_DONE) return r;
        x->di = 0; x->ds = 0; x->fill = 0; x->done_bytes = 0;
        x->ph = C_DATA;
        return FS_MORE;
    case C_DATA: {
        if (x->resident) {                                  // 常駐: 全部引き取る
            while (x->fill < v->w_size) {
                const uint32_t got = v->w_pull(x->buf + x->fill, (uint32_t)v->w_size - x->fill);
                if (!got) return FS_PENDING;
                x->fill += got;
            }
            x->ri = 0; x->rk = 0;
            x->ph = x->found ? R_RECORD : C_RECORD;
            return FS_MORE;
        }
        const uint64_t left = v->w_size - x->done_bytes;
        if (!left) { x->ri = 0; x->rk = 0; x->ph = C_BITMAP; return FS_MORE; }
        if (x->di >= v->n_ext) { v->err = "NTFS: BUG: out of clusters"; return FS_ERR; }
        const uint32_t run_secs = v->ext[x->di].n << v->clus_shift;
        uint64_t want = (uint64_t)(run_secs - x->ds) * FS_SEC;
        if (want > NW_BUF) want = NW_BUF;
        if (want > left) want = left;
        while (x->fill < want) {
            const uint32_t got = v->w_pull(x->buf + x->fill, (uint32_t)want - x->fill);
            if (!got) return FS_PENDING;
            x->fill += got;
        }
        const uint32_t secs = (uint32_t)((want + FS_SEC - 1u) / FS_SEC);
        if (secs * FS_SEC > want) memset(x->buf + want, 0, secs * FS_SEC - (uint32_t)want);
        if (!fsc_write(v, lcn_lba(v, v->ext[x->di].lba) + x->ds, secs, x->buf)) return FS_PENDING;
        x->done_bytes += want; x->fill = 0; x->ds += secs;
        if (x->ds >= run_secs) { x->di++; x->ds = 0; }
        return FS_PENDING;
    }
    case C_BITMAP:
        if ((r = clus_bits_step(v, x, true)) != FS_DONE) return r;
        x->data_n = v->n_ext;
        if (x->data_n > NW_RUNS_MAX) x->data_n = NW_RUNS_MAX;
        memcpy(x->data_ext, v->ext, sizeof(fs_ext_t) * x->data_n);
        x->ph = x->found ? R_RECORD : C_RECORD;
        return FS_MORE;
    case C_RECORD:
        if (!x->rk) {
            if (!build_new_record(v, x)) { v->err = "NTFS: the file does not fit in an MFT record (too fragmented?)"; return FS_ERR; }
            x->rk = 1;
        }
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->rk = 0; x->rec_done = true;
        x->ph = C_MFTBMP;
        return FS_PENDING;
    case C_MFTBMP:
        if ((r = one_bit_step(v, x, x->mb, x->mb_n, x->tno, true)) != FS_DONE) {
            if (r == FS_ERR && x->rec_done && !x->rb_phase) { x->rb_err = v->err; x->rb_phase = 1; return FS_MORE; }
            return r;
        }
        x->ph = C_ENTRY;
        return FS_PENDING;
    case C_ENTRY:                                           // 索引に入れる（入れる所は探したときの葉）
        x->lvl = x->depth - 1u; x->k = 0; x->node_blk = -2;
        x->ph = I_LOAD;
        return FS_MORE;
    // ---- 置き換え ----
    case R_READ: {
        if ((r = read_rec(v, x->tno, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        if (!(fs_rd16(x->trec + 0x16) & 1u) || fs_rd16(x->trec + 0x10) != x->tseq) { v->err = "NTFS: the index points to a free record"; return FS_ERR; }
        if (attr_at(x->trec, v->mft_rec_bytes, 0x20, false)) { v->err = "NTFS: the file has an attribute list (not supported)"; return FS_ERR; }
        if (si_attr(v, x->trec) & USBFAT_ATTR_RO) { v->err = "the file is read-only"; return FS_ERR; }
        const uint8_t *d = attr_at(x->trec, v->mft_rec_bytes, 0x80, false);
        if (d && d[8] && (fs_rd16(d + 12) & 0x4001u)) { v->err = "NTFS: compressed / encrypted file"; return FS_ERR; }
        if (d && d[8] && fs_rd64(d + 0x10)) { v->err = "NTFS: the file has an attribute list (not supported)"; return FS_ERR; }
        v->n_ext = 0;
        if (!x->resident) {
            const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
            nalloc_begin(x, (uint32_t)((v->w_size + cb - 1u) / cb));
            x->ph = C_ALLOC;
        } else { x->fill = 0; x->ph = C_DATA; }
        return FS_MORE;
    }
    case R_RECORD:
        if (!x->rk) {
            if (!rebuild_record(v, x)) { v->err = "NTFS: the file does not fit in its MFT record"; return FS_ERR; }
            x->rk = 1;
        }
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->rk = 0;
        x->ph = R_INDEX;
        return FS_PENDING;
    case R_INDEX: {                                         // 索引の項目の大きさ
        const nw_step_t *s = &x->path[x->depth - 1u];
        uint8_t *hdr;
        if (s->blk >= 0) {
            if (x->node_blk != s->blk) {
                if ((r = read_blk(v, x, (uint32_t)s->blk, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
                x->node_blk = s->blk;
            }
            hdr = x->node + 0x18;
        } else hdr = node_hdr(x, v, -1, NULL);
        uint8_t *k = hdr + s->off + 16;
        uint64_t alloc = 0;
        const uint64_t cb = (uint64_t)FS_SEC << v->clus_shift;
        if (!x->resident) for (unsigned i = 0; i < v->n_ext; i++) alloc += (uint64_t)v->ext[i].n * cb;
        else alloc = (v->w_size + 7u) & ~7ull;
        wr64(k + 0x28, alloc); wr64(k + 0x30, v->w_size);
        wr64(k + 0x10, NT_NOW(v)); wr64(k + 0x18, NT_NOW(v)); wr64(k + 0x20, NT_NOW(v));
        wr32(k + 0x38, fs_rd32(k + 0x38) | USBFAT_ATTR_ARCHIVE);
        bool ok = s->blk >= 0 ? put_fixed(v, x, x->node, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)s->blk))
                              : put_fixed(v, x, x->prec, v->mft_rec_bytes, rec_lba(v, x->pno));
        if (!ok) return FS_PENDING;
        x->ph = R_OLDRUNS;
        return FS_PENDING;
    }
    case R_OLDRUNS: {                                       // 古いクラスタを返す
        v->n_ext = 0;
        if (x->oldattr_len && x->oldattr[8]) {
            unsigned n;
            if (!runs_lcn(x->oldattr, v->ext, FS_EXT_MAX, &n)) { v->err = "NTFS: bad old data runs"; return FS_ERR; }
            v->n_ext = n;
        }
        x->ri = 0; x->rk = 0;
        x->ph = R_OLDFREE;
        return FS_MORE;
    }
    case R_OLDFREE:
        if ((r = clus_bits_step(v, x, false)) != FS_DONE) return r;
        x->ph = N_FIN;
        return FS_MORE;
    default:
        return FS_DONE;
    }
}

// ---- 消す ----
// 内側の項目を消すときの「前の項目」（左の部分木のいちばん右）を探す: x->node2 に葉、x->k に葉の中の位置
static int nt_delete_step(fsvol_t *v) {
    if (v->io_on) return FS_PENDING;
    nw_t *x = nw_get(v);
    if (!x) { v->err = "no memory"; return FS_ERR; }
    x->del = true;
    int r;
    if (x->ph <= N_SEARCH) {                                // 共通の段（D_SEARCH などの消す段は N_SEARCH より後ろ）
        r = nw_common(v, x);
        if (r != FS_DONE) return r;
        if (x->ph != N_SEARCH) return FS_MORE;
        if (!x->n_dnames) {                                 // 1 回目の探し: 名前（大文字小文字を区別しない）でファイルを見つける
            if (!x->found) { v->err = "not found"; return FS_ERR; }
            x->tno = (uint32_t)x->found_ref;
            x->ph = D_READ;
            return FS_MORE;
        }
        x->ph = D_REMOVE;                                   // 名前ごとの探し: 見つけた所を外す
        if (!x->found) { v->err = "NTFS: a name of the file is not in the index"; return FS_ERR; }
    }
    switch (x->ph) {
    case D_READ: {
        if ((r = read_rec(v, x->tno, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        if (!(fs_rd16(x->trec + 0x16) & 1u) || fs_rd16(x->trec + 0x10) != x->tseq) { v->err = "NTFS: the index points to a free record"; return FS_ERR; }
        if (x->tno < NT_FIRST_REC) { v->err = "NTFS: a system file"; return FS_ERR; }
        if (attr_at(x->trec, v->mft_rec_bytes, 0x20, false)) { v->err = "NTFS: the file has an attribute list (not supported)"; return FS_ERR; }
        if (fs_rd16(x->trec + 0x12) > 2u) { v->err = "NTFS: the file has hard links (not supported)"; return FS_ERR; }
        if (si_attr(v, x->trec) & USBFAT_ATTR_RO) { v->err = "the file is read-only"; return FS_ERR; }
        if (fs_rd16(x->trec + 0x16) & 2u) {                 // フォルダ: 中が空のときだけ（ルートがおしまいの項目だけで、子も無い）
            const uint8_t *ra = attr_at(x->trec, v->mft_rec_bytes, 0x90, true);
            if (!ra) { v->err = "NTFS: broken folder"; return FS_ERR; }
            const uint8_t *hdr = ra + fs_rd16(ra + 0x14) + 0x10;
            const uint8_t *e = hdr + fs_rd32(hdr);
            if (!ent_last(e)) { v->err = "the folder is not empty"; return FS_ERR; }
            if (ent_sub(e) && !x->empty_ok) {               // 子のブロックがある: 名前を全部消しても、ルートは空の葉を指したまま残る
                const uint8_t *ia = attr_at(x->trec, v->mft_rec_bytes, 0xA0, true);
                unsigned n;
                if (!ia || !ia[8] || !runs_lcn(ia, v->ext, FS_EXT_MAX, &n)) { v->err = "NTFS: broken folder"; return FS_ERR; }
                v->n_ext = n;
                x->eb_n = (uint32_t)(fs_rd64(ia + 0x28) / v->idx_rec_bytes);
                x->k = 0;
                x->ph = D_EMPTY;
                return FS_MORE;
            }
        }
        // このフォルダの中の名前（Win32 / DOS / 両方）
        x->n_dnames = 0;
        unsigned off = fs_rd16(x->trec + 0x14);
        while (off + 16u <= v->mft_rec_bytes) {
            const uint8_t *a = x->trec + off;
            const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
            if (t == 0xFFFFFFFFu || len < 16u) break;
            if (t == 0x30 && !a[8]) {
                const uint8_t *val = a + fs_rd16(a + 0x14);
                const unsigned vl = fs_rd32(a + 0x10);
                if ((fs_rd64(val) & 0xFFFFFFFFFFFFull) == x->pno && vl <= sizeof x->dnames[0] && x->n_dnames < 2u) {
                    memcpy(x->dnames[x->n_dnames], val, vl); x->dname_len[x->n_dnames] = vl; x->n_dnames++;
                }
            }
            off += len;
        }
        if (!x->n_dnames) { v->err = "NTFS: the file has no name in this folder"; return FS_ERR; }
        x->dname_i = 0;
        x->ph = D_NAME;
        return FS_MORE;
    }
    case D_NAME: {                                          // 次の名前を探す（大文字小文字・名前空間までそろうもの）
        if (x->dname_i >= x->n_dnames && x->rn_stage == 3) {   // 名前の変更: 古い名前を外し終えた -> 新しい名前を入れる
            memcpy(x->u16, x->nu16, x->nnch * 2u); x->nch = x->nnch;
            x->del = false; x->rn_stage = 4; x->k = 0;     // k は探し直しの印（3）にも使うので下ろしておく
            x->ph = N_PARENT;
            return FS_MORE;
        }
        if (x->dname_i >= x->n_dnames) {                   // 全部外した: クラスタを返す
            v->n_ext = 0;
            unsigned off = fs_rd16(x->trec + 0x14);
            while (off + 16u <= v->mft_rec_bytes) {
                const uint8_t *a = x->trec + off;
                const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
                if (t == 0xFFFFFFFFu || len < 16u) break;
                if (a[8]) {
                    unsigned n;
                    if (!runs_lcn(a, v->ext + v->n_ext, FS_EXT_MAX - v->n_ext, &n)) { v->err = "NTFS: bad data runs"; return FS_ERR; }
                    v->n_ext += n;
                }
                off += len;
            }
            x->ri = 0; x->rk = 0;
            x->ph = D_FREE;
            return FS_MORE;
        }
        const uint8_t *fn = x->dnames[x->dname_i];
        x->nch = fn[0x40];
        for (unsigned i = 0; i < x->nch; i++) x->u16[i] = fs_rd16(fn + 0x42 + 2u * i);
        // 親のレコードは外すたびに変わるので読み直す
        x->ph = N_PARENT;
        return FS_MORE;
    }
    case D_REMOVE: {                                        // 見つけた項目（x->path[depth-1]）を外す
        const nw_step_t *s = &x->path[x->depth - 1u];
        uint8_t *hdr;
        if (s->blk >= 0) {
            if (x->node_blk != s->blk) {
                if ((r = read_blk(v, x, (uint32_t)s->blk, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
                x->node_blk = s->blk;
            }
            hdr = x->node + 0x18;
        } else hdr = node_hdr(x, v, -1, NULL);
        const uint8_t *e = hdr + s->off;
        x->prune_on = false;
        if (!ent_sub(e)) {                                  // 葉: そのまま外す
            const unsigned len = ent_len_of(e);
            if (s->blk >= 0) blk_remove(x->node, s->off, len); else root_remove(v, x, s->off, len);
            if (s->blk >= 0 && blk_empty(x->node) && x->depth >= 2u) {   // 葉が空になった: 書いたあとで木から外す
                x->prune_on = true; x->prune_leaf = s->blk;
                x->prune_par = x->path[x->depth - 2u].blk; x->prune_qoff = x->path[x->depth - 2u].off;
            }
            x->ph = D_WRITE_NODE;
            return FS_MORE;
        }
        // 内側: 左の部分木のいちばん右の葉へ降りる
        x->node2_blk = vcn_blk(v, ent_vcn(e));
        x->pp_blk = s->blk; x->pp_off = s->off;
        x->k = 0;
        x->ph = D_PRED;
        return FS_MORE;
    }
    case D_PRED: {
        if ((r = read_blk(v, x, (uint32_t)x->node2_blk, x->node2)) <= 0) return r ? FS_ERR : FS_PENDING;
        uint8_t *hdr = x->node2 + 0x18;
        uint32_t o = fs_rd32(hdr), last_real = 0; bool any = false;
        const uint32_t il = fs_rd32(hdr + 4);
        while (o < il) {
            const uint8_t *e = hdr + o;
            if (ent_last(e)) {
                if (ent_sub(e)) { x->pp_blk = x->node2_blk; x->pp_off = o; x->node2_blk = vcn_blk(v, ent_vcn(e)); return FS_MORE; }   // さらに右へ
                break;
            }
            last_real = o; any = true;
            o += ent_len_of(e);
        }
        if (!any) { v->err = "NTFS: the index is too complex to delete from (empty leaf)"; return FS_ERR; }
        // 葉の最後の項目 P を、消す項目の場所へ（消す項目の子はそのまま）
        const nw_step_t *s = &x->path[x->depth - 1u];
        uint8_t *nh = s->blk >= 0 ? x->node + 0x18 : node_hdr(x, v, -1, NULL);
        const uint8_t *te = nh + s->off;
        uint8_t *rep = x->tmp;  // 作業場は nw_t（2026-11-19）
        const unsigned rl = ent_with_sub(rep, hdr + last_real, true, ent_vcn(te));
        const unsigned tl = ent_len_of(te);
        // 先に節を組み直す（入らなければ何も書かずにやめる）
        if (s->blk >= 0) {
            blk_remove(x->node, s->off, tl);
            if (!blk_insert(v, x->node, s->off, rep, rl)) { v->err = "NTFS: the index node is full"; return FS_ERR; }
        } else {
            root_remove(v, x, s->off, tl);
            if (!root_insert(v, x, s->off, rep, rl)) { v->err = "NTFS: the folder record is full"; return FS_ERR; }
        }
        blk_remove(x->node2, last_real, ent_len_of(hdr + last_real));
        if (blk_empty(x->node2)) {                          // 葉が空になった: 書いたあとで木から外す
            x->prune_on = true; x->prune_leaf = x->node2_blk; x->prune_par = x->pp_blk; x->prune_qoff = x->pp_off;
        }
        x->ph = D_WRITE_LEAF;
        return FS_MORE;
    }
    case D_WRITE_LEAF:                                      // 葉（P を外した）を先に書く
        if (!put_fixed(v, x, x->node2, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)x->node2_blk))) return FS_PENDING;
        x->ph = D_WRITE_NODE;
        return FS_PENDING;
    case D_WRITE_NODE: {
        const nw_step_t *s = &x->path[x->depth - 1u];
        const bool ok = s->blk >= 0 ? put_fixed(v, x, x->node, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)s->blk))
                                    : put_fixed(v, x, x->prec, v->mft_rec_bytes, rec_lba(v, x->pno));
        if (!ok) return FS_PENDING;
        if (x->prune_on) { x->ph = D_PRUNE; return FS_PENDING; }
        x->dname_i++;
        x->ph = D_NAME;
        return FS_PENDING;
    }
    // ---- 空になった葉 L を木から外す: L を指す項目 Q（節 P の中）を兄弟の葉 C へ下ろし、L を未使用にする ----
    //   Q の右に項目 R があれば: C = R の子。Q（子を外して）を C の先頭へ、P から Q を外す
    //   Q が最後の項目なら: 左の項目 Q' の子を C とし、Q' を C の末尾へ、P から Q' を外し、P の最後の項目の子を C に
    //   P に実の項目が無ければ外さない（空の葉のまま残す）
    case D_PRUNE: {
        uint8_t *hdr;
        if (x->prune_par >= 0) {
            if (x->node_blk != x->prune_par) {
                if ((r = read_blk(v, x, (uint32_t)x->prune_par, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
                x->node_blk = x->prune_par;
            }
            hdr = x->node + 0x18;
        } else hdr = node_hdr(x, v, -1, NULL);
        const uint8_t *q = hdr + x->prune_qoff;
        if (!ent_sub(q) || vcn_blk(v, ent_vcn(q)) != x->prune_leaf) { v->err = "NTFS: BUG: the parent does not point to the leaf"; return FS_ERR; }
        if (!ent_last(q)) {
            x->prune_next = true;
            x->prune_c = vcn_blk(v, ent_vcn(q + ent_len_of(q)));
        } else {
            uint32_t o = fs_rd32(hdr), lastr = 0; bool any = false;
            while (hdr + o != q) { lastr = o; any = true; o += ent_len_of(hdr + o); }
            if (!any) { x->prune_on = false; x->dname_i++; x->ph = D_NAME; return FS_MORE; }   // P に実の項目が無い: 残す
            x->prune_next = false;
            x->prune_qoff = lastr;
            x->prune_c = vcn_blk(v, ent_vcn(hdr + lastr));
        }
        x->ph = D_PRUNE_C;
        return FS_MORE;
    }
    case D_PRUNE_C: {
        if ((r = read_blk(v, x, (uint32_t)x->prune_c, x->node2)) <= 0) return r ? FS_ERR : FS_PENDING;
        x->node2_blk = x->prune_c;
        const uint8_t *ch = x->node2 + 0x18;
        if (hdr_has_sub(ch)) { v->err = "NTFS: BUG: the sibling is not a leaf"; return FS_ERR; }
        uint8_t *hdr = x->prune_par >= 0 ? x->node + 0x18 : node_hdr(x, v, -1, NULL);
        const uint8_t *q = hdr + x->prune_qoff;
        uint8_t *down = x->tmp; // 作業場は nw_t（2026-11-19）
        const unsigned dl = ent_with_sub(down, q, false, 0), ql = ent_len_of(q);
        uint32_t at = fs_rd32(ch);                          // 右の兄弟なら先頭、左の兄弟なら最後（おしまいの項目の前）
        if (!x->prune_next) { uint32_t o = at; while (!ent_last(ch + o)) o += ent_len_of(ch + o); at = o; }
        if (!blk_insert(v, x->node2, at, down, dl)) { x->prune_on = false; x->dname_i++; x->ph = D_NAME; return FS_MORE; }   // 入らない: 空の葉のまま
        if (x->prune_par >= 0) blk_remove(x->node, x->prune_qoff, ql); else root_remove(v, x, x->prune_qoff, ql);
        if (!x->prune_next) {                               // P の最後の項目の子を C に
            hdr = x->prune_par >= 0 ? x->node + 0x18 : node_hdr(x, v, -1, NULL);
            uint32_t o = fs_rd32(hdr);
            while (!ent_last(hdr + o)) o += ent_len_of(hdr + o);
            uint8_t *endent = hdr + o;
            wr64(endent + ent_len_of(endent) - 8u, blk_vcn(v, (uint32_t)x->prune_c));
        }
        uint8_t *ib = attr_at(x->prec, v->mft_rec_bytes, 0xB0, true);   // L を未使用に
        if (ib) { uint8_t *bv = ib + fs_rd16(ib + 0x14); bv[(uint32_t)x->prune_leaf / 8u] &= (uint8_t)~(1u << ((uint32_t)x->prune_leaf & 7u)); }
        x->ph = D_PRUNE_W1;
        return FS_MORE;
    }
    case D_PRUNE_W1:                                        // 兄弟の葉 C
        if (!put_fixed(v, x, x->node2, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)x->prune_c))) return FS_PENDING;
        x->ph = x->prune_par >= 0 ? D_PRUNE_W2 : D_PRUNE_W3;
        return FS_PENDING;
    case D_PRUNE_W2:                                        // 親の節 P（ブロック）
        if (!put_fixed(v, x, x->node, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)x->prune_par))) return FS_PENDING;
        x->ph = D_PRUNE_W3;
        return FS_PENDING;
    case D_PRUNE_W3:                                        // 親のレコード（ルート・$BITMAP）
        if (!put_fixed(v, x, x->prec, v->mft_rec_bytes, rec_lba(v, x->pno))) return FS_PENDING;
        x->prune_on = false;
        x->dname_i++;
        x->ph = D_NAME;
        return FS_PENDING;
    case D_EMPTY: {                                         // 使っているブロック（$BITMAP の立った所。無ければ全部）がどれも「おしまい」だけなら空
        const uint8_t *bm = attr_at(x->trec, v->mft_rec_bytes, 0xB0, true);
        const uint8_t *bv = bm && !bm[8] ? bm + fs_rd16(bm + 0x14) : NULL;
        const uint32_t bl = bv ? fs_rd32(bm + 0x10) : 0;
        while (x->k < x->eb_n && bv && (x->k >> 3) < bl && !(bv[x->k >> 3] & (1u << (x->k & 7u)))) x->k++;
        if (x->k >= x->eb_n || (bv && (x->k >> 3) >= bl)) {
            x->empty_ok = true;
            x->k = 0;
            x->ph = D_READ;                                 // 名前を集める所から続ける
            return FS_MORE;
        }
        uint64_t byte = (uint64_t)x->k * v->idx_rec_bytes;
        const uint32_t cb = FS_SEC << v->clus_shift;
        uint32_t lba = 0;
        for (unsigned i = 0; i < v->n_ext; i++) {
            const uint64_t rb = (uint64_t)v->ext[i].n * cb;
            if (byte < rb) { lba = lcn_lba(v, v->ext[i].lba) + (uint32_t)(byte / FS_SEC); break; }
            byte -= rb;
        }
        if (!lba) { v->err = "NTFS: the index block is out of range"; return FS_ERR; }
        if (!fsc_read(v, lba, v->idx_rec_bytes / FS_SEC, x->node)) return FS_PENDING;
        if (memcmp(x->node, "INDX", 4) || !fixup(x->node, v->idx_rec_bytes)) { v->err = "NTFS: broken index block"; return FS_ERR; }
        if (!blk_empty(x->node)) { v->err = "the folder is not empty"; return FS_ERR; }
        x->k++;
        return FS_MORE;
    }
    case D_FREE:
        if ((r = clus_bits_step(v, x, false)) != FS_DONE) return r;
        x->ph = D_RECORD;
        return FS_MORE;
    case D_RECORD: {                                        // レコードを未使用に（順番号を進める）
        if (!x->rk) {
            wr16(x->trec + 0x16, fs_rd16(x->trec + 0x16) & ~3u);
            const uint16_t old = fs_rd16(x->trec + 0x10);
            const uint16_t seq = old == 0xFFFFu ? 1u : (uint16_t)(old + 1u);   // 0 は使わない
            wr16(x->trec + 0x10, seq);
            x->rk = 1;
        }
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->rk = 0;
        x->ph = D_MFTBMP;
        return FS_PENDING;
    }
    case D_MFTBMP:
        if ((r = one_bit_step(v, x, x->mb, x->mb_n, x->tno, false)) != FS_DONE) return r;
        x->ph = N_FIN;
        return FS_PENDING;
    default:
        return FS_DONE;
    }
}

// ---- 名前を変える（2026-10-11、同じフォルダの中）。段は x->rn_stage ----
// レコード x->trec の、このフォルダの $FILE_NAME（Win32・DOS・POSIX）を外し、新しい名前（POSIX）の $FILE_NAME を 1 つ入れる。
// 新しい $FILE_NAME の値（日付・大きさ・印）は古い名前のもの（x->dnames[0]）を引き継ぐ。索引に入れる項目を x->ent に作る
static bool rename_record(const fsvol_t *v, nw_t *x) {
    const unsigned rb = v->mft_rec_bytes;
    uint8_t *src = x->trec, *dst = x->node2;
    uint8_t *fn = x->fn;
    memcpy(fn, x->dnames[0], 0x40);
    memcpy(fn + 0x08, x->dup, sizeof x->dup);               // 日付・大きさ・印は索引の項目から（libntfs-3g はレコードの大きさを 0 のままにする）
    fn[0x40] = (uint8_t)x->nnch; fn[0x41] = 0;              // POSIX（作るときと同じ。DOS の名前は作らない）
    for (unsigned i = 0; i < x->nnch; i++) wr16(fn + 0x42 + 2u * i, x->nu16[i]);
    const unsigned fl = 0x42u + 2u * x->nnch;
    const unsigned first = fs_rd16(src + 0x14);
    memcpy(dst, src, first);
    unsigned so = first, d = first, removed = 0;
    uint16_t id = fs_rd16(src + 0x28);
    bool put = false;
    while (so + 16u <= rb) {
        const uint8_t *a = src + so;
        const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
        if (t == 0xFFFFFFFFu) break;
        if (len < 16u || so + len > rb) return false;
        if (!put && t > 0x30) {                             // 種類の順: $FILE_NAME の後ろの属性の前へ
            if (d + 0x18u + fl + 8u + 8u > rb) return false;
            d += put_resident(dst + d, 0x30, id++, fn, fl, true);
            put = true;
        }
        const bool mine = t == 0x30 && !a[8] && (fs_rd64(a + fs_rd16(a + 0x14)) & 0xFFFFFFFFFFFFull) == x->pno;
        if (mine) removed++;
        else {
            if (d + len + 8u > rb) return false;
            memcpy(dst + d, a, len);
            d += len;
        }
        so += len;
    }
    if (!put) { if (d + 0x18u + fl + 8u + 8u > rb) return false; d += put_resident(dst + d, 0x30, id++, fn, fl, true); }
    if (d + 8u > rb) return false;
    wr32(dst + d, 0xFFFFFFFFu); d += 8;
    memset(dst + d, 0, rb - d);
    wr32(dst + 0x18, d); wr16(dst + 0x28, id);
    const unsigned links = fs_rd16(dst + 0x12);             // 名前の数（DOS の名前も 1 つに数える）
    wr16(dst + 0x12, links >= removed ? links - removed + 1u : 1u);
    memcpy(x->trec, dst, rb);
    build_entry(x, (uint64_t)x->tno | ((uint64_t)x->tseq << 48), fn, fl);
    return true;
}

static int nt_rename_step(fsvol_t *v, nw_t *x) {
    int r;
    switch (x->rn_stage) {
    case 0:                                                 // 古い名前でファイルを探す
        r = nw_common(v, x);
        if (r != FS_DONE) return r;
        if (x->ph != N_SEARCH) return FS_MORE;
        if (!x->found) { v->err = "not found"; return FS_ERR; }
        x->tno = (uint32_t)x->found_ref;
        {
            const nw_step_t *st = &x->path[x->depth - 1u];
            const uint8_t *hdr = st->blk >= 0 ? x->node + 0x18 : node_hdr(x, v, -1, NULL);
            memcpy(x->dup, hdr + st->off + 16u + 0x08u, sizeof x->dup);
        }
        x->rn_stage = 1; x->ph = RN_READ;
        return FS_MORE;
    case 1:                                                 // レコードを読み、このフォルダの名前を集める
        if ((r = read_rec(v, x->tno, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        if (!(fs_rd16(x->trec + 0x16) & 1u) || fs_rd16(x->trec + 0x10) != x->tseq) { v->err = "NTFS: the index points to a free record"; return FS_ERR; }
        if (x->tno < NT_FIRST_REC) { v->err = "NTFS: a system file"; return FS_ERR; }
        if (attr_at(x->trec, v->mft_rec_bytes, 0x20, false)) { v->err = "NTFS: the file has an attribute list (not supported)"; return FS_ERR; }
        if (fs_rd16(x->trec + 0x12) > 2u) { v->err = "NTFS: the file has hard links (not supported)"; return FS_ERR; }
        if (si_attr(v, x->trec) & USBFAT_ATTR_RO) { v->err = "the file is read-only"; return FS_ERR; }
        x->n_dnames = 0;
        for (unsigned off = fs_rd16(x->trec + 0x14); off + 16u <= v->mft_rec_bytes; ) {
            const uint8_t *a = x->trec + off;
            const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
            if (t == 0xFFFFFFFFu || len < 16u) break;
            if (t == 0x30 && !a[8]) {
                const uint8_t *val = a + fs_rd16(a + 0x14);
                const unsigned vl = fs_rd32(a + 0x10);
                if ((fs_rd64(val) & 0xFFFFFFFFFFFFull) == x->pno && vl <= sizeof x->dnames[0] && x->n_dnames < 2u) {
                    memcpy(x->dnames[x->n_dnames], val, vl); x->dname_len[x->n_dnames] = vl; x->n_dnames++;
                }
            }
            off += len;
        }
        if (!x->n_dnames) { v->err = "NTFS: the file has no name in this folder"; return FS_ERR; }
        if (x->n_dnames == 2u && x->dnames[0][0x41] == 2) {  // 長い名前（Win32）を手本にする（DOS の名前が先に来たとき）
            uint8_t *t = x->tmp; unsigned tl = x->dname_len[0];
            memcpy(t, x->dnames[0], sizeof x->dnames[0]); memcpy(x->dnames[0], x->dnames[1], sizeof x->dnames[0]); memcpy(x->dnames[1], t, sizeof x->dnames[0]);
            x->dname_len[0] = x->dname_len[1]; x->dname_len[1] = tl;
        }
        v->w_name = v->w_new; v->w_name_len = v->w_new_len;   // ここから新しい名前
        if (!nt_name_setup(v, x)) { v->err = "the name cannot be used"; return FS_ERR; }
        memcpy(x->nu16, x->u16, x->nch * 2u); x->nnch = x->nch;
        x->rn_stage = 2; x->ph = N_PARENT; x->k = 0;        // 新しい名前が他のファイルに無いか
        return FS_MORE;
    case 2:
        if (x->ph != RN_RECORD) {
            r = nw_common(v, x);
            if (r != FS_DONE) return r;
            if (x->ph != N_SEARCH) return FS_MORE;
            if (x->found && (uint32_t)x->found_ref != x->tno) { v->err = "already exists"; return FS_ERR; }
            if (!rename_record(v, x)) { v->err = "NTFS: the new name does not fit in the MFT record"; return FS_ERR; }
            x->ph = RN_RECORD;
        }
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->rn_stage = 3; x->dname_i = 0; x->ph = D_NAME;     // 古い名前を索引から外す（消すと同じ段。終わると D_NAME が段 4 へ）
        return FS_PENDING;
    case 3:
        return nt_delete_step(v);
    default:                                                // 4: 新しい名前を索引に入れる
        if (x->ph <= N_SEARCH) {
            r = nw_common(v, x);
            if (r != FS_DONE) return r;
            if (x->ph != N_SEARCH) return FS_MORE;
            if (x->k == 3) { x->k = 0; x->lvl = x->depth - 1u; x->ph = I_LOAD; return FS_MORE; }   // ルートを移したあとの探し直し
            if (x->found) { v->err = "NTFS: BUG: the old name is still in the index"; return FS_ERR; }
            x->lvl = x->depth - 1u; x->k = 0; x->node_blk = -2;
            x->ph = I_LOAD;
            return FS_MORE;
        }
        if (x->ph >= I_LOAD && x->ph <= I_NEXT) return nw_insert(v, x);
        return FS_DONE;                                     // N_FIN
    }
}

// ---- 属性を変える（2026-10-16）----
// 印は $STANDARD_INFORMATION（本物）と、$FILE_NAME（このフォルダの名前。写し）・索引の項目（写し）の 3 か所。変えられる印だけを入れ替える
static uint32_t attr_mix(uint32_t old, uint8_t want) {
    return want == USBFAT_ATTR_KEEP ? old : (old & ~(uint32_t)USBFAT_ATTR_CHANGE) | (want & USBFAT_ATTR_CHANGE);
}
// 日時（2026-10-16）: t = 作った・書いた・レコードを変えた・開いた の 4 つが並んだ所（$STANDARD_INFORMATION の 0、$FILE_NAME の 8）。
// 決めたものだけ書き換える（レコードを変えた日時は、書いた日時と同じにする）
static void times_put(const fsvol_t *v, uint8_t *t) {
    if (v->w_ctime) wr64(t + 0x00, fs_nt_from_utc(v->w_ctime));
    if (v->w_mtime) { wr64(t + 0x08, fs_nt_from_utc(v->w_mtime)); wr64(t + 0x10, fs_nt_from_utc(v->w_mtime)); }
    if (v->w_atime) wr64(t + 0x18, fs_nt_from_utc(v->w_atime));
}

static int nt_attr_step(fsvol_t *v, nw_t *x) {
    int r;
    if (x->ph <= N_SEARCH) {
        r = nw_common(v, x);
        if (r != FS_DONE) return r;
        if (x->ph != N_SEARCH) return FS_MORE;
        if (!x->found) { v->err = "not found"; return FS_ERR; }
        x->tno = (uint32_t)x->found_ref;
        x->ph = A_READ;
    }
    switch (x->ph) {
    case A_READ: {
        if ((r = read_rec(v, x->tno, x->trec)) <= 0) return r ? FS_ERR : FS_PENDING;
        if (!(fs_rd16(x->trec + 0x16) & 1u) || fs_rd16(x->trec + 0x10) != x->tseq) { v->err = "NTFS: the index points to a free record"; return FS_ERR; }
        if (x->tno < NT_FIRST_REC) { v->err = "NTFS: a system file"; return FS_ERR; }
        uint8_t *si = attr_at(x->trec, v->mft_rec_bytes, 0x10, false);
        if (!si || si[8] || fs_rd32(si + 0x10) < 0x24u) { v->err = "NTFS: the file has no standard information"; return FS_ERR; }
        uint8_t *sv = si + fs_rd16(si + 0x14);
        wr32(sv + 0x20, attr_mix(fs_rd32(sv + 0x20), v->w_attr));
        times_put(v, sv);
        for (unsigned off = fs_rd16(x->trec + 0x14); off + 16u <= v->mft_rec_bytes; ) {   // このフォルダの $FILE_NAME の写し
            uint8_t *a = x->trec + off;
            const uint32_t t = fs_rd32(a), len = fs_rd32(a + 4);
            if (t == 0xFFFFFFFFu || len < 16u) break;
            if (t == 0x30 && !a[8]) {
                uint8_t *val = a + fs_rd16(a + 0x14);
                if ((fs_rd64(val) & 0xFFFFFFFFFFFFull) == x->pno) { wr32(val + 0x38, attr_mix(fs_rd32(val + 0x38), v->w_attr)); times_put(v, val + 0x08); }
            }
            off += len;
        }
        x->rk = 0;
        x->ph = A_RECORD;
        return FS_MORE;
    }
    case A_RECORD:
        if (!put_fixed(v, x, x->trec, v->mft_rec_bytes, rec_lba(v, x->tno))) return FS_PENDING;
        x->ph = A_INDEX;
        return FS_PENDING;
    case A_INDEX: {                                         // 索引の項目の写し（置き換えの R_INDEX と同じやり方）
        const nw_step_t *s = &x->path[x->depth - 1u];
        uint8_t *hdr;
        if (s->blk >= 0) {
            if (x->node_blk != s->blk) {
                if ((r = read_blk(v, x, (uint32_t)s->blk, x->node)) <= 0) return r ? FS_ERR : FS_PENDING;
                x->node_blk = s->blk;
            }
            hdr = x->node + 0x18;
        } else hdr = node_hdr(x, v, -1, NULL);
        uint8_t *k = hdr + s->off + 16;
        wr32(k + 0x38, attr_mix(fs_rd32(k + 0x38), v->w_attr));
        times_put(v, k + 0x08);
        const bool ok = s->blk >= 0 ? put_fixed(v, x, x->node, v->idx_rec_bytes, blk_lba(v, x, (uint32_t)s->blk))
                                    : put_fixed(v, x, x->prec, v->mft_rec_bytes, rec_lba(v, x->pno));
        if (!ok) return FS_PENDING;
        x->ph = N_FIN;
        return FS_PENDING;
    }
    default:
        return FS_DONE;                                     // N_FIN
    }
}
