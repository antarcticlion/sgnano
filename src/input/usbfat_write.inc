// FAT12 / FAT16 / FAT32 のファイルを書く・フォルダを作る・パスで読む・消す・名前を変える。usbfat.c に取り込む（2026-10-04〜05）。
//
// 【書く順番】途中で止まっても（抜かれても）既存のファイルの中身を壊さないように:
//   1. パスをたどり、最後のディレクトリで同じ名前の項目と、空き項目の続いた並びを探す
//      （鎖のディレクトリは、空きが足りなければクラスタを1つ足して伸ばす）
//   2. （FAT32）FSInfo を読む: 空きクラスタの数と、次に探し始める位置
//   3. FAT を読んで空きクラスタを集める（読むだけ。FAT を最大 CHUNK ずつまとめて読む）
//   4. データを書く（まだどこからも指されていない空きクラスタへ）。ディレクトリを伸ばすなら、足すクラスタを 0 で埋める
//   5. FAT を書く（FAT は2つあるので両方に）。ディレクトリを伸ばすなら、その鎖の最後につなぐ
//   6. ディレクトリの項目を書く（ここで初めて新しい中身が見える）。長い名前の項目を先に、短い名前の項目を最後に
//   7. 置き換えだった場合は、古いクラスタの鎖を解放する（名前の変更なら、古い項目を消す）
//   8. （FAT32）FSInfo の空きクラスタの数と、次に探し始める位置を書き直す
// 途中で止まると、行き場の無いクラスタや持ち主の無い長い名前が残る（fsck で回収できる）か、FSInfo の数がずれる
// （Windows は数え直す）だけで、既存のファイルは元のまま。日時は操作を始めたときの時計（src/fs/fstime.h。NTP で合わせていなければ
// 2026-10-04 12:00）を日本時間で書く。置き換えでは作った日時を残し、アーカイブの印を立てる（Windows と同じ）。
// 【属性（2026-10-16）】読み出し専用の印の付いたものは、置き換え・消す・名前の変更を断る（"the file is read-only"）。
// 属性を変える（OP_ATTR）は、短い名前の項目の 11 バイト目だけを書き換える。
// FAT32 の FAT の項目は下位 28 ビットだけを使い、書くときは上位 4 ビットを残す（仕様の決まり）。
// 【長い名前（LFN、2026-10-05）】パスの各段は UTF-8 の長い名前でよい。照らし合わせは長い名前（英字の大文字・小文字は
// 区別しない）か 8.3 の名前のどちらかが合えば一致。作るとき、8.3 で書けて大文字だけの名前は短い名前だけにし、
// それ以外は長い名前の項目と、短い名前の別名（"BASIS~N.EXT"、同じフォルダの短い名前とぶつからない N）を作る。
// 名前の作業領域（nw_t、約 2.3KB）は操作の間だけ app_alloc から取る（.bss = アリーナを減らさない）。
// 非同期: 1回の読み書きごとに TinyUSB の完了コールバックで次へ進む（w_next）。

static const uint8_t *w_data;
static uint32_t w_size;
// 流し書き（2026-10-09、コピーのため）: w_data の代わりに出し元から引き取る。無ければ w_wait を立てて待ち、usbfat_poll がやり直す
static bool w_list_psram;                  // w_list を PSRAM に取った（大きいファイル、2026-10-24）
static uint32_t (*w_pull)(uint8_t *dst, uint32_t max);
static uint32_t w_fill;                 // buf に引き取った数
static bool     w_wait, w_cancel;
// パス: "DIR/SUB/NAME.EXT" を段に分けたもの。先頭からたどる。各段の 8.3 の形（書ければ）は w_path
#define PATH_LEVELS 32                  // 深いツリーのコピー（2026-11-08。以前は 8 で、9 段目から失敗して止まった）
#define NAME_MAX_BYTES 255              // パス・名前の長さ（UTF-8 のバイト数）の上限
#define MOD_MAX (LFN_MAX + 1)           // 1つの名前の項目の数の上限（長い名前 + 短い名前）
#define ALIAS_MAX 999                   // 別名 "BASIS~N" の N の上限
#define RUN_NEW 0x80000000u             // 項目の場所の印: 伸ばして足すクラスタの中の k 番目（下位ビットが k）
static char     w_path[PATH_LEVELS][11];
static unsigned w_levels, w_level;      // 段の数、いまたどっている段
static uint32_t w_parent;               // 最後の名前が入るディレクトリの先頭クラスタ（0 = ルート）
// 名前の作業領域（操作の間だけ。usbfat.c の namework、finish() で返す）
typedef struct {
    char     path[NAME_MAX_BYTES + 1];      // パス（UTF-8、表示にも使う）
    char     newname[NAME_MAX_BYTES + 1];   // 名前を変えるときの新しい名前
    uint16_t lfn[LFN_MAX * 13];             // 読んでいる長い名前（UCS-2）
    uint16_t ucs[NAME_MAX_BYTES];           // 作る名前（UCS-2）。名前を確かめるときの作業にも使う
    uint8_t  comp_off[PATH_LEVELS], comp_len[PATH_LEVELS];
    bool     comp_83[PATH_LEVELS];          // その段が 8.3 で書ける（w_path に入っている）
    uint8_t  alias_used[ALIAS_MAX / 8 + 1]; // 別名の N がもう使われている
    uint32_t run_lba[MOD_MAX], cr_lba[MOD_MAX], mod_lba[MOD_MAX], lfnp_lba[MOD_MAX];
    uint16_t run_off[MOD_MAX], cr_off[MOD_MAX], mod_off[MOD_MAX], lfnp_off[MOD_MAX];
} nw_t;
#define nw ((nw_t *)namework)
_Static_assert(sizeof(nw_t) <= USBFAT_NAMEWORK_RESV, "nw_t does not fit the reserved name work area");
#define w_disp (nw->path)
// ファイルを書く / フォルダを作る / ファイルを読む / 消す / 名前を変える（消す・名前を変えるは 2026-10-05）
// 一覧・ストリーム読み出しは 2026-10-05（ファイラー）
enum { OP_WRITE, OP_MKDIR, OP_READ, OP_DELETE, OP_RENAME, OP_LIST, OP_STREAM, OP_ATTR, OP_FREE, OP_EXTENTS, OP_LINK };   // OP_LINK = 鎖をつなぐ（2026-11-20）   // OP_FREE = 空き容量（2026-10-18）、OP_EXTENTS = 置き場の一覧（2026-10-24）
static uint8_t  w_op;
static const char *w_in_path, *w_in_newname;   // S: の読み出し: パスの用意はアプリ時間に（write_begin）回す
static char     w_in_path_buf[NAME_MAX_BYTES + 1], w_in_newname_buf[NAME_MAX_BYTES + 1];
static bool     w_parse_pending;
static uint32_t w_stamp;                // 書く日時（UTC の秒。操作を始めたときの時計）
static uint8_t  w_newattr;              // 属性を変える: 新しい印（USBFAT_ATTR_CHANGE の分。USBFAT_ATTR_KEEP ならそのまま）
static uint32_t w_set_m, w_set_c, w_set_a;   // 日時も変える: DOS の形（0 ならそのまま。始めるときに直しておく）
static bool     w_keep_chain;           // 消すとき鎖を解放しない（usbfat_unlink、2026-11-20）
static bool     w_set_size_on;          // 大きさも書く（usbfat_set_size、2026-11-20）
static uint32_t w_set_size_v;
static uint8_t  w_set_c10;              // 作った時刻の 10ms 単位
// 作る名前（書く・フォルダを作るなら最後の段、名前を変えるなら新しい名前）
static const char *w_cname;
static unsigned w_clen, w_ucs_n;
static bool     w_cis83, w_clfn;        // 8.3 で書ける / 長い名前の項目が要る
static char     w_c83[11], w_alias[11]; // 8.3 の形、実際に書く短い名前
static uint8_t  w_cents;                // 項目の数（長い名前の項目 + 1）
static char     w_basis[8], w_bext[3];  // 別名の元（"BASIS~N.EXT"）
static unsigned w_basis_len;
// ディレクトリを読む間に覚えること
static uint8_t  w_lfn_n;                // 長い名前の断片の数（場所は nw->lfnp_*。組み立ては usbfat.c の lfn_*）
static unsigned w_lfn_len;              // 揃った長い名前の長さ（UCS-2 の数）
static uint8_t  w_cr_n, w_run_n;        // いま続いている空き項目の数、使う並びの数（場所は nw->cr_* / nw->run_*）
static bool     w_have_run, w_after_end;// 足りる並びが見つかった / 0x00 の項目（ここから先は未使用）を過ぎた
static uint8_t  w_mod_n;                // 消す項目（長い名前と短い名前。場所は nw->mod_*）
static bool     w_tfound, w_conflict, w_checking;
static uint32_t w_tclus;
static uint8_t  w_tattr, w_tent[32], w_newent[32];
static void   (*w_after_info)(void);
static usbfat_list_t *w_lout;           // 一覧の受け先
static usbfat_stream_t w_sfn;           // ストリーム読み出しの受け手
static bool     stream_mode;            // ストリーム読み出しの最中（鎖の読み出しに移ってから）
static uint8_t *(*w_ralloc)(uint32_t size);
static usbfat_load_done_fn w_rdone;
static usbfat_write_done_fn w_done;
static uint32_t *w_list;                // 使うクラスタ（ファイルの分、ディレクトリを伸ばすならその1つを最後に）
static uint32_t w_need, w_alloc;        // ファイルのクラスタ数、集めるクラスタ数（w_need + ディレクトリを伸ばす分）
static uint32_t w_found, w_scan, w_scanned;
static bool     w_exists, w_dir_ext;
static uint32_t w_old;                  // 置き換える前の先頭クラスタ
static uint32_t w_ent_lba, w_ent_off;   // 置き換えるファイルの項目の場所
static uint32_t w_i, w_sub, w_off;      // 書き込みの進み（クラスタの番号の添字、その中のセクタ、データの位置）
static uint32_t w_secs;                 // いま書いているセクタ数
static uint32_t w_dclus, w_dlba, w_dleft, w_dn, w_dir_last;   // ディレクトリを読む進み
static uint32_t w_ws = UINT32_MAX, w_wn;  // 空きを探すときに buf に読んだ FAT の窓（先頭セクタと数）
static bool     w_info_ok;              // FSInfo が正しく読めた
static uint32_t w_info_free, w_freed;
static uint32_t w_k;                    // FAT を書く進み
static void   (*w_next)(void);
static uint32_t w_t0;

