// どの形でも（2026-11-17）: 名前と頭のバイトで形を決めて、項目を順に知らせる・書庫を作る
#include <string.h>
#include "arc_int.h"

typedef struct {
    arc_ra_t ra;
    uint64_t pos;
} seq_t;
static long seq_read(void *u, void *dst, size_t n) {
    seq_t *s = (seq_t *)u;
    if (((uint64_t)n > (s->ra.size - s->pos)))
        n = (size_t)(s->ra.size - s->pos);
    if ((!n))
        return 0;
    if (s->ra.pread(s->ra.u, s->pos, dst, n))
        return -1;
    s->pos += n;
    return (long)n;
}
static void base_name(
    const char *name, char *out,
    size_t
        cap) { // フォルダを落とし、圧縮の拡張子を 1 つ落とす（.tgz は .tar に）
    const char *b = name;
    for (const char *p = name; (*p); (p++))
        if (((((*p) == '/') || ((*p) == '\\')) || ((*p) == ':')))
            b = ((p + 1));
    size_t n = strlen(b);
    if ((n >= cap))
        n = ((cap - 1));
    memcpy(out, b, n);
    out[n] = 0;
    char *dot = strrchr(out, '.');
    if (((!dot) || (dot == out))) {
        if (((n + 4) < cap))
            strcat(out, ".out");
        return;
    }
    const char *x = ((dot + 1));
    char lx[8] = {0};
    for (unsigned i = 0; ((i < 7) && x[i]); (i++))
        lx[i] = (char)(((x[i] >= 'A') && (x[i] <= 'Z')) ? (x[i] + 32) : x[i]);
    if ((((((!strcmp(lx, "tgz")) || (!strcmp(lx, "tbz"))) ||
           (!strcmp(lx, "tbz2"))) ||
          (!strcmp(lx, "txz"))) ||
         (!strcmp(lx, "tlz"))))
        strcpy(dot, ".tar");
    else
        *dot = 0;
}
static int walk_stream(const arc_env_t *env, int kind, bool tar,
                       const char *name, arc_in_t in, arc_tar_entry_fn on_entry,
                       arc_tar_end_fn on_end, void *u);
int arc_walk(const arc_env_t *env, arc_ra_t ra, const char *name,
             arc_tar_entry_fn on_entry, arc_tar_end_fn on_end, void *u) {
    uint8_t head[512];
    const size_t hn =
        (((ra.size < sizeof head) ? (size_t)ra.size : sizeof head));
    if ((hn && ra.pread(ra.u, 0, head, hn)))
        return ARC_EIO;
    bool tar = false;
    int kind = arc_detect_name(name, (&tar));
    const int magic = arc_detect(head, hn);
    if (((magic == ARC_KIND_ZIP) || (magic == ARC_KIND_7Z)))
        kind = magic, tar = false; // 中身の印を先に
    else if (((((magic >= 0) && (magic != ARC_LZMA)) && (magic != ARC_ZLIB)) &&
              (kind != magic))) {
        if ((magic == ARC_KIND_TAR))
            kind = ARC_KIND_TAR, tar = false;
        else {
            kind = magic;
        } // 拡張子と違う圧縮: 中身に合わせる（tar かどうかは名前のまま）
    }
    if ((kind < 0))
        return ARC_EUNSUP;
    int r;
    if ((kind == ARC_KIND_ZIP)) {
        arc_zip_t *z;
        if ((r = arc_zip_open((&z), env, ra)))
            return r;
        r = arc_zip_extract_all(z, on_entry, on_end, u);
        arc_zip_close(z);
        return r;
    }
    if ((kind == ARC_KIND_7Z)) {
        arc_7z_t *z;
        if ((r = arc_7z_open((&z), env, ra)))
            return r;
        r = arc_7z_extract_all(z, on_entry, on_end, u);
        arc_7z_close(z);
        return r;
    }
    seq_t sq = {ra, 0};
    arc_in_t in = {seq_read, (&sq)};
    struct arc_xz_plan *xp =
        (((kind == ARC_XZ) ? arc_xz_plan_new(env, ra)
                           : NULL)); // 辞書をブロックの大きさまで縮める
    if (xp) {
        in.read = arc_xz_plan_read;
        in.u = xp;
    }
    r = walk_stream(env, kind, tar, name, in, on_entry, on_end, u);
    arc_xz_plan_free(xp);
    return r;
}
static int walk_stream(const arc_env_t *env, int kind, bool tar,
                       const char *name, arc_in_t in, arc_tar_entry_fn on_entry,
                       arc_tar_end_fn on_end, void *u) {
    int r;
    if (((kind == ARC_KIND_TAR) || tar)) {
        arc_tar_reader_t *t = arc_tar_reader_new(env, on_entry, on_end, u);
        if ((!t))
            return ARC_ENOMEM;
        r = arc_decompress(
            ((kind == ARC_KIND_TAR) ? ARC_STORE : (arc_fmt_t)kind), env, in,
            arc_tar_reader_out(t));
        if ((r == ARC_EIO)) {
            const int te = arc_tar_reader_finish(t);
            if ((te < 0))
                r = te;
        } // 読み解きか受け手が止めた理由を返す
        if ((!r))
            r = arc_tar_reader_finish(t);
        arc_tar_reader_free(t);
        return r;
    }
    // 1 つだけの圧縮
    arc_entry_t e;
    memset((&e), 0, sizeof e);
    base_name(name, e.name, sizeof e.name);
    arc_out_t o = {NULL, NULL};
    if (((r = on_entry(u, (&e), (&o))) < 0))
        return r;
    if ((!o.write))
        return ARC_OK;
    if ((r = arc_decompress((arc_fmt_t)kind, env, in, o)))
        return r;
    return ((on_end ? ((on_end(u, (&e)) < 0) ? ARC_ECANCEL : ARC_OK) : ARC_OK));
}

