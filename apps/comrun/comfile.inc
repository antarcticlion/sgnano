// comfile.inc — comrun のゲストのファイル入出力（DOS の INT 21h・CP/M の BDOS が使う）（2026-12-18）
//
// comrun.c が取り込む（ソースの並びを 7 か所で持っているので、別の .c にしない）。
// SGX の ABI には「丸ごと読む・丸ごと書く」しかないので、開いたファイルは中身を丸ごと
// メモリに持ち、閉じるとき（とプログラムの終わり）に変わっていれば丸ごと書き戻す。
// Ruby の File と同じ形（src/ruby/rbfs.c）。1 つ 1MB まで、同時に 8 つまで。
// パスはゲストの名前をそのまま渡す（相対ならプログラムのフォルダから。SGX の決まり）。

#define CF_MAX 8
#define CF_LIMIT 0x00100000u
#define CF_PATH 128u

enum { CF_OK = 0, CF_ENOENT, CF_EMFILE, CF_EIO, CF_ENOSPC, CF_EBADF, CF_EACCES };

typedef struct {
    bool used, dirty;
    char path[CF_PATH];
    uint8_t *buf;
    uint32_t len, cap, pos;
} cf_t;
static cf_t g_cf[CF_MAX];

static cf_t *cf_get(int h) {
    if (h < 0 || h >= CF_MAX || !g_cf[h].used) return NULL;
    return &g_cf[h];
}

static bool cf_reserve(cf_t *f, uint32_t want) {
    if (want <= f->cap) return true;
    if (want > CF_LIMIT) return false;
    uint32_t nc = f->cap ? f->cap : 4096u;
    while (nc < want) nc *= 2u;
    if (nc > CF_LIMIT) nc = CF_LIMIT;
    uint8_t *nb = (uint8_t *)realloc(f->buf, nc);
    if (!nb) return false;
    f->buf = nb;
    f->cap = nc;
    return true;
}

// 開く。create = 無ければ作る、trunc = 中身を捨てる。戻り: 番号（0 から）か -CF_E*
static int cf_open(const char *path, bool create, bool trunc) {
    if (!path || !path[0] || strlen(path) >= CF_PATH) return -CF_ENOENT;
    int h = -1;
    for (int i = 0; i < CF_MAX; i++)
        if (!g_cf[i].used) {
            h = i;
            break;
        }
    if (h < 0) return -CF_EMFILE;
    cf_t *f = &g_cf[h];
    memset(f, 0, sizeof *f);
    strcpy(f->path, path);
    sgx_stat_t st;
    const bool exists = A->stat && A->stat(path, &st) == 0 && !st.is_dir;
    if (!exists && !create) return -CF_ENOENT;
    if (exists && st.is_dir) return -CF_EACCES;
    if (exists && !trunc && st.size > 0u) {
        if (st.size > CF_LIMIT) return -CF_ENOSPC;
        if (!cf_reserve(f, st.size)) return -CF_ENOSPC;
        uint32_t got = 0u;
        if (!A->read_file || A->read_file(path, f->buf, st.size, &got) != 0) {
            free(f->buf);
            return -CF_EIO;
        }
        f->len = got;
    }
    f->used = true;
    // 作った・空にしたものは、何も書かなくても閉じるときにその形で残す
    f->dirty = (!exists) || trunc;
    return h;
}

static int cf_close(int h) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    int rc = CF_OK;
    if (f->dirty) {
        if (!A->write_file ||
            A->write_file(f->path, f->buf ? f->buf : (const uint8_t *)"",
                          f->len) != 0)
            rc = -CF_EIO;
    }
    free(f->buf);
    memset(f, 0, sizeof *f);
    return rc;
}

static void cf_close_all(void) {
    for (int i = 0; i < CF_MAX; i++)
        if (g_cf[i].used) (void)cf_close(i);
}

// pos から最大 n バイト読む。戻り: 読んだ数（0 = 終わり）か -CF_E*
static int32_t cf_read_at(int h, uint32_t pos, uint8_t *dst, uint32_t n) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    if (pos >= f->len) return 0;
    if (n > f->len - pos) n = f->len - pos;
    memcpy(dst, f->buf + pos, n);
    return (int32_t)n;
}