// FAT の項目: FAT12 は 12 ビット（2つで3バイト。セクタの境目をまたぐことがある）、FAT16 は 2 バイト、FAT32 は 4 バイト
// （下位 28 ビット）。ent_byte はクラスタ c の項目の先頭のバイト位置、ent_len はその項目がかかるバイト数
static uint32_t ent_byte(uint32_t c) { return vol.fat == 32 ? c * 4u : vol.fat == 16 ? c * 2u : c + c / 2u; }
static uint32_t ent_len(void) { return vol.fat == 32 ? 4u : 2u; }
static uint32_t eoc(void) { return vol.fat == 32 ? 0x0FFFFFFFu : vol.fat == 16 ? 0xFFFFu : 0xFFFu; }
static bool     w_end(uint32_t v) { return v < 2u || v >= (vol.fat == 32 ? 0x0FFFFFF8u : vol.fat == 16 ? 0xFFF8u : 0xFF8u); }
static uint32_t clus_lba(uint32_t c) { return vol.data_lba + (c - 2u) * vol.spc; }
static uint32_t fat_get(const uint8_t *p, uint32_t c) {
    if (vol.fat == 32) return rd32(p) & 0x0FFFFFFFu;
    if (vol.fat == 16) return rd16(p);
    return (c & 1u) ? (uint32_t)(rd16(p) >> 4) : (uint32_t)(rd16(p) & 0x0FFFu);
}
static void fat_put(uint8_t *p, uint32_t c, uint32_t v) {
    if (vol.fat == 12) {                                    // 隣の項目の 4 ビットは残す
        if (c & 1u) { p[0] = (uint8_t)((p[0] & 0x0Fu) | ((v << 4) & 0xF0u)); p[1] = (uint8_t)(v >> 4); }
        else        { p[0] = (uint8_t)v; p[1] = (uint8_t)((p[1] & 0xF0u) | ((v >> 8) & 0x0Fu)); }
        return;
    }
    if (vol.fat == 32) {
        v = (rd32(p) & 0xF0000000u) | (v & 0x0FFFFFFFu);    // 上位 4 ビットは残す
        p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
    }
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

// ---- 名前（UTF-8 / UCS-2 / 8.3）----
static bool utf8_next(const char **pp, const char *end, uint32_t *cp) {
    const uint8_t *p = (const uint8_t *)*pp;
    if ((const char *)p >= end) return false;
    uint32_t c = *p++;
    unsigned more;
    if (c < 0x80u) more = 0;
    else if ((c & 0xE0u) == 0xC0u) { c &= 0x1Fu; more = 1; }
    else if ((c & 0xF0u) == 0xE0u) { c &= 0x0Fu; more = 2; }
    else if ((c & 0xF8u) == 0xF0u) { c &= 0x07u; more = 3; }
    else return false;
    for (unsigned i = 0; i < more; i++) {
        if ((const char *)p >= end || (*p & 0xC0u) != 0x80u) return false;
        c = (c << 6) | (*p++ & 0x3Fu);
    }
    static const uint32_t least[4] = { 0, 0x80u, 0x800u, 0x10000u };   // 必要以上に長い書き方は認めない
    if (c < least[more] || c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu)) return false;
    *pp = (const char *)p; *cp = c;
    return true;
}
// UTF-8 の名前を UCS-2（UTF-16）へ。入りきらない・正しくない UTF-8 なら -1
USBFAT_COLD static int to_ucs(const char *s, unsigned len, uint16_t *out, unsigned max) {
    const char *p = s, *end = s + len;
    unsigned n = 0;
    uint32_t c;
    while (p < end) {
        if (!utf8_next(&p, end, &c)) return -1;
        if (c >= 0x10000u) {                                // サロゲートの組
            if (n + 2u > max) return -1;
            c -= 0x10000u;
            out[n++] = (uint16_t)(0xD800u | (c >> 10)); out[n++] = (uint16_t)(0xDC00u | (c & 0x3FFu));
        } else {
            if (n + 1u > max) return -1;
            out[n++] = (uint16_t)c;
        }
    }
    return (int)n;
}
static uint16_t up16(uint16_t c) { return (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32u) : c; }
USBFAT_COLD static bool in_set(uint32_t c, const char *set) { return c && c < 0x80u && strchr(set, (int)c) != NULL; }
USBFAT_COLD static bool sfn_ok(uint32_t c) {                           // 短い名前に使える文字（大文字・数字・記号の一部）
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || in_set(c, "$%'-_@~`!(){}^#&");
}

// 長い名前として使えるか（Windows の決まり: 使えない文字 \ / : * ? " < > | と制御文字、末尾の空白とピリオド
// （"." と ".." も）、255 文字まで、正しい UTF-8）
USBFAT_COLD static bool name_ok(const char *s, unsigned len) {
    if (!len || len > NAME_MAX_BYTES || s[len - 1u] == ' ' || s[len - 1u] == '.') return false;
    for (unsigned i = 0; i < len; i++) {
        const uint8_t c = (uint8_t)s[i];
        if (c < 0x20u || in_set(c, "\\/:*?\"<>|")) return false;
    }
    return to_ucs(s, len, nw->ucs, NAME_MAX_BYTES) > 0;
}

// "NAME.EXT"（len バイト）-> 11 文字（大文字・空白で埋める）。8.3 で書けなければ false（空白は名前に含めない）
USBFAT_COLD static bool to83(const char *name, unsigned len, char out[11]) {
    memset(out, ' ', 11);
    unsigned i = 0, k = 0;
    for (; i < len && name[i] != '.'; i++) {
        if (k >= 8 || name[i] == ' ') return false;
        out[k++] = name[i];
    }
    if (!k) return false;
    if (i < len) {                                          // name[i] == '.'
        i++; k = 8;
        for (; i < len; i++) { if (k >= 11 || name[i] == ' ') return false; out[k++] = name[i]; }
    }
    for (k = 0; k < 11; k++) {
        char c = out[k];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != ' ' && !sfn_ok((uint8_t)c)) return false;
        out[k] = c;
    }
    return true;
}
USBFAT_COLD static void name83_str(const char *n, char out[13]) {     // 11 文字 -> "NAME.EXT"
    unsigned k = 0;
    for (unsigned i = 0; i < 8 && n[i] != ' '; i++) out[k++] = n[i];
    if (n[8] != ' ') { out[k++] = '.'; for (unsigned i = 8; i < 11 && n[i] != ' '; i++) out[k++] = n[i]; }
    out[k] = 0;
}

// 短い名前の項目 e が、名前 s（UTF-8、len バイト。8.3 の形が n83）と一致するか。lfn_ok なら直前の長い名前とも比べる
static bool name_match(const uint8_t *e, const char *s, unsigned len, const char *n83, bool is83, bool lfn_ok) {
    if (is83 && !memcmp(e, n83, 11)) return true;
    if (!lfn_ok) return false;
    const char *p = s, *end = s + len;
    unsigned i = 0;
    uint32_t c;
    while (p < end) {
        if (!utf8_next(&p, end, &c)) return false;
        if (c >= 0x10000u) {
            c -= 0x10000u;
            if (i + 2u > w_lfn_len || lfn_u[i] != (0xD800u | (c >> 10)) || lfn_u[i + 1u] != (0xDC00u | (c & 0x3FFu))) return false;
            i += 2u;
            continue;
        }
        if (i >= w_lfn_len || up16(lfn_u[i]) != up16((uint16_t)c)) return false;
        i++;
    }
    return i == w_lfn_len;
}
static bool match_level(const uint8_t *e, bool lfn_ok) {
    return name_match(e, nw->path + nw->comp_off[w_level], nw->comp_len[w_level], w_path[w_level], nw->comp_83[w_level], lfn_ok);
}

// ---- 長い名前の項目を集める（組み立ては usbfat.c の lfn_*。ここでは断片の場所も覚える: 消すときに使う）----
static void w_lfn_reset(void) { lfn_reset(); w_lfn_n = 0; }
static void w_lfn_add(const uint8_t *e, uint32_t lba, uint32_t off) {
    if (e[0] & 0x40u) w_lfn_n = 0;                          // 新しい並び
    if (!lfn_take(e)) { w_lfn_n = 0; return; }
    nw->lfnp_lba[w_lfn_n] = lba; nw->lfnp_off[w_lfn_n] = (uint16_t)off; w_lfn_n++;
}
static bool w_lfn_finish(const uint8_t *e) {               // 短い名前の項目 e の長い名前が揃っているか
    const int n = lfn_done(e);
    w_lfn_len = n < 0 ? 0u : (unsigned)n;
    return n >= 0;
}

// ---- 短い名前の別名 "BASIS~N.EXT"（Windows のやり方に倣う）----
USBFAT_COLD static char sfn_char(uint16_t c) {                         // 短い名前に使える文字へ（使えなければ '_'）
    c = up16(c);
    return sfn_ok(c) ? (char)c : '_';
}
USBFAT_COLD static void basis_make(void) {                             // nw->ucs の名前から BASIS（空白とピリオドを除く）と EXT
    int dot = -1;
    for (unsigned i = 0; i < w_ucs_n; i++) if (nw->ucs[i] == '.') dot = (int)i;
    const unsigned bend = dot > 0 ? (unsigned)dot : w_ucs_n;  // 先頭のピリオドは拡張子の区切りにしない
    w_basis_len = 0;
    for (unsigned i = 0; i < bend && w_basis_len < 8u; i++) {
        const uint16_t c = nw->ucs[i];
        if (c != ' ' && c != '.') w_basis[w_basis_len++] = sfn_char(c);
    }
    if (!w_basis_len) w_basis[w_basis_len++] = '_';
    memset(w_bext, ' ', 3);
    if (dot > 0)
        for (unsigned i = (unsigned)dot + 1u, k = 0; i < w_ucs_n && k < 3u; i++)
            if (nw->ucs[i] != ' ') w_bext[k++] = sfn_char(nw->ucs[i]);
}
USBFAT_COLD static void alias_make(unsigned n, char out[11]) {
    char d[4];
    unsigned nd = 0;
    for (unsigned v = n; v; v /= 10u) d[nd++] = (char)('0' + v % 10u);
    const unsigned keep = w_basis_len < 7u - nd ? w_basis_len : 7u - nd;
    memset(out, ' ', 8);
    memcpy(out, w_basis, keep);
    out[keep] = '~';
    for (unsigned i = 0; i < nd; i++) out[keep + 1u + i] = d[nd - 1u - i];
    memcpy(out + 8, w_bext, 3);
}
USBFAT_COLD static void alias_note(const uint8_t *e) {                 // e の短い名前が別名 "BASIS~N" なら、その N に印
    int t = -1;
    for (unsigned i = 0; i < 8; i++) if (e[i] == '~') t = (int)i;
    if (t < 0) return;
    unsigned n = 0, i = (unsigned)t + 1u;
    for (; i < 8u && e[i] >= '0' && e[i] <= '9'; i++) n = n * 10u + (unsigned)(e[i] - '0');
    if (i == (unsigned)t + 1u || n < 1u || n > ALIAS_MAX) return;
    char a[11];
    alias_make(n, a);
    if (!memcmp(e, a, 11)) nw->alias_used[n / 8u] |= (uint8_t)(1u << (n % 8u));
}
USBFAT_COLD static bool alias_pick(void) {                             // 書く短い名前を決める
    if (w_cis83) { memcpy(w_alias, w_c83, 11); return true; }
    for (unsigned n = 1; n <= ALIAS_MAX; n++)
        if (!(nw->alias_used[n / 8u] & (1u << (n % 8u)))) { alias_make(n, w_alias); return true; }
    return false;
}

// 作る名前を用意する（UCS-2・8.3 の形・長い名前が要るか・項目の数・別名の元）
USBFAT_COLD static bool cname_setup(const char *s, unsigned len) {
    w_cname = s; w_clen = len;
    w_cis83 = to83(s, len, w_c83);
    const int n = to_ucs(s, len, nw->ucs, NAME_MAX_BYTES);
    if (n <= 0) return false;
    w_ucs_n = (unsigned)n;
    bool lower = false;
    for (unsigned i = 0; i < len; i++) if (s[i] >= 'a' && s[i] <= 'z') lower = true;
    w_clfn = !w_cis83 || lower;                             // 8.3 で書けて大文字だけなら、短い名前だけ
    w_cents = (uint8_t)(1u + (w_clfn ? (w_ucs_n + 12u) / 13u : 0u));
    if (!w_cis83) basis_make();
    return w_cents <= MOD_MAX;
}