bool arc_create_needs_two_pass(int kind) {
    return (((kind == ARC_KIND_ZIP) || (kind == ARC_KIND_7Z)));
}
void arc_memo_free(arc_memo_t *m) {
    if (((m && m->env) && m->rec))
        arc_free(m->env, m->rec);
    if (m) {
        m->rec = NULL;
        m->rec_n = 0;
    }
}
int arc_create(const arc_env_t *env, int kind, arc_fmt_t method, int level,
               arc_out_t out, arc_patch_fn patch, arc_tar_next_fn next, void *u,
               arc_memo_t *memo) {
    int r;
    if ((kind == ARC_KIND_TAR)) {
        arc_tar_writer_t *t = arc_tar_writer_new(env, next, u);
        if ((!t))
            return ARC_ENOMEM;
        r = arc_compress(method, level, env, arc_tar_writer_in(t), out);
        if (arc_tar_writer_error(t))
            r = arc_tar_writer_error(t);
        arc_tar_writer_free(t);
        return r;
    }
    const int pass = ((memo ? memo->pass : 0));
    if (((pass == 0) && (!patch)))
        return ARC_EINVAL;
    if (((pass == 2) && (!memo)))
        return ARC_EINVAL;
    if ((kind == ARC_KIND_7Z)) {
        uint8_t st[32];
        // cppcheck-suppress nullPointerRedundantCheck ; pass == 2 は上の !memo の検査を通っている
        uint8_t *memo7 = ((pass == 2) ? memo->start7z : NULL);
        r = arc_7z_write(env, out, ((pass == 0) ? patch : NULL), level, next, u,
                         memo7, st);
        if ((((!r) && (pass != 2)) && memo)) {
            memcpy(memo->start7z, st, 32);
            memo->env = env;
        }
        return r;
    }
    if ((kind != ARC_KIND_ZIP))
        return ARC_EINVAL;
    arc_zip_writer_t *w;
    if ((r = arc_zip_writer_new((&w), env, out, ((pass == 0) ? patch : NULL),
                                ((pass == 2) ? memo->rec : NULL),
                                ((pass == 2) ? memo->rec_n : 0)))) {
        arc_zip_writer_free(w);
        return r;
    }
    for (;;) {
        arc_entry_t e;
        memset((&e), 0, sizeof e);
        arc_in_t d = {NULL, NULL};
        const int k = next(u, (&e), (&d));
        if ((k < 0)) {
            r = k;
            break;
        }
        if ((k == 0)) {
            r = arc_zip_writer_finish(w);
            break;
        }
        // 小さいもの・縮まないもの（すでに圧縮された形）は無圧縮でもよいが、2 回とおしで同じ結果にするため方式は呼び手の決めたまま
        if ((r = arc_zip_writer_add(w, (&e), (e.is_dir ? ARC_STORE : method),
                                    level, d)))
            break;
    }
    if ((((!r) && (pass != 2)) &&
         memo)) { // 1 回目（書き直しの回も）の記録を 2 回目のために
        unsigned n;
        const arc_zip_rec_t *rec = arc_zip_writer_rec(w, (&n));
        arc_memo_free(memo);
        memo->env = env;
        memo->rec =
            (arc_zip_rec_t *)arc_alloc(env, ((n ? n : 1u) * sizeof *rec));
        if ((!memo->rec))
            r = ARC_ENOMEM;
        else {
            if (n)
                memcpy(memo->rec, rec, (n * sizeof *rec));
            memo->rec_n = n;
        }
    }
    arc_zip_writer_free(w);
    return r;
}