// pos へ n バイト書く（間が空けば 0 で埋める）。戻り: 書いた数か -CF_E*
static int32_t cf_write_at(int h, uint32_t pos, const uint8_t *src, uint32_t n) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    if (pos > CF_LIMIT || n > CF_LIMIT - pos) return -CF_ENOSPC;
    if (!cf_reserve(f, pos + n)) return -CF_ENOSPC;
    if (pos > f->len) memset(f->buf + f->len, 0, pos - f->len);
    memcpy(f->buf + pos, src, n);
    if (pos + n > f->len) f->len = pos + n;
    f->dirty = true;
    return (int32_t)n;
}

// 大きさを変える（DOS の「長さ 0 で書く」= その位置で切る）
static int cf_truncate(int h, uint32_t len) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    if (len > f->len) {
        if (!cf_reserve(f, len)) return -CF_ENOSPC;
        memset(f->buf + f->len, 0, len - f->len);
    }
    f->len = len;
    f->dirty = true;
    return CF_OK;
}

static int cf_remove(const char *path) {
    for (int i = 0; i < CF_MAX; i++)
        if (g_cf[i].used && strcmp(g_cf[i].path, path) == 0) return -CF_EACCES;
    if (!A->remove) return -CF_EIO;
    const int r = A->remove(path);
    if (r == 0) return CF_OK;
    return (r == SGX_ENOENT || r == -SGX_ENOENT) ? -CF_ENOENT : -CF_EACCES;
}

static int cf_rename(const char *from, const char *to) {
    if (!A->rename) return -CF_EIO;
    sgx_stat_t st;
    if (A->stat && A->stat(to, &st) == 0) return -CF_EACCES; // DOS・CP/M とも置き換えない
    const int r = A->rename(from, to);
    if (r == 0) return CF_OK;
    return (r == SGX_ENOENT || r == -SGX_ENOENT) ? -CF_ENOENT : -CF_EACCES;
}

// ---- CP/M の FCB（36 バイト）----
// 0 ドライブ（0 = いまのドライブ。ほかはそのまま無視してプログラムのフォルダ）、1〜8 名前、9〜11 拡張子
// （上位ビットは属性なので落とす）、12 EX、13 S1、14 S2、15 RC、16〜31 割り当て、32 CR、33〜35 R0〜R2。
// 開いた番号は割り当ての 16 バイト目に「印 0xC5 + 番号」で持つ（ゲストは中を見ない）
#define FCB_MAGIC 0xC5u

static void fcb_name(const uint8_t *fcb, char *out) {
    unsigned n = 0u;
    for (unsigned i = 1u; i <= 8u; i++) {
        const char c = (char)(fcb[i] & 0x7Fu);
        if (c == ' ') break;
        out[n++] = c;
    }
    if ((fcb[9] & 0x7Fu) != ' ') {
        out[n++] = '.';
        for (unsigned i = 9u; i <= 11u; i++) {
            const char c = (char)(fcb[i] & 0x7Fu);
            if (c == ' ') break;
            out[n++] = c;
        }
    }
    out[n] = '\0';
}

static int fcb_handle(const uint8_t *fcb) {
    if (fcb[16] != FCB_MAGIC) return -1;
    return cf_get(fcb[17]) ? (int)fcb[17] : -1;
}

// 順に読み書きする位置（レコード番号）。EX の下 5 ビット + S2 で 16KB 単位、CR が中の 128 バイト単位
static uint32_t fcb_seq_rec(const uint8_t *fcb) {
    return ((((uint32_t)fcb[14] << 5) | (fcb[12] & 0x1Fu)) << 7) | (fcb[32] & 0x7Fu);
}
static void fcb_set_seq_rec(uint8_t *fcb, uint32_t rec) {
    fcb[32] = (uint8_t)(rec & 0x7Fu);
    fcb[12] = (uint8_t)((rec >> 7) & 0x1Fu);
    fcb[14] = (uint8_t)((rec >> 12) & 0x3Fu);
}
static uint32_t fcb_rand_rec(const uint8_t *fcb) {
    return (uint32_t)fcb[33] | ((uint32_t)fcb[34] << 8) |
           ((uint32_t)(fcb[35] & 0x03u) << 16);
}