static void w_end_all(bool ok, const char *why) {
    if (w_list) { if (w_list_psram) app_free_psram(w_list); else app_free(w_list); w_list = NULL; }
    w_wait = false; w_pull = NULL;
    write_mode = false;
    const uint8_t op = w_op;
    usbfat_write_done_fn done = w_done;
    usbfat_load_done_fn rdone = w_rdone;
    finish();
    if (op == OP_READ) { if (rdone) rdone(false, NULL, 0, ""); }   // 読むときは、ここへ来るのは失敗だけ
    else if (op == OP_STREAM) { if (w_sfn.end) w_sfn.end(false); }
    else if (done) done(ok, why);
}

static void w_fail(const char *why) {
    printf("[fatwr] %s: FAILED -- %s\n", w_disp, why);
    w_end_all(false, why);
}

static bool w_cb(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if (cb->csw->status != 0) { w_fail("I/O error"); return false; }
    w_next();
    return true;
}

// 読み先の役割を明示する。S: を読むだけのときは buf / fatc / dirsec / infosec が NULL なので、
// ポインタの値から役割を決めると FAT の読みが RD_BUF になって fatc に載らない（2026-11-02）。
// そのまま fw_entry が NULL + 位置を返し、実機では ROM の値を FAT の項目として読んでいた。
static void w_read_role(uint32_t lba, uint32_t n, uint8_t *dst, int role, void (*next)(void)) {
    w_next = next;
    if (!read_secs_role(lba, n, dst, role, w_cb)) w_fail("could not start a read");
}
static void w_read(uint32_t lba, uint32_t n, uint8_t *dst, void (*next)(void)) {
    w_read_role(lba, n, dst, read_role(dst), next);
}

USBFAT_COLD static void w_write(uint32_t lba, uint32_t n, const uint8_t *src, void (*next)(void)) {
    w_next = next;
    if (usbfat_verbose) printf("[fatwr]  WRITE(10) LBA %lu x %lu\n", (unsigned long)lba, (unsigned long)n);
    if (!dev_io(true, lba, n, (uint8_t *)src, w_cb)) w_fail("could not start a write");
}

// ---- FAT の2セクタの控え（書き換えたら印を付け、ほかへ移るときに2つの FAT へ書き戻す）----
// 2セクタなのは、FAT12 の項目がセクタの境目をまたぐことがあるため（またぐ項目も1回で読み書きできる）
static uint32_t fw_sec = UINT32_MAX, fw_n, fw_want;
static bool     fw_dirty;
static void   (*fw_after)(void);

static uint32_t fw_count(uint32_t sec) { return vol.fatsz - sec < 2u ? vol.fatsz - sec : 2u; }
static void fw_read_done(void) { fw_sec = fw_want; fw_n = fw_count(fw_want); fw_dirty = false; fw_after(); }
static void fw_load_new(void) { w_read_role(vol.fat_lba + fw_want, fw_count(fw_want), fatc, RD_FAT, fw_read_done); }
USBFAT_COLD static void fw_wb2(void) { fw_dirty = false; if (fw_want == UINT32_MAX) fw_after(); else fw_load_new(); }
USBFAT_COLD static void fw_wb1(void) {
    if (vol.nfats > 1) w_write(vol.fat_lba + vol.fatsz + fw_sec, fw_n, fatc, fw_wb2);   // 2つ目の FAT
    else fw_wb2();
}
// FAT のセクタ sec から2つを控えに載せてから after を続ける（控えが書き換わっていれば先に書き戻す）
static void fw_load(uint32_t sec, void (*after)(void)) {
    fw_want = sec; fw_after = after;
    if (fw_dirty) w_write(vol.fat_lba + fw_sec, fw_n, fatc, fw_wb1);
    else fw_load_new();
}
// 書き換えた控えを書き戻してから after を続ける
USBFAT_COLD static void fw_flush(void (*after)(void)) {
    if (!fw_dirty) { after(); return; }
    fw_want = UINT32_MAX; fw_after = after;
    w_write(vol.fat_lba + fw_sec, fw_n, fatc, fw_wb1);
}
// クラスタ c の項目が控えに載っていれば、その場所を返す（載っていなければ fw_load して NULL）
static uint8_t *fw_entry(uint32_t c, void (*retry)(void)) {
    const uint32_t b = ent_byte(c), sec = b / SEC, last = (b + ent_len() - 1u) / SEC;
    if (fw_sec == UINT32_MAX || sec < fw_sec || last >= fw_sec + fw_n) { fw_load(sec, retry); return NULL; }
    return fatc + (b - fw_sec * SEC);
}

// ---- 8. FSInfo を書き直す（FAT32）----
USBFAT_COLD static void w_all_done(void) {
    const uint32_t us = time_us_32() - w_t0;
    char a[13];
    name83_str(w_alias, a);
    if (w_op == OP_DELETE)
        printf("[fatwr] %s%s: deleted (%lu clusters freed) in %lu ms\n", w_disp, (w_tattr & 0x10) ? "/" : "",
               (unsigned long)w_freed, (unsigned long)(us / 1000u));
    else if (w_op == OP_RENAME)
        printf("[fatwr] %s: renamed to %s%s%s%s in %lu ms\n", w_disp, nw->newname, w_clfn ? " (short name " : "",
               w_clfn ? a : "", w_clfn ? ")" : "", (unsigned long)(us / 1000u));
    else if (w_op == OP_MKDIR)
        printf("[fatwr] %s/: directory created%s%s%s%s in %lu ms\n", w_disp, w_clfn ? " (short name " : "",
               w_clfn ? a : "", w_clfn ? ")" : "", w_dir_ext ? " (the parent directory grew by one cluster)" : "",
               (unsigned long)(us / 1000u));
    else
        printf("[fatwr] %s: %s %lu bytes (%lu clusters%s%s%s) in %lu ms\n", w_disp, w_exists ? "replaced with" : "created,",
               (unsigned long)w_size, (unsigned long)w_need, w_dir_ext ? ", the directory grew by one cluster" : "",
               (w_clfn && !w_exists) ? ", short name " : "", (w_clfn && !w_exists) ? a : "", (unsigned long)(us / 1000u));
    w_end_all(true, NULL);
}
USBFAT_COLD static void w_info(void) {
    if (!w_info_ok || (!w_alloc && !w_freed)) { w_all_done(); return; }   // 数が変わらなければ書かない
    if (w_info_free != 0xFFFFFFFFu) {                       // 0xFFFFFFFF は「数えていない」のまま
        const uint32_t f = w_info_free + w_freed - w_alloc;
        infosec[488] = (uint8_t)f; infosec[489] = (uint8_t)(f >> 8); infosec[490] = (uint8_t)(f >> 16); infosec[491] = (uint8_t)(f >> 24);
    }
    if (w_alloc) {                                          // 次に探し始める位置（最後に見た次）。消すだけなら変えない
        const uint32_t h = w_scan;
        infosec[492] = (uint8_t)h; infosec[493] = (uint8_t)(h >> 8); infosec[494] = (uint8_t)(h >> 16); infosec[495] = (uint8_t)(h >> 24);
    }
    w_write(vol.fsinfo, 1, infosec, w_all_done);
}

// ---- 7. 古いクラスタの鎖を解放する ----
static uint32_t w_free_c, w_free_n;
USBFAT_COLD static void w_free_step(void) {
    for (;;) {
        if (w_free_c < 2u || w_free_c >= vol.clusters + 2u || ++w_free_n > vol.clusters) { fw_flush(w_info); return; }
        uint8_t *p = fw_entry(w_free_c, w_free_step);
        if (!p) { w_free_n--; return; }                      // FAT を読んでから続ける（数え直さない）
        const uint32_t nx = fat_get(p, w_free_c);
        fat_put(p, w_free_c, 0);
        fw_dirty = true;
        w_freed++;
        if (w_end(nx)) { fw_flush(w_info); return; }
        w_free_c = nx;
    }
}

// ---- 鎖をつなぐ（OP_LINK、2026-11-20、#79 の結合）: FAT[from[i]] = to[i]。from[i] は鎖の終わりのはず ----
static const uint32_t *lk_from, *lk_to;
static unsigned lk_n, lk_i;
USBFAT_COLD static void lk_done(void) {
    printf("[fatwr] linked %u cluster chains in %lu ms\n", lk_n, (unsigned long)((time_us_32() - w_t0) / 1000u));
    w_end_all(true, NULL);
}
USBFAT_COLD static void lk_step(void) {
    const uint32_t eoc_min = vol.fat == 32 ? 0x0FFFFFF8u : vol.fat == 16 ? 0xFFF8u : 0xFF8u;
    for (; lk_i < lk_n; lk_i++) {
        const uint32_t c = lk_from[lk_i], v = lk_to[lk_i];
        if (c < 2u || c >= vol.clusters + 2u || v < 2u || v >= vol.clusters + 2u) { w_fail("a cluster out of range"); return; }
        uint8_t *p = fw_entry(c, lk_step);
        if (!p) return;                                     // FAT を読んでから続ける
        const uint32_t cur = fat_get(p, c);
        if (cur == v) continue;                             // もうつながっている（やり直し）
        if (cur < eoc_min) { w_fail("not the end of a cluster chain"); return; }
        fat_put(p, c, v);
        fw_dirty = true;
    }
    fw_flush(lk_done);
}
USBFAT_COLD static void lk_begin(void) {
    fw_sec = UINT32_MAX; fw_dirty = false;
    w_t0 = time_us_32();
    lk_i = 0;
    lk_step();
}

// ---- 項目をまとめて書き換える: 関わるセクタを1つずつ読み、そのセクタにある項目を直して書き戻す ----
// （1つの名前の項目は、セクタやクラスタの境目をまたいで並ぶことがある）。fill(k, e) が k 番目の項目 e を作る
static uint32_t *px_lba;
static uint16_t *px_off;
static uint8_t   px_n, px_i;
static void    (*px_fill)(unsigned k, uint8_t *e);
static void    (*px_after)(void);
static void px_next(void);
USBFAT_COLD static void px_written(void) { px_i++; px_next(); }
USBFAT_COLD static void px_read(void) {
    const uint32_t lba = px_lba[px_i];
    for (unsigned k = 0; k < px_n; k++) if (px_lba[k] == lba) px_fill(k, dirsec + px_off[k]);
    w_write(lba, 1, dirsec, px_written);
}
USBFAT_COLD static void px_next(void) {
    for (; px_i < px_n; px_i++) {                           // まだ直していないセクタ（同じセクタは1回でまとめて直した）
        bool before = false;
        for (unsigned k = 0; k < px_i; k++) if (px_lba[k] == px_lba[px_i]) { before = true; break; }
        if (before) continue;
        w_read_role(px_lba[px_i], 1, dirsec, RD_DIR, px_read);
        return;
    }
    px_after();
}
USBFAT_COLD static void px_start(uint32_t *lba, uint16_t *off, uint8_t n, void (*fill)(unsigned, uint8_t *), void (*after)(void)) {
    px_lba = lba; px_off = off; px_n = n; px_fill = fill; px_after = after; px_i = 0;
    px_next();
}
USBFAT_COLD static void erase_fill(unsigned k, uint8_t *e) { (void)k; e[0] = 0xE5; }
// 作る項目: 先に長い名前の項目（最後の断片から）、最後に短い名前の項目
USBFAT_COLD static void ent_fill(unsigned k, uint8_t *e) {
    const unsigned nl = w_cents - 1u;
    if (k >= nl) { memcpy(e, w_newent, 32); return; }
    const unsigned seq = nl - k, base = (seq - 1u) * 13u;
    memset(e, 0, 32);
    e[0] = (uint8_t)(seq | (k == 0 ? 0x40u : 0u));
    e[11] = 0x0F;
    e[13] = lfn_sum(w_newent);
    for (unsigned j = 0; j < 13; j++) {                     // 名前の後ろは 0x0000 を1つ、その先は 0xFFFF
        const unsigned i = base + j;
        const uint16_t v = i < w_ucs_n ? nw->ucs[i] : i == w_ucs_n ? 0x0000u : 0xFFFFu;
        e[lfn_pos[j]] = (uint8_t)v; e[lfn_pos[j] + 1u] = (uint8_t)(v >> 8);
    }
}

// ---- 7. 古いクラスタの鎖を解放する（置き換え・消す）----
USBFAT_COLD static void w_entry_done(void) {
    if (w_exists && w_old >= 2u) { w_free_c = w_old; w_free_n = 0; w_free_step(); }
    else w_info();
}
USBFAT_COLD static void w_erase_old(void) { px_start(nw->mod_lba, nw->mod_off, w_mod_n, erase_fill, w_info); }   // 名前の変更の古い項目

// ---- 6. ディレクトリの項目を書く ----
// 時刻・日付・先頭クラスタ・大きさ（名前と属性は呼び出し側）
// 日時を項目に入れる。fresh = 作る（作った日時も入れる）。e[13] は作った時刻の 10ms 単位（2 秒の端数の 1 秒を入れる）
USBFAT_COLD static void w_stamp_fill(uint8_t *e, bool fresh) {
    const uint32_t dt = fs_dos_from_utc(w_stamp);
    const uint16_t time = (uint16_t)dt, date = (uint16_t)(dt >> 16);
    if (fresh) {                                            // 作った時刻・日付（置き換えでは元のまま）
        e[13] = (uint8_t)((w_stamp % 2u) * 100u);
        e[14] = (uint8_t)time; e[15] = (uint8_t)(time >> 8); e[16] = (uint8_t)date; e[17] = (uint8_t)(date >> 8);
    }
    e[18] = (uint8_t)date; e[19] = (uint8_t)(date >> 8);    // 最後に開いた日
    e[22] = (uint8_t)time; e[23] = (uint8_t)(time >> 8);    // 書いた時刻・日付
    e[24] = (uint8_t)date; e[25] = (uint8_t)(date >> 8);
}
USBFAT_COLD static void w_short_fill(uint8_t *e, bool fresh) {
    w_stamp_fill(e, fresh);
    if (!fresh) e[11] |= 0x20;                              // 書き換えた: アーカイブの印（Windows と同じ）
    const uint32_t first = w_need ? w_list[0] : 0u;
    e[20] = vol.fat == 32 ? (uint8_t)(first >> 16) : 0u; e[21] = vol.fat == 32 ? (uint8_t)(first >> 24) : 0u;
    e[26] = (uint8_t)first; e[27] = (uint8_t)(first >> 8);
    e[28] = (uint8_t)w_size; e[29] = (uint8_t)(w_size >> 8); e[30] = (uint8_t)(w_size >> 16); e[31] = (uint8_t)(w_size >> 24);
}
USBFAT_COLD static void w_entry(void) {
    if (w_exists) {                                         // 置き換え: 短い名前の項目だけを直す（長い名前はそのまま）
        w_short_fill(dirsec + w_ent_off, false);
        w_write(w_ent_lba, 1, dirsec, w_entry_done);
        return;
    }
    if (w_op == OP_RENAME) {                                // 名前の変更: 元の項目の写しに新しい名前
        memcpy(w_newent, w_tent, 32);
        memcpy(w_newent, w_alias, 11);
        w_newent[12] = 0;                                   // 小文字の印（Windows NT）は使わない
    } else {
        memset(w_newent, 0, 32);
        memcpy(w_newent, w_alias, 11);
        w_newent[11] = w_op == OP_MKDIR ? 0x10 : 0x20;      // フォルダ / アーカイブ
        w_short_fill(w_newent, true);
    }
    for (unsigned i = 0; i < w_run_n; i++) {                // 伸ばして足したクラスタの中の場所を、番地にする
        if (!(nw->run_lba[i] & RUN_NEW)) continue;
        const uint32_t k = nw->run_lba[i] & 0xFFFFu;
        nw->run_lba[i] = clus_lba(w_list[w_need]) + k * 32u / SEC;
        nw->run_off[i] = (uint16_t)(k * 32u % SEC);
    }
    px_start(nw->run_lba, nw->run_off, w_run_n, ent_fill, w_op == OP_RENAME ? w_erase_old : w_entry_done);
}

// ---- 5. FAT を書く: ファイルの鎖、ルートを伸ばすならそのクラスタ（鎖の終わり）と、ルートの最後からのつなぎ ----
USBFAT_COLD static void w_fat_step(void) {
    const uint32_t total = w_need + (w_dir_ext ? 2u : 0u);
    while (w_k < total) {
        uint32_t c, v;
        if (w_k < w_need) { c = w_list[w_k]; v = w_k + 1u < w_need ? w_list[w_k + 1u] : eoc(); }
        else if (w_k == w_need) { c = w_list[w_need]; v = eoc(); }
        else { c = w_dir_last; v = w_list[w_need]; }
        uint8_t *p = fw_entry(c, w_fat_step);
        if (!p) return;
        fat_put(p, c, v);
        fw_dirty = true;
        w_k++;
    }
    fw_flush(w_entry);
}

// ---- 4a. フォルダを作るなら、そのクラスタを 0 で埋め、先頭に "." と ".." を書く ----
USBFAT_COLD static void w_dot(uint8_t *e, const char *name, uint32_t clus) {
    memset(e, 0, 32);
    memcpy(e, name, 11);
    e[11] = 0x10;
    w_stamp_fill(e, true);
    if (vol.fat == 32) { e[20] = (uint8_t)(clus >> 16); e[21] = (uint8_t)(clus >> 24); }
    e[26] = (uint8_t)clus; e[27] = (uint8_t)(clus >> 8);
}
static void w_zero_step(void);
static void w_zero_begin(void);
static uint32_t w_msub;
USBFAT_COLD static void w_mkdir_step(void) {
    if (w_msub >= vol.spc) {                                // 書き終えた: 親を伸ばすならそのクラスタも 0 で埋める
        if (w_dir_ext) { memset(buf, 0, CHUNK); w_zero_begin(); }
        else { w_k = 0; w_fat_step(); }
        return;
    }
    const uint32_t n = vol.spc - w_msub < CHUNK / SEC ? vol.spc - w_msub : CHUNK / SEC;
    memset(buf, 0, n * SEC);
    if (!w_msub) {                                          // 先頭: "." は自分、".." は親（ルートなら 0）
        w_dot(buf, ".          ", w_list[0]);
        w_dot(buf + 32, "..         ", w_parent);
    }
    const uint32_t lba = clus_lba(w_list[0]) + w_msub;
    w_msub += n;
    w_write(lba, n, buf, w_mkdir_step);
}

// ---- 4b. ディレクトリを伸ばすなら、足すクラスタを 0 で埋める ----
static uint32_t w_zsub;
USBFAT_COLD static void w_zero_begin(void) { w_zsub = 0; w_zero_step(); }
USBFAT_COLD static void w_zero_step(void) {
    if (w_zsub >= vol.spc) { w_k = 0; w_fat_step(); return; }
    const uint32_t n = vol.spc - w_zsub < CHUNK / SEC ? vol.spc - w_zsub : CHUNK / SEC;
    const uint32_t lba = clus_lba(w_list[w_need]) + w_zsub;
    w_zsub += n;
    w_write(lba, n, buf, w_zero_step);
}

// ---- 4. データを書く ----
static void w_data_step(void);
USBFAT_COLD static void w_data_done(void) {
    w_off += w_secs * SEC;
    uint32_t left = w_secs;                                 // w_secs セクタぶん、クラスタをまたいで進む
    while (left) {
        const uint32_t take = vol.spc - w_sub < left ? vol.spc - w_sub : left;
        w_sub += take; left -= take;
        if (w_sub == vol.spc) { w_sub = 0; w_i++; }
    }
    w_data_step();
}
USBFAT_COLD static void w_data_step(void) {
    if (w_cancel) { w_cancel = false; w_fail("cancelled"); return; }
    const uint32_t total_secs = (w_size + SEC - 1u) / SEC;
    if (w_off / SEC >= total_secs) {                        // データを書き終えた
        if (w_dir_ext) { memset(buf, 0, CHUNK); w_zero_begin(); }
        else { w_k = 0; w_fat_step(); }
        return;
    }
    // いまのクラスタから、連続しているクラスタをまたいで CHUNK まで束ねる
    const uint32_t max_secs = CHUNK / SEC;
    uint32_t want = total_secs - w_off / SEC;
    if (want > max_secs) want = max_secs;
    uint32_t n = 0, i = w_i, sub = w_sub;
    while (n < want) {
        const uint32_t take = vol.spc - sub < want - n ? vol.spc - sub : want - n;
        n += take; sub += take;
        if (sub == vol.spc) {
            if (i + 1u >= w_need || w_list[i + 1u] != w_list[i] + 1u) break;   // 続きのクラスタが隣でない
            i++; sub = 0;
        }
    }
    w_secs = n;
    const uint32_t bytes = n * SEC;
    const uint32_t have = w_size - w_off < bytes ? w_size - w_off : bytes;
    if (w_pull) {                                           // 出し元から引き取る（足りなければ待つ）
        while (w_fill < have) {
            const uint32_t got = w_pull(buf + w_fill, have - w_fill);
            if (!got) { w_wait = true; return; }
            w_fill += got;
        }
        w_fill = 0;
    } else memcpy(buf, w_data + w_off, have);
    if (have < bytes) memset(buf + have, 0, bytes - have);                       // 最後のセクタの残りは 0
    w_write(clus_lba(w_list[w_i]) + w_sub, n, buf, w_data_done);
}

// ---- 3. 空きクラスタを集める（読むだけ。FAT を buf に最大 CHUNK ずつ読む）----
USBFAT_COLD static void w_scan_step(void) {
    while (w_found < w_alloc) {
        if (w_scanned >= vol.clusters) { w_fail("the disk is full"); return; }
        const uint32_t b = ent_byte(w_scan), sec = b / SEC, last = (b + ent_len() - 1u) / SEC;
        if (w_ws == UINT32_MAX || sec < w_ws || last >= w_ws + w_wn) {
            w_ws = sec;
            w_wn = vol.fatsz - sec < CHUNK / SEC ? vol.fatsz - sec : CHUNK / SEC;
            w_read(vol.fat_lba + w_ws, w_wn, buf, w_scan_step);
            return;
        }
        if (!fat_get(buf + (b - w_ws * SEC), w_scan)) w_list[w_found++] = w_scan;
        w_scanned++;
        if (++w_scan >= vol.clusters + 2u) w_scan = 2u;     // 終わりまで来たら先頭から（FSInfo の位置から探し始めたとき）
    }
    w_i = 0; w_sub = 0; w_off = 0;
    if (w_op == OP_MKDIR) { w_msub = 0; w_mkdir_step(); }
    else w_data_step();
}