// BDOS の 15〜36 のうちファイルのもの。fcb はゲストのメモリの 36 バイト、dma は 128 バイト。
// 戻り: A に返す値（0 = 成功、0xFF = 見つからない/誤り、1 = 終わり など CP/M 2.2 の決まり）
static uint8_t cpm_file_call(uint8_t func, uint8_t *fcb, uint8_t *dma) {
    char name[16];
    switch (func) {
    case 15: // 開く
    case 22: { // 作る
        fcb_name(fcb, name);
        const int h = cf_open(name, func == 22u, func == 22u);
        if (h < 0) return 0xFFu;
        memset(fcb + 12, 0, 4);
        fcb[16] = FCB_MAGIC;
        fcb[17] = (uint8_t)h;
        fcb[32] = 0u;
        const cf_t *f = cf_get(h);
        const uint32_t recs = (f->len + 127u) / 128u;
        fcb[15] = (uint8_t)((recs > 128u) ? 128u : recs);
        return 0u;
    }
    case 16: { // 閉じる
        const int h = fcb_handle(fcb);
        if (h < 0) return 0u; // 開いていない FCB を閉じるのは CP/M では成功
        fcb[16] = 0u;
        return (cf_close(h) == CF_OK) ? 0u : 0xFFu;
    }
    case 19: // 消す（? の印には対応しない）
        fcb_name(fcb, name);
        return (cf_remove(name) == CF_OK) ? 0u : 0xFFu;
    case 23: { // 名前を変える（新しい名前は fcb+16）
        char to[16];
        fcb_name(fcb, name);
        fcb_name(fcb + 16, to);
        return (cf_rename(name, to) == CF_OK) ? 0u : 0xFFu;
    }
    case 20:   // 順に読む
    case 33: { // 位置を指して読む
        const int h = fcb_handle(fcb);
        if (h < 0) return 9u; // 無効な FCB
        const uint32_t rec = (func == 20u) ? fcb_seq_rec(fcb) : fcb_rand_rec(fcb);
        const int32_t got = cf_read_at(h, rec * 128u, dma, 128u);
        if (got <= 0) return 1u; // 終わり
        if (got < 128) memset(dma + got, 0x1A, 128u - (uint32_t)got);
        if (func == 20u) fcb_set_seq_rec(fcb, rec + 1u);
        else fcb_set_seq_rec(fcb, rec);
        return 0u;
    }
    case 21:   // 順に書く
    case 34:   // 位置を指して書く
    case 40: { // 位置を指して書く（0 埋め）
        const int h = fcb_handle(fcb);
        if (h < 0) return 9u;
        const uint32_t rec = (func == 21u) ? fcb_seq_rec(fcb) : fcb_rand_rec(fcb);
        if (cf_write_at(h, rec * 128u, dma, 128u) < 0) return 2u; // ディスクが満杯
        if (func == 21u) fcb_set_seq_rec(fcb, rec + 1u);
        else fcb_set_seq_rec(fcb, rec);
        return 0u;
    }
    case 35: { // 大きさ（レコード数）を R0〜R2 に
        fcb_name(fcb, name);
        sgx_stat_t st;
        uint32_t len = 0u;
        const int h = fcb_handle(fcb);
        if (h >= 0) len = cf_get(h)->len;
        else if (A->stat && A->stat(name, &st) == 0 && !st.is_dir) len = st.size;
        else return 0xFFu;
        const uint32_t recs = (len + 127u) / 128u;
        fcb[33] = (uint8_t)recs;
        fcb[34] = (uint8_t)(recs >> 8);
        fcb[35] = (uint8_t)(recs >> 16);
        return 0u;
    }
    case 36: { // 順の位置を R0〜R2 に
        const uint32_t rec = fcb_seq_rec(fcb);
        fcb[33] = (uint8_t)rec;
        fcb[34] = (uint8_t)(rec >> 8);
        fcb[35] = (uint8_t)(rec >> 16);
        return 0u;
    }
    default:
        return 0xFFu;
    }
}