USBFAT_COLD static void w_scan_begin(void) {
    const uint32_t h = w_info_ok ? rd32(infosec + 492) : 0u;
    w_scan = (h >= 2u && h < vol.clusters + 2u) ? h : 2u;   // FSInfo の「次に探し始める位置」があれば、そこから
    w_found = 0; w_scanned = 0; w_ws = UINT32_MAX;
    w_scan_step();
}

// ---- 2. FSInfo を読む（FAT32）----
USBFAT_COLD static void w_info_read(void) {
    w_info_ok = rd32(infosec) == 0x41615252u && rd32(infosec + 484) == 0x61417272u && rd32(infosec + 508) == 0xAA550000u;
    w_info_free = w_info_ok ? rd32(infosec + 488) : 0xFFFFFFFFu;
    if (w_info_free != 0xFFFFFFFFu && w_info_free > vol.clusters) w_info_free = 0xFFFFFFFFu;   // ありえない値は使わない
    w_after_info();
}

// ---- 消す（2026-10-05）----
// 長い名前の項目と短い名前の項目を「消した」印（0xE5）にし（長い名前を残すと、持ち主の無い長い名前として PC の
// エラーチェックに見つかる）、そのあと鎖を解放し、FSInfo の数を直す
USBFAT_COLD static void w_after_erase(void) {
    if (w_keep_chain) { w_info(); return; }                // usbfat_unlink: 鎖はほかのファイルへつなぐので残す（w_freed は 0）
    if (w_tclus >= 2u) { w_free_c = w_tclus; w_free_n = 0; w_free_step(); }   // 鎖を解放し、FSInfo を直す
    else w_info();
}
USBFAT_COLD static void w_mod_begin(void) { px_start(nw->mod_lba, nw->mod_off, w_mod_n, erase_fill, w_after_erase); }
USBFAT_COLD static void w_mod_start(void) {                             // FSInfo を読んでから項目を消す
    w_after_info = w_mod_begin;
    if (vol.fsinfo) w_read_role(vol.fsinfo, 1, infosec, RD_INFO, w_info_read);
    else { w_info_ok = false; w_mod_begin(); }
}

// フォルダを消すときは、中が空か（"." と ".." と消した項目しか無いか）を確かめる。w_checking の間、w_dir_scanned から呼ぶ
static void w_dir_piece(void);
static void w_dir_next(void);
USBFAT_COLD static bool w_check_scanned(void) {                         // true = 終わり（空だった・空でなかった）
    for (uint32_t o = 0; o < w_dn * SEC; o += 32u) {
        const uint8_t *e = buf + o;
        if (e[0] == 0x00) { w_checking = false; w_mod_start(); return true; }
        if (e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 0x08)) continue;
        if (e[0] == '.' && (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) continue;
        w_fail("the directory is not empty"); return true;
    }
    return false;
}

// ---- 1. パスをたどり、最後のディレクトリで同じ名前と空き項目を探す ----
// ディレクトリは、FAT12 / FAT16 のルートだけが固定の領域（w_dclus = 0）で、ほかはすべてクラスタの鎖。
// 鎖のディレクトリは、空き項目が無ければクラスタを1つ足して伸ばす（w_dir_ext）。
static void w_dir_found(void);
static void w_dir_end(void);
static void w_dir_piece(void);
static void w_read_begin(uint32_t clus, uint32_t size);
static void w_dir_next(void) {                              // 鎖の次のクラスタへ
    uint8_t *p = fw_entry(w_dclus, w_dir_next);
    if (!p) return;
    const uint32_t nx = fat_get(p, w_dclus);
    if (w_end(nx)) {
        w_dir_last = w_dclus;
        if (w_checking) { w_checking = false; w_mod_start(); return; }    // 消すフォルダは最後まで空だった
        w_dir_end();                                                        // 最後まで見た: 結果で次を決める
        return;
    }
    w_dclus = nx; w_dlba = clus_lba(nx); w_dleft = vol.spc;
    w_dir_piece();
}
static void w_dir_reset(void) {                            // ディレクトリを読み始めるときに覚えたことを捨てる
    w_lfn_reset();
    w_cr_n = 0; w_run_n = 0; w_have_run = false; w_after_end = false;
    memset(nw->alias_used, 0, sizeof nw->alias_used);
}
static void w_descend(uint32_t c) {                         // 途中の段のフォルダへ降りる
    w_level++;
    w_parent = c;
    w_dclus = c; w_dlba = clus_lba(c); w_dleft = vol.spc; w_dir_last = c;
    w_dir_reset();
    w_dir_piece();
}
// ---- 一覧（OP_LIST）: 指定のフォルダまで降りたら、その中の項目を呼び出し側の表に詰める ----
// DOS の日時 -> UTC の秒。完了の受け口から呼ぶので SRAM（3 か所に展開すると 0.7KB 増えた。暦の計算は fs_civil_utc の 1 つにまとめる）
#define dos_utc(dos) fs_utc_from_dos_fast(dos)
static bool w_listing(void) { return w_op == OP_LIST && w_level == w_levels; }
static void w_list_add(const uint8_t *e, bool lfn_ok) {
    usbfat_list_t *o = w_lout;
    if (e[0] == '.' && (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) return;   // . と ..
    if (o->n >= o->max) { o->truncated = true; return; }
    char *dst = o->pool + o->pool_used;
    const unsigned room = o->pool_size - o->pool_used;
    if (room < 16u) { o->truncated = true; return; }
    if (lfn_ok) u16_to_utf8(lfn_u, w_lfn_len, dst, room < 256u ? room : 256u);
    else {                                                  // 8.3。Windows NT の小文字の印（12 バイト目）も見る
        unsigned k = 0;
        for (unsigned i = 0; i < 11; i++) {
            if (i == 8 && e[8] != ' ') dst[k++] = '.';
            uint8_t c = e[i];
            if (c == ' ') continue;
            if (i == 0 && c == 0x05) c = 0xE5;              // 先頭が 0xE5 の名前はこう書く決まり
            if (c >= 'A' && c <= 'Z' && (e[12] & (i < 8 ? 0x08u : 0x10u))) c = (uint8_t)(c + 32u);
            dst[k++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
        }
        dst[k] = 0;
    }
    const unsigned len = (unsigned)strlen(dst);
    usbfat_dirent_t *d = &o->ents[o->n++];
    d->size = rd32(e + 28); d->name_off = (uint16_t)o->pool_used; d->name_len = (uint8_t)(len > 255u ? 255u : len);
    d->attr = e[11];
    d->mtime = dos_utc(rd32(e + 22));
    d->ctime = dos_utc(rd32(e + 14));
    if (d->ctime && e[13] >= 100u && e[13] < 200u) d->ctime++;   // 10ms 単位の端数（1 秒まで）
    d->atime = dos_utc((uint32_t)rd16(e + 18) << 16);       // 日付だけ
    o->pool_used += len + 1u;
}

// ---- 置き場の一覧（OP_EXTENTS、2026-10-24、Doom の WAD を好きな位置から読むため）: 見つけたファイルの鎖を 1 度たどって、
// 続いたセクタの並び（機器の LBA と数）にまとめる。読むのは usbfat_raw_read で
static usbfat_extent_t *x_out;
static unsigned x_max;
static usbfat_extents_t *x_res;
static uint32_t x_cur, x_left;
static bool x_added;
static void x_fail_end(bool ok) { (void)ok; w_fail("reading the FAT failed"); }
static void x_step(void) {
    for (;;) {
        if (!x_added) {
            const uint32_t lba = vol.data_lba + (x_cur - 2u) * vol.spc;
            usbfat_extent_t *last = x_res->n ? &x_out[x_res->n - 1u] : NULL;
            if (last && last->lba + last->secs == lba) last->secs += vol.spc;
            else if (x_res->n == x_max) { w_fail("the file is too fragmented"); return; }
            else { x_out[x_res->n].lba = lba; x_out[x_res->n].secs = vol.spc; x_res->n++; }
            x_added = true;
            if (!--x_left) { x_res->last_clus = x_cur; w_end_all(true, NULL); return; }
        }
        uint32_t nx;
        if (!fat_next(x_cur, &nx)) { ch.on_end = x_fail_end; fat_load(x_cur, x_step); return; }
        if (is_end(nx)) { w_fail("the cluster chain is shorter than the file"); return; }
        x_cur = nx; x_added = false;
    }
}
static void w_extents_begin(uint32_t clus, uint32_t size) {
    x_res->size = size; x_res->n = 0;
    const uint32_t cb = (uint32_t)vol.spc * SEC;
    x_res->clus_bytes = cb; x_res->first_clus = size ? clus : 0u; x_res->last_clus = 0;
    x_left = (size + cb - 1u) / cb;
    fatc_lba = UINT32_MAX;
    if (!x_left) { w_end_all(true, NULL); return; }
    if (is_end(clus)) { w_fail("no clusters"); return; }
    x_cur = clus; x_added = false;
    x_step();
}

// ---- ストリーム読み出し（OP_STREAM）: 見つけたファイルを鎖の読み出しで、読んだ分ずつ受け手へ ----
static void stream_end_cb(bool ok) {
    void (*end)(bool) = w_sfn.end;
    stream_mode = false;
    finish();
    if (end) end(ok);
}
static void w_stream_begin(uint32_t clus, uint32_t size) {
    write_mode = false; load_mode = false; stream_mode = true;   // ここからは鎖の読み出し（外れたら usbfat_device_gone）
    file_size = size;
    if (w_sfn.start) w_sfn.start(size);
    fatc_lba = UINT32_MAX;
    t0 = time_us_32();
    if (!size || is_end(clus)) { stream_end_cb(true); return; }
    chain_start(clus, size, w_sfn.data, stream_end_cb);
}

// 項目1つの扱い。戻り値: 続ける / ディレクトリの終わり（これ以上見ない）/ 次へ進めた（ここで抜ける）
enum { E_NEXT, E_STOP, E_TAKEN };
static uint32_t ent_clus(const uint8_t *e) { return rd16(e + 26) | (vol.fat == 32 ? (uint32_t)rd16(e + 20) << 16 : 0u); }
static bool w_creating(void) {                              // 最後の段で、項目を作る操作（書く・フォルダを作る・名前を変える）
    return w_level + 1u == w_levels && (w_op == OP_WRITE || w_op == OP_MKDIR || w_op == OP_RENAME);
}
// 空き項目: 続いた並びに足し、作る名前の項目の数に届いたら、その並びを使う
static void run_add(uint32_t lba, uint32_t off) {
    if (w_have_run) return;
    if (w_cr_n < MOD_MAX) { nw->cr_lba[w_cr_n] = lba; nw->cr_off[w_cr_n] = (uint16_t)off; w_cr_n++; }
    if (w_cr_n < w_cents) return;
    memcpy(nw->run_lba, nw->cr_lba, w_cents * sizeof nw->run_lba[0]);
    memcpy(nw->run_off, nw->cr_off, w_cents * sizeof nw->run_off[0]);
    w_run_n = w_cents; w_have_run = true;
}
// 消す・名前を変える: 目当ての項目と、その前に続く長い名前の項目を覚える（名前を変えるなら、新しい名前とぶつからないかも見る）
static int w_ent_modify(const uint8_t *e, uint32_t lba, uint32_t off, bool lfn_ok) {
    const bool target = match_level(e, lfn_ok);
    if (w_op == OP_RENAME && !target && name_match(e, w_cname, w_clen, w_c83, w_cis83, lfn_ok)) w_conflict = true;
    if (!target || w_tfound) return E_NEXT;
    w_tfound = true; w_tattr = e[11]; w_tclus = ent_clus(e);
    memcpy(w_tent, e, 32);
    w_mod_n = 0;
    if (lfn_ok)
        for (unsigned k = 0; k < w_lfn_n; k++) { nw->mod_lba[w_mod_n] = nw->lfnp_lba[k]; nw->mod_off[w_mod_n] = nw->lfnp_off[k]; w_mod_n++; }
    nw->mod_lba[w_mod_n] = lba; nw->mod_off[w_mod_n] = (uint16_t)off; w_mod_n++;   // 最後が短い名前の項目
    return w_op == OP_RENAME ? E_NEXT : E_STOP;             // 消す・属性を変えるなら、ここで足りる（名前を変えるなら最後まで見る）
}
// 名前が一致した項目（書く・フォルダを作る・読む、と途中の段）
static int w_ent_match(const uint8_t *e, uint32_t lba, uint32_t off, const uint8_t *sec) {
    const uint8_t attr = e[11];
    const uint32_t c = ent_clus(e);
    if (w_level + 1u != w_levels || w_op == OP_LIST) {      // 途中の段（一覧なら最後の段も）: フォルダへ降りる
        if (!(attr & 0x10) || c < 2u) w_fail("a name on the way is not a directory");
        else w_descend(c);
        return E_TAKEN;
    }
    if (w_op == OP_READ || w_op == OP_STREAM || w_op == OP_EXTENTS) {
        if (attr & 0x10) w_fail("that is a directory");
        else if (w_op == OP_EXTENTS) { x_res->attr = e[11]; w_extents_begin(c, rd32(e + 28)); }
        else if (w_op == OP_READ) w_read_begin(c, rd32(e + 28));
        else w_stream_begin(c, rd32(e + 28));
        return E_TAKEN;
    }
    if (w_op == OP_MKDIR) {
        if (attr & 0x10) { printf("[fatwr] %s/: the directory already exists\n", w_disp); w_end_all(true, NULL); }
        else w_fail("a file has that name");
        return E_TAKEN;
    }
    if (attr & 0x10) { w_fail("a folder has that name"); return E_TAKEN; }
    if (attr & 0x01) { w_fail("the file is read-only"); return E_TAKEN; }
    w_exists = true; w_ent_lba = lba; w_ent_off = off;
    w_old = c;
    memcpy(dirsec, sec, SEC);
    w_dir_found();
    return E_TAKEN;
}
static int w_ent_short(const uint8_t *e, uint32_t lba, uint32_t off, bool lfn_ok, const uint8_t *sec) {
    if (w_creating() && !w_cis83) alias_note(e);
    if (w_level + 1u == w_levels && (w_op == OP_DELETE || w_op == OP_RENAME || w_op == OP_ATTR)) return w_ent_modify(e, lba, off, lfn_ok);
    if (!match_level(e, lfn_ok)) return E_NEXT;
    return w_ent_match(e, lba, off, sec);
}
static int w_ent(uint32_t o) {
    const uint8_t *e = buf + o;
    const uint32_t lba = w_dlba + o / SEC, off = o % SEC;
    const bool creating = w_creating();
    if (w_after_end || e[0] == 0x00) {                      // 0x00 から先は未使用
        if (!creating) return E_STOP;
        w_after_end = true;                                 // 作るなら、末尾の空きも並びに数えるため最後まで見る
        w_lfn_reset();
        run_add(lba, off);
        return E_NEXT;
    }
    if (e[0] == 0xE5) { w_lfn_reset(); if (creating) run_add(lba, off); return E_NEXT; }
    w_cr_n = 0;                                             // 空きの並びが切れた
    if ((e[11] & 0x0F) == 0x0F) { w_lfn_add(e, lba, off); return E_NEXT; }   // 長い名前: 続く短い名前の項目のもの
    const bool lfn_ok = w_lfn_finish(e);
    if (w_listing()) { if (!(e[11] & 0x08)) w_list_add(e, lfn_ok); w_lfn_reset(); return E_NEXT; }
    const int r = (e[11] & 0x08) ? E_NEXT : w_ent_short(e, lba, off, lfn_ok, buf + (o / SEC) * SEC);  // 0x08 はボリュームラベル
    w_lfn_reset();
    return r;
}
static void w_dir_scanned(void) {
    if (w_checking) {                                       // フォルダを消す前の、空かどうかの確かめ
        if (w_check_scanned()) return;
        w_dlba += w_dn; w_dleft -= w_dn;
        if (w_dleft) w_dir_piece();
        else w_dir_next();                                  // 鎖の次（鎖の終わりなら、空だったとして消しに進む）
        return;
    }
    bool stop = false;
    for (uint32_t o = 0; o < w_dn * SEC; o += 32u) {
        const int r = w_ent(o);
        if (r == E_TAKEN) return;
        if (r == E_STOP) { stop = true; break; }
    }
    w_dlba += w_dn; w_dleft -= w_dn;
    if (!stop) {
        if (w_dleft) { w_dir_piece(); return; }
        if (w_dclus) { w_dir_next(); return; }              // 鎖の次のクラスタ（固定の領域なら、ここで終わり）
    }
    w_dir_last = w_dclus;
    w_dir_end();
}

// 属性・日時を変える（OP_ATTR）: フォルダ・ボリュームラベルの印は残し、変えられる印だけを入れ替える。日時は決めたものだけ
USBFAT_COLD static void attr_fill(unsigned k, uint8_t *e) {
    (void)k;
    if (w_newattr != USBFAT_ATTR_KEEP) e[11] = (uint8_t)((e[11] & ~USBFAT_ATTR_CHANGE) | (w_newattr & USBFAT_ATTR_CHANGE));
    if (w_set_c) { e[13] = w_set_c10; e[14] = (uint8_t)w_set_c; e[15] = (uint8_t)(w_set_c >> 8); e[16] = (uint8_t)(w_set_c >> 16); e[17] = (uint8_t)(w_set_c >> 24); }
    if (w_set_a) { e[18] = (uint8_t)(w_set_a >> 16); e[19] = (uint8_t)(w_set_a >> 24); }   // 開いた日は日付だけ
    if (w_set_m) { e[22] = (uint8_t)w_set_m; e[23] = (uint8_t)(w_set_m >> 8); e[24] = (uint8_t)(w_set_m >> 16); e[25] = (uint8_t)(w_set_m >> 24); }
    if (w_set_size_on) { e[28] = (uint8_t)w_set_size_v; e[29] = (uint8_t)(w_set_size_v >> 8); e[30] = (uint8_t)(w_set_size_v >> 16); e[31] = (uint8_t)(w_set_size_v >> 24); }
}
USBFAT_COLD static void w_attr_done(void) {
    const unsigned na = w_newattr == USBFAT_ATTR_KEEP ? w_tattr : (unsigned)((w_tattr & ~USBFAT_ATTR_CHANGE) | (w_newattr & USBFAT_ATTR_CHANGE));
    printf("[fatwr] %s: attributes %02x -> %02x%s\n", w_disp, w_tattr, na, (w_set_m || w_set_c || w_set_a) ? ", times set" : "");
    w_end_all(true, NULL);
}

// ディレクトリを最後まで見た（または途中で決まった）: 結果で次を決める
static void w_dir_end(void) {
    if (w_op == OP_LIST) {
        if (w_level != w_levels) { w_fail("a directory on the way does not exist"); return; }
        if (!usbfat_quiet) printf("[fatrd] %s/: %u entries%s\n", w_disp, w_lout->n, w_lout->truncated ? " (truncated)" : "");
        w_end_all(true, NULL);
        return;
    }
    if (w_level + 1u != w_levels) { w_fail("a directory on the way does not exist"); return; }
    if (w_op == OP_READ || w_op == OP_STREAM || w_op == OP_EXTENTS) { w_fail("no such file"); return; }
    if (w_op == OP_DELETE) {
        if (!w_tfound) { w_fail("no such file or directory"); return; }
        if (w_tattr & 0x01) { w_fail("the file is read-only"); return; }
        if (w_keep_chain && (w_tattr & 0x10)) { w_fail("not a file"); return; }
        if (w_tattr & 0x10) {                               // フォルダ: 中が空かを確かめてから
            if (w_tclus < 2u) { w_fail("a bad directory entry"); return; }
            w_checking = true;
            w_dclus = w_tclus; w_dlba = clus_lba(w_tclus); w_dleft = vol.spc;
            w_dir_piece();
            return;
        }
        w_mod_start();
        return;
    }
    if (w_op == OP_ATTR) {
        if (!w_tfound) { w_fail("no such file or directory"); return; }
        if (w_set_size_on && (w_tattr & 0x10)) { w_fail("not a file"); return; }
        if (w_set_size_on && (w_tattr & 0x01)) { w_fail("the file is read-only"); return; }
        px_start(&nw->mod_lba[w_mod_n - 1u], &nw->mod_off[w_mod_n - 1u], 1, attr_fill, w_attr_done);   // 短い名前の項目だけ
        return;
    }
    if (w_op == OP_RENAME) {
        if (!w_tfound) { w_fail("no such file or directory"); return; }
        if (w_tattr & 0x01) { w_fail("the file is read-only"); return; }
        if (w_conflict) { w_fail("the new name already exists"); return; }
    }
    if (!alias_pick()) { w_fail("too many files with the same short name"); return; }
    w_dir_found();
}
static void w_dir_piece(void) {
    w_dn = w_dleft < CHUNK / SEC ? w_dleft : CHUNK / SEC;
    w_read(w_dlba, w_dn, buf, w_dir_scanned);
}
// 空き項目の並びが足りないとき: 鎖のディレクトリを1クラスタ伸ばし、末尾の空き（あれば）から足したクラスタへ並べる
// （末尾の 0x00 の項目の後ろに並べると、読む側はそこで止まって見えない。末尾の空きから続けて並べれば、そうならない）
USBFAT_COLD static bool w_run_ext(void) {
    if (!w_dclus) { w_fail("the root directory is full"); return false; }   // FAT12 / FAT16 のルートは伸ばせない
    const unsigned t = w_cr_n, more = w_cents - t;           // 末尾の空き、足したクラスタに置く数
    if (more > vol.spc * (SEC / 32u)) { w_fail("the name is too long for one cluster"); return false; }
    memcpy(nw->run_lba, nw->cr_lba, t * sizeof nw->run_lba[0]);
    memcpy(nw->run_off, nw->cr_off, t * sizeof nw->run_off[0]);
    for (unsigned k = 0; k < more; k++) { nw->run_lba[t + k] = RUN_NEW | k; nw->run_off[t + k] = 0; }
    w_run_n = w_cents;
    w_dir_ext = true;
    return true;
}
USBFAT_COLD static void w_dir_found(void) {
    if (!w_exists && !w_have_run && !w_run_ext()) return;
    w_alloc = w_need + (w_dir_ext ? 1u : 0u);
    if (w_op == OP_MKDIR)
        printf("[fatwr] %s/: creating the directory%s\n", w_disp, w_dir_ext ? " (+1 to grow the parent directory)" : "");
    else if (w_op == OP_RENAME)
        printf("[fatwr] %s: renaming to %s%s\n", w_disp, nw->newname, w_dir_ext ? " (+1 to grow the directory)" : "");
    else
        printf("[fatwr] %s: %s, %lu bytes -> %lu clusters of %lu bytes%s\n", w_disp, w_exists ? "replacing" : "creating",
               (unsigned long)w_size, (unsigned long)w_need, (unsigned long)(vol.spc * SEC),
               w_dir_ext ? " (+1 to grow the directory)" : "");
    w_after_info = w_scan_begin;
    if (vol.fsinfo) w_read_role(vol.fsinfo, 1, infosec, RD_INFO, w_info_read);
    else { w_info_ok = false; w_scan_begin(); }
}

// 読む: 見つけたファイルを鎖の読み出しで読み込む（usbfat.c の load_* を使う）
USBFAT_COLD static void w_read_begin(uint32_t clus, uint32_t size) {
    write_mode = false; load_mode = true;                   // ここからは読み込み（外れたときは load_done が呼ばれる）
    load_alloc = w_ralloc; load_done = w_rdone;
    file_size = size;
    unsigned n = nw->comp_len[w_levels - 1u];               // 名前は最後の段（UTF-8。入りきらなければ文字の境目で切る）
    if (n > sizeof file_name - 1u) {
        n = sizeof file_name - 1u;
        while (n && ((uint8_t)nw->path[nw->comp_off[w_levels - 1u] + n] & 0xC0u) == 0x80u) n--;
    }
    memcpy(file_name, nw->path + nw->comp_off[w_levels - 1u], n);
    file_name[n] = 0;
    printf("[fatrd] loading %s (%lu bytes)\n", w_disp, (unsigned long)size);
    load_dst = load_alloc(size ? size : 1u);
    if (!load_dst) { printf("[fatrd] no room for %lu bytes\n", (unsigned long)size); finish(); load_done(false, NULL, 0, ""); return; }
    load_off = 0;
    fatc_lba = UINT32_MAX;
    t0 = time_us_32();
    if (!size || is_end(clus)) { load_end(true); return; }
    chain_start(clus, size, load_data, load_end);
}

// ---- 空き容量（2026-10-18、ファイラーのコピー・移動の前の確かめ）----
// FAT32 で FSInfo の空きの数が正しそうなら（印が合い、クラスタ数以下）それを使う。そうでなければ FAT を CHUNK ずつ読んで 0 の項目を数える
// （FAT12 は FAT が小さいので丸ごと 1 回で読む。項目がセクタの境をまたぐため）。USB の完了の中で進むので SRAM
static uint32_t f_free, f_sec;          // 数えた空きクラスタ・次に読む FAT のセクタ
static uint64_t f_result;               // 終わったときの空きバイト数（usbfat_free_result）
static uint64_t f_total;                // 終わったときの総バイト数（usbfat_total_result）
static uint8_t f_fat_bits;              // 12 / 16 / 32（usbfat_fat_bits）
static void f_count(uint32_t sec0, uint32_t n) {            // buf に読んだ FAT の sec0 から n セクタを数える
    const uint32_t first = 2u, last = vol.clusters + 2u;    // 数えるクラスタ [2, clusters + 2)
    if (vol.fat == 12) {
        for (uint32_t c = first; c < last; c++) {
            const uint32_t b = c + c / 2u;
            if (b + 1u >= n * SEC) break;
            if (fat_get(buf + b, c) == 0) f_free++;
        }
        return;
    }
    const uint32_t per = SEC / (vol.fat == 32 ? 4u : 2u);
    uint32_t c = sec0 * per, end = (sec0 + n) * per;
    if (c < first) c = first;
    if (end > last) end = last;
    for (; c < end; c++) {
        const uint8_t *p = buf + (c - sec0 * per) * (vol.fat == 32 ? 4u : 2u);
        if ((vol.fat == 32 ? (rd32(p) & 0x0FFFFFFFu) : rd16(p)) == 0) f_free++;
    }
}
static void f_end(void) {
    f_result = (uint64_t)f_free * vol.spc * SEC;
    f_total = (uint64_t)vol.clusters * vol.spc * SEC;
    f_fat_bits = (uint8_t)vol.fat;
    w_end_all(true, NULL);
}
static void f_scan_next(void);
static void f_scan_done(void) {
    const uint32_t n = vol.fat == 12 ? vol.fatsz : (vol.fatsz - f_sec < CHUNK / SEC ? vol.fatsz - f_sec : CHUNK / SEC);
    f_count(f_sec, n);
    f_sec += n;
    f_scan_next();
}
static void f_scan_next(void) {
    const uint32_t per_entry_end = vol.fat == 12 ? vol.fatsz : (uint32_t)(((uint64_t)(vol.clusters + 2u) * (vol.fat == 32 ? 4u : 2u) + SEC - 1u) / SEC);
    if (f_sec >= per_entry_end || f_sec >= vol.fatsz) { f_end(); return; }
    const uint32_t n = vol.fat == 12 ? vol.fatsz : (vol.fatsz - f_sec < CHUNK / SEC ? vol.fatsz - f_sec : CHUNK / SEC);
    if (vol.fat == 12 && n * SEC > CHUNK) { w_fail("the FAT12 table is too large"); return; }
    w_read(vol.fat_lba + f_sec, n, buf, f_scan_done);
}
static void f_info_read(void) {
    const uint32_t cnt = rd32(infosec + 488);
    if (rd32(infosec) == 0x41615252u && rd32(infosec + 484) == 0x61417272u && cnt <= vol.clusters) { f_free = cnt; f_end(); return; }
    f_free = 0; f_sec = 0; f_scan_next();                   // 印が合わない・数が「分からない」（0xFFFFFFFF）: 数える
}
static void f_begin(void) {
    f_free = 0; f_sec = 0;
    if (vol.fat == 32 && vol.fsinfo) w_read_role(vol.fsinfo, 1, infosec, RD_INFO, f_info_read);
    else f_scan_next();
}

static void write_begin(void) {   // SRAM（一覧・ストリームでも vbr_done から呼ばれる）
    if (w_op == OP_FREE) { w_parse_pending = false; f_begin(); return; }
    if (w_op == OP_LINK) { w_parse_pending = false; lk_begin(); return; }
    if (w_parse_pending) {                                   // S: の読み出し: パスをここ（アプリ時間）で用意する
        lfn_u = nw->lfn;
        nw->path[0] = 0;
        if (w_op == OP_LIST && (!w_in_path[0] || ((w_in_path[0] == '/' || w_in_path[0] == '\\') && !w_in_path[1]))) {
            w_levels = 0;                                    // ルートの一覧
        } else {
            if (!parse_path(w_in_path)) { w_fail("not a valid path"); return; }
            const char *cn = nw->path + nw->comp_off[w_levels - 1u];
            unsigned cl = nw->comp_len[w_levels - 1u];
            if (w_in_newname) {
                cl = (unsigned)strlen(w_in_newname);
                if (!cl || cl > NAME_MAX_BYTES || strchr(w_in_newname, '/') || strchr(w_in_newname, '\\') || !name_ok(w_in_newname, cl)) {
                    w_fail("not a valid name"); return;
                }
                memcpy(nw->newname, w_in_newname, cl + 1u);
                cn = nw->newname;
            }
            if (!cname_setup(cn, cl)) { w_fail("the name is too long"); return; }
        }
        w_parse_pending = false;
    }
    // FAT12（フロッピー）・FAT16・FAT32。FAT12 / FAT16 のルートは固定の領域、FAT32 のルートとサブディレクトリはクラスタの鎖
    const uint32_t clus_bytes = (uint32_t)vol.spc * SEC;
    w_need = w_op == OP_MKDIR ? 1u : w_op == OP_WRITE ? (w_size + clus_bytes - 1u) / clus_bytes : 0u;
    w_alloc = 0;
    w_tfound = w_conflict = w_checking = false; w_mod_n = 0; w_tattr = 0; w_tclus = 0;
    if (w_op == OP_WRITE || w_op == OP_MKDIR || w_op == OP_RENAME) {   // 名前の変更も、ディレクトリを伸ばすなら1つ使う
        w_list = app_alloc((w_need + 1u) * sizeof(uint32_t), 4, "fat write clusters");
        w_list_psram = false;
        if (!w_list) {                                      // 大きいファイル（28MB で約 28KB）: PSRAM に（2026-10-24。USB の受け口が読むので、FB を出しているとき少し乱れうる）
            w_list = app_alloc_psram((w_need + 1u) * sizeof(uint32_t), 4, "fat write clusters");
            w_list_psram = w_list != NULL;
        }
        if (!w_list) { w_fail("no room for the cluster list"); return; }
    }
    w_t0 = time_us_32();
    w_exists = w_dir_ext = w_info_ok = false;
    w_old = 0; w_freed = 0;
    memset(w_alias, ' ', 11);
    fw_sec = UINT32_MAX; fw_dirty = false;
    if (vol.fat == 32) { w_dclus = vol.root_clus; w_dlba = clus_lba(w_dclus); w_dleft = vol.spc; }
    else { w_dclus = 0; w_dlba = vol.root_lba; w_dleft = vol.root_secs; }
    w_dir_last = w_dclus;
    w_level = 0; w_parent = 0;
    w_dir_reset();
    w_dir_piece();
}

// パス（UTF-8）を段に分ける（区切りは / か \。先頭の区切りは無視）。空の段・使えない名前・段が多すぎれば false
USBFAT_COLD static bool parse_path(const char *path) {
    while (*path == '/' || *path == '\\') path++;
    const size_t len = strlen(path);
    if (!len || len > NAME_MAX_BYTES) return false;
    memcpy(nw->path, path, len + 1u);
    w_levels = 0;
    unsigned st = 0;
    for (unsigned i = 0; i <= len; i++) {
        const char c = nw->path[i];
        if (c != '/' && c != '\\' && c != 0) continue;
        const unsigned n = i - st;
        if (!n || w_levels >= PATH_LEVELS || !name_ok(nw->path + st, n)) return false;
        nw->comp_off[w_levels] = (uint8_t)st; nw->comp_len[w_levels] = (uint8_t)n;
        nw->comp_83[w_levels] = to83(nw->path + st, n, w_path[w_levels]);
        w_levels++;
        st = i + 1u;
    }
    return true;
}

USBFAT_COLD static void w_drop_names(void) { namework_free(); }
const char *usbfat_refused;             // 始めなかった訳（読んだら下ろす。いまはシステムのフォルダだけ、2026-10-24）
// 【2026-11-07】口（usbfat_list など）は begin_op より前に w_done・w_lout・w_data などの共有の変数を書くので、塞がっていれば
// その前に断る（各口の頭）。以前は、一覧の最中に別の頼み（S: の空きの数え・自動起動の設定の読みなど）が来ると、断られる一方で
// 走っている一覧の終わりの知らせの先が上書きされ、ファイラーが「読み込み中」のまま止まった。流し書きは出し元（w_pull）まで消えた
USBFAT_COLD static bool begin_op(uint8_t op, const char *path, const char *newname) {
    if (busy) { printf("[fatwr] busy\n"); return false; }
    // システムのドライブ S: の SystemSettings・SystemFiles・SystemLogs は消せない・名前を変えられない（2026-10-24、ユーザー指示）
    if ((op == OP_DELETE || op == OP_RENAME) && !use_floppy && msc_sel == USBFAT_SYS && sysdisk_protected(path)) {
        usbfat_refused = "a system folder cannot be deleted or renamed";
        printf("[fatwr] %s: refused -- %s\n", path, usbfat_refused);
        return false;
    }
    w_stamp = fs_now_utc();                                 // 書く日時（完了の受け口から時計を読まない）
    op_read_only = op == OP_READ || op == OP_STREAM || op == OP_LIST || op == OP_FREE || op == OP_EXTENTS;
    const bool sys_drive = !use_floppy && msc_sel == USBFAT_SYS;
    const bool sys_read = sys_drive && op_read_only;
    namework = NULL;                                        // S: はアプリ時間だけ: 書き込みの名前の作業領域も PSRAM に置ける（2026-11-03）
    namework_psram = false;
    if (sys_drive) { namework = app_alloc_psram(sizeof(nw_t), 4, "fat names"); namework_psram = namework != NULL; }
    if (!namework) namework = namework_take(sizeof(nw_t), "fat names");   // 起動時に取っておいた SRAM（2026-11-13）
    if (!namework && app_sram_reclaim())                                 // ファイラーの一覧・下書きを返してもらって再試行（2026-11-09）
        namework = app_alloc(sizeof(nw_t), 4, "fat names");
    if (!namework) { printf("[fatwr] no room for the name work area\n"); return false; }
    w_op = op; w_list = NULL;
    write_mode = true; load_mode = false;
    if (sys_read) {                                         // パスの用意はアプリ時間（write_begin）に回す
        if (!path || strlen(path) > NAME_MAX_BYTES) { w_drop_names(); return false; }
        snprintf(w_in_path_buf, sizeof w_in_path_buf, "%s", path);
        w_in_path = w_in_path_buf;
        w_in_newname = NULL;
        if (newname) {
            if (strlen(newname) > NAME_MAX_BYTES) { w_drop_names(); return false; }
            snprintf(w_in_newname_buf, sizeof w_in_newname_buf, "%s", newname);
            w_in_newname = w_in_newname_buf;
        }
        w_parse_pending = true;
        if (!start()) { write_mode = false; w_drop_names(); return false; }
        return true;
    }
    w_parse_pending = false;
    lfn_u = nw->lfn;
    if ((op == OP_LIST && (!path[0] || ((path[0] == '/' || path[0] == '\\') && !path[1]))) || op == OP_FREE || op == OP_LINK) {   // ルートの一覧・空き容量・鎖つなぎ
        w_levels = 0; nw->path[0] = 0;
        if (!start()) { write_mode = false; w_drop_names(); return false; }
        return true;
    }
    if (!parse_path(path)) { printf("[fatwr] \"%s\" is not a valid path\n", path); w_drop_names(); return false; }
    const char *cn = nw->path + nw->comp_off[w_levels - 1u];
    unsigned cl = nw->comp_len[w_levels - 1u];
    if (newname) {                                          // 名前の変更: 新しい名前は区切りを含まない1つの名前
        cl = (unsigned)strlen(newname);
        if (!cl || cl > NAME_MAX_BYTES || strchr(newname, '/') || strchr(newname, '\\') || !name_ok(newname, cl)) {
            printf("[fatwr] \"%s\" is not a valid name\n", newname); w_drop_names(); return false;
        }
        memcpy(nw->newname, newname, cl + 1u);
        cn = nw->newname;
    }
    if (!cname_setup(cn, cl)) { printf("[fatwr] the name is too long\n"); w_drop_names(); return false; }
    if (!start()) { write_mode = false; w_drop_names(); return false; }
    return true;
}

// 機器が外れた（usbfat_device_gone から）: クラスタの一覧と作業領域を返し、呼び出し元へ知らせる
static void w_gone(void) { w_end_all(false, "the drive went away"); }

USBFAT_COLD bool usbfat_write_file(const char *path, const uint8_t *data, uint32_t size, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_data = data; w_size = size; w_done = done; w_rdone = NULL; w_pull = NULL;
    return begin_op(OP_WRITE, path, NULL);
}

USBFAT_COLD bool usbfat_write_stream(const char *path, uint32_t size, uint32_t (*pull)(uint8_t *dst, uint32_t max), usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    if (size && !pull) return false;
    w_data = NULL; w_size = size; w_done = done; w_rdone = NULL; w_pull = pull; w_fill = 0; w_wait = false; w_cancel = false;
    if (begin_op(OP_WRITE, path, NULL)) return true;
    w_pull = NULL;
    return false;
}

static bool side_on;                    // 同じ機器・別の機器の直読みの最中（書き手を進めない）
static void w_poll(void) { if (side_on) return; if (w_wait && write_mode) { w_wait = false; w_data_step(); } }

USBFAT_COLD void usbfat_write_cancel(void) {
    if (!write_mode || w_op != OP_WRITE || !w_pull) return;
    if (w_wait) { w_wait = false; w_fail("cancelled"); }    // 出し元を待っている: すぐ終える
    else w_cancel = true;                                   // 読み書きの途中: 次のデータの段で終える
}

USBFAT_COLD bool usbfat_mkdir(const char *path, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    if (usbfat_dir_too_deep(path)) { printf("[fatwr] the folder is nested too deep\n"); return false; }
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL;
    return begin_op(OP_MKDIR, path, NULL);
}

USBFAT_COLD bool usbfat_load_name(const char *path, uint8_t *(*alloc)(uint32_t size), usbfat_load_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_ralloc = alloc; w_rdone = done; w_done = NULL;
    return begin_op(OP_READ, path, NULL);
}

USBFAT_COLD bool usbfat_delete(const char *path, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL; w_keep_chain = false;
    return begin_op(OP_DELETE, path, NULL);
}
USBFAT_COLD bool usbfat_unlink(const char *path, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL; w_keep_chain = true;
    if (begin_op(OP_DELETE, path, NULL)) return true;
    w_keep_chain = false;
    return false;
}
USBFAT_COLD bool usbfat_fat_link(const uint32_t *from, const uint32_t *to, unsigned n, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }
    if (!n || !from || !to) return false;
    lk_from = from; lk_to = to; lk_n = n;
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL;
    return begin_op(OP_LINK, "", NULL);
}

USBFAT_COLD bool usbfat_list(const char *path, usbfat_list_t *out, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    out->n = 0; out->pool_used = 0; out->truncated = false;
    w_lout = out; w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL;
    return begin_op(OP_LIST, path, NULL);
}

USBFAT_COLD bool usbfat_stream(const char *path, const usbfat_stream_t *st) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_sfn = *st; w_done = NULL; w_rdone = NULL;
    return begin_op(OP_STREAM, path, NULL);
}

USBFAT_COLD bool usbfat_set_meta(const char *path, uint8_t attr, uint32_t mtime, uint32_t ctime, uint32_t atime, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL; w_newattr = attr;
    w_set_m = mtime ? fs_dos_from_utc(mtime) : 0u;
    w_set_c = ctime ? fs_dos_from_utc(ctime) : 0u; w_set_c10 = (uint8_t)((ctime % 2u) * 100u);
    w_set_a = atime ? fs_dos_from_utc(atime) : 0u;
    w_set_size_on = false;
    return begin_op(OP_ATTR, path, NULL);
}
USBFAT_COLD bool usbfat_set_size(const char *path, uint32_t size, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL; w_newattr = USBFAT_ATTR_KEEP;
    w_set_m = w_set_c = w_set_a = 0; w_set_c10 = 0;
    w_set_size_on = true; w_set_size_v = size;
    if (begin_op(OP_ATTR, path, NULL)) return true;
    w_set_size_on = false;
    return false;
}

USBFAT_COLD bool usbfat_set_attr(const char *path, uint8_t attr, usbfat_write_done_fn done) { return usbfat_set_meta(path, attr, 0, 0, 0, done); }

USBFAT_COLD bool usbfat_rename(const char *path, const char *newname, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL;
    return begin_op(OP_RENAME, path, newname);
}

// 空き容量を数える（2026-10-18）。終わったら done、バイト数は usbfat_free_result
USBFAT_COLD bool usbfat_free(usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL; f_result = 0; f_total = 0; f_fat_bits = 0;
    return begin_op(OP_FREE, "", NULL);
}
uint64_t usbfat_free_result(void) { return f_result; }
uint64_t usbfat_total_result(void) { return f_total; }
uint8_t usbfat_fat_bits(void) { return f_fat_bits; }

// 置き場の一覧（2026-10-24）
USBFAT_COLD bool usbfat_extents(const char *path, usbfat_extents_t *res, usbfat_extent_t *ext, unsigned max, usbfat_write_done_fn done) {
    if (busy) { printf("[fatwr] busy\n"); return false; }   // 共有の受け口（w_done など）を書き換える前に（2026-11-07）
    x_res = res; x_out = ext; x_max = max; res->n = 0; res->size = 0; res->attr = 0; res->first_clus = res->last_clus = res->clus_bytes = 0;
    w_data = NULL; w_size = 0; w_done = done; w_rdone = NULL;
    return begin_op(OP_EXTENTS, path, NULL);
}

// 流し書きが出し元を待っている間に、同じ機器からセクタをそのまま読む（2026-10-24、ファイルの分割と結合。src/filer/fsplit.c）。
// 流し書きの引き取り（pull）の中から呼ぶ: そのときは機器へのコマンドが出ていない。読み終えるまで pull は 0（まだ無い）を返すこと
static usbfat_write_done_fn side_done;
static uint8_t side_save_daddr, side_save_lun, side_save_msc;
static bool side_save_floppy;
static uint32_t side_save_part;
static bool side_cb(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    (void)daddr;
    const bool ok = d->csw->status == 0;
    use_floppy = side_save_floppy; msc_sel = side_save_msc; part_override = side_save_part;
    vol.daddr = side_save_daddr; vol.lun = side_save_lun;
    side_on = false;
    const usbfat_write_done_fn f = side_done;
    side_done = NULL;
    if (f) f(ok, ok ? NULL : "read error");
    return true;
}
bool usbfat_stream_side_read_from(bool floppy, unsigned idx, uint32_t part_lba, uint32_t lba, uint32_t n,
                                 uint8_t *dst, usbfat_write_done_fn done) {
    if (!busy || !write_mode || !w_pull || io_on || side_on || side_done || !n) return false;
    uint8_t daddr = 0, lun = 0;
    if (floppy) { if (!usbufi_block_ready(&daddr)) return false; }
    else if (idx == USBFAT_SYS) { if (!sysdisk_ready()) return false; }
    else {
        const usbmsc_t *d = NULL;
        if (idx < USBMSC_MAX) { d = usbmsc_get(idx); if (d && !d->connected) d = NULL; }
        else for (unsigned i = 0; i < USBMSC_MAX; i++) { d = usbmsc_get(i); if (d && d->connected) break; d = NULL; }
        if (!d || !usbmsc_secs512(d)) return false;
        daddr = d->daddr; lun = d->lun;
    }
    side_save_floppy = use_floppy; side_save_msc = msc_sel; side_save_part = part_override;
    side_save_daddr = vol.daddr; side_save_lun = vol.lun;
    side_done = done; side_on = true;
    use_floppy = floppy; msc_sel = (uint8_t)idx; part_override = part_lba;
    vol.daddr = daddr; vol.lun = lun;
    if (!dev_io(false, lba, n, dst, side_cb)) {
        use_floppy = side_save_floppy; msc_sel = side_save_msc; part_override = side_save_part;
        vol.daddr = side_save_daddr; vol.lun = side_save_lun;
        side_on = false; side_done = NULL;
        return false;
    }
    return true;
}
bool usbfat_stream_side_read(uint32_t lba, uint32_t n, uint8_t *dst, usbfat_write_done_fn done) {
    return usbfat_stream_side_read_from(use_floppy, msc_sel, part_override, lba, n, dst, done);
}

