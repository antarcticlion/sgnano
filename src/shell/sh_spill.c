// `>` と `>>` の大きな出力（2026-12-19）。
//
// 行き先のファイルは、大きさを決めて作る口しか無い（あとから伸ばせない）。
// そこで出力を全部ためていたが、シェルの置き場は 2MB で、倍に伸ばすときに
// 写す先も要るので、約 1MB で「out of memory」になっていた。
// 256KB たまるごとに「行き先.~番号」のファイルへ出し、終わりに 1 本につなぐ。
// つないだものは別の名前で作ってから入れ替えるので、途中で失敗しても元の
// ファイルは残る。S: はその場へ書く口が使えないので、前と同じ（全部ためる）。
//
// パイプの受け渡しも同じで、約 1.4MB で「out of memory」になっていた。置き場の
// 空きが少なくなったら、古いほうから 256KB ずつ一時のファイルへ出し、次の段は
// 1 本ずつ読み戻す（sh_in_more）。出せなければ（CD など）前と同じ（全部ためる）。
#include "sh_int.h"
#include <stdio.h>
#include <string.h>

#define PART_BYTES (256u * 1024u)
#define COPY_BYTES (64u * 1024u) // ra_write の決まりで 512 の倍数
#define SPILL_MAX 8              // `>` とパイプの入れ子（source の中など）

typedef struct {
    char *path;      // NULL なら空き。行き先か、一時のファイルの名前の頭
    uint32_t serial; // 取った順（誤りで戻るときに、あとのものだけ片づける）
    uint32_t parts;
    int err;   // 途中のファイルが書けなかった
    bool pipe; // パイプの受け渡し（書けなければためたままにする）
} spill_t;
static spill_t spills[SPILL_MAX];
static uint32_t serials;

static void part_name(const spill_t *s, uint32_t i, char *out, size_t n) {
    snprintf(out, n, "%s.~%03lu", s->path, (unsigned long)i);
}

static void remove_parts(const spill_t *s) {
    char name[SH_PATH + 16];
    for (uint32_t i = 0; (i < s->parts); (i++)) {
        part_name(s, i, name, sizeof name);
        (void)SA->remove(name);
    }
}

static void release(spill_t *s) {
    remove_parts(s);
    sh_free(s->path);
    s->path = NULL;
}

unsigned sh_spill_mark(void) {
    return serials;
}

void sh_spill_unwind(unsigned mark) {
    for (int i = 0; (i < SPILL_MAX); (i++)) {
        if ((spills[i].path && (spills[i].serial > mark)))
            release((&spills[i]));
    }
}

static void spill_open(sbuf_t *b, const char *path, bool pipe) {
    const bool sys = (((path[0] == 'S') || (path[0] == 's')));
    // Kernel#system の画面なしのシェルの口には、その場へ書く関数が無い
    if ((sys ||
         (((!SA->create_file) || (!SA->ra_open)) || (!SA->ra_write))))
        return;
    for (unsigned i = 0; (i < SPILL_MAX); (i++)) {
        spill_t *s = (&spills[i]);
        if (s->path)
            continue;
        s->path = sh_strdup(path);
        s->serial = (++serials);
        s->parts = 0;
        s->err = 0;
        s->pipe = pipe;
        b->spill = (uint8_t)(i + 1u);
        return;
    }
}

void sh_spill_begin(sbuf_t *b, const char *abs) {
    spill_open(b, abs, false);
}

// 一時のファイルの置き場: $TMPDIR、無ければいまのフォルダ。S: には置かない
// （内蔵フラッシュを減らさない）ので、そのときは A:/
void sh_spill_begin_pipe(sbuf_t *b) {
    char path[SH_PATH + 16];
    const char *dir = sh_getvar("TMPDIR");
    if (((!dir) || (!dir[0])))
        dir = sh_getenv("TMPDIR");
    if (((!dir) || (!dir[0])))
        dir = sh_cwd();
    if (((dir[0] == 'S') || (dir[0] == 's')))
        dir = "A:/";
    const size_t n = strlen(dir);
    snprintf(path, sizeof path, "%s%s~sgpipe%lu", dir,
             ((dir[(n - 1u)] == '/') ? "" : "/"),
             (unsigned long)((serials + 1u) % 1000u));
    spill_open(b, path, true);
}

void sh_spill_drop(sbuf_t *b) {
    if (b->spill)
        release((&spills[(b->spill - 1u)]));
    b->spill = 0;
}

void sh_spill(sbuf_t *b) {
    spill_t *s = (&spills[(b->spill - 1u)]);
    // パイプは、置き場に余裕があるうちはためておく（ファイルより速い）。伸ばすときに
    // 写す先と、次の段の受け場が要るので、半分より多めに空けておく
    if ((s->pipe && (s->err || (sh_mem_free_bytes() >
                                ((sh_mem_total_bytes() / 2u) + PART_BYTES)))))
        return;
    while ((b->n >= PART_BYTES)) {
        if ((!s->err)) {
            char name[SH_PATH + 16];
            part_name(s, s->parts, name, sizeof name);
            s->parts++; // 書きかけも片づける
            s->err = SA->write_file(name, b->p, PART_BYTES);
            if ((s->err && s->pipe)) { // 書けない所。ここから先はためる
                (void)SA->remove(name);
                s->parts--;
                return;
            }
        }
        b->n -= PART_BYTES; // 書けなかった分は捨てる（終わりに知らせる）
        memmove(b->p, (b->p + PART_BYTES), b->n);
    }
}

// ---- パイプの読み戻し ----
void sh_in_pipe(io_t *io, sbuf_t *b) {
    io->in = sb_str(b);
    io->in_n = b->n;
    if ((b->spill && (spills[(b->spill - 1u)].parts != 0))) {
        io->in_n = 0; // 初めの 1 本は読むときに
        io->in_more = b;
    }
}

bool sh_in_more(io_t *io) {
    sbuf_t *b = io->in_more;
    if ((!b))
        return false;
    const spill_t *s = (&spills[(b->spill - 1u)]);
    io->in_pos = 0;
    if ((io->in_part >= s->parts)) { // 残りはためてある分
        io->in_more = NULL;
        io->in = sb_str(b);
        io->in_n = b->n;
        return (b->n != 0);
    }
    char name[SH_PATH + 16];
    uint32_t got = 0;
    int e = SGX_ENOMEM;
    part_name(s, io->in_part, name, sizeof name);
    if ((!io->in_win))
        io->in_win = sh_alloc(PART_BYTES);
    if (io->in_win)
        e = SA->read_file(name, io->in_win, PART_BYTES, (&got));
    if (((!e) && (got != PART_BYTES)))
        e = SGX_EIO;
    if (e) {
        io_eprintf(io, "%s: %s.\n", name, sh_strerror(e));
        io->in_more = NULL;
        io->in_n = 0;
        return false;
    }
    io->in_part++;
    io->in = io->in_win;
    io->in_n = got;
    return true;
}

void sh_in_close(io_t *io) {
    sh_free(io->in_win);
    io->in_win = NULL;
    io->in_more = NULL;
}

// ---- つなぐ ----
typedef struct {
    sgx_file_t *f;
    char *buf;
    uint32_t n, off;
    int err;
} joiner_t;

static void join_flush(joiner_t *j) {
    if (((!j->err) && (j->n != 0)))
        j->err = SA->ra_write(j->f, j->off, j->buf, j->n);
    j->off += j->n;
    j->n = 0;
}

static void join_data(joiner_t *j, const char *d, uint32_t n) {
    while (((n != 0) && (!j->err))) {
        const uint32_t room = ((COPY_BYTES - j->n));
        const uint32_t k = (((n < room) ? n : room));
        memcpy((j->buf + j->n), d, k);
        j->n += k;
        d += k;
        n -= k;
        if ((j->n == COPY_BYTES))
            join_flush(j);
    }
}

static void join_file(joiner_t *j, const char *name, uint32_t size) {
    if (((size == 0) || j->err))
        return;
    int e = 0;
    sgx_file_t *f = SA->ra_open(name, (&e));
    if ((!f)) {
        j->err = ((e ? e : SGX_EIO));
        return;
    }
    uint32_t at = 0;
    while (((at < size) && (!j->err))) {
        const uint32_t room = ((COPY_BYTES - j->n));
        const uint32_t left = ((size - at));
        const uint32_t k = (((left < room) ? left : room));
        j->err = SA->ra_read(f, at, (j->buf + j->n), k);
        j->n += k;
        at += k;
        if ((j->n == COPY_BYTES))
            join_flush(j);
    }
    SA->ra_close(f);
}

static int join_all(const spill_t *s, const sbuf_t *b, uint32_t old,
                    const char *tmp) {
    const uint64_t total =
        (((((uint64_t)s->parts * PART_BYTES) + b->n) + (uint64_t)old));
    if ((total > 0xFFFFFFFFu))
        return SGX_EINVAL;
    int e = SA->create_file(tmp, (uint32_t)total);
    if (e)
        return e;
    joiner_t j = {0};
    j.buf = sh_alloc(COPY_BYTES);
    if ((!j.buf))
        return SGX_ENOMEM;
    j.f = SA->ra_open(tmp, (&e));
    if ((!j.f))
        j.err = ((e ? e : SGX_EIO));
    join_file((&j), s->path, old);
    for (uint32_t i = 0; (i < s->parts); (i++)) {
        char name[SH_PATH + 16];
        part_name(s, i, name, sizeof name);
        join_file((&j), name, PART_BYTES);
    }
    join_data((&j), b->p, b->n);
    join_flush((&j));
    if (j.f)
        SA->ra_close(j.f);
    sh_free(j.buf);
    return j.err;
}

bool sh_spill_end(sbuf_t *b, bool append, int *err) {
    if ((!b->spill))
        return false;
    spill_t *s = (&spills[(b->spill - 1u)]);
    b->spill = 0;
    sgx_stat_t st;
    const bool have = ((SA->stat(s->path, (&st)) == 0));
    const uint32_t old = (((append && have) ? st.size : 0u));
    if (((s->parts == 0) && (old < PART_BYTES))) {
        release(s);
        return false; // 小さい。前からの道で
    }
    char tmp[SH_PATH + 16];
    snprintf(tmp, sizeof tmp, "%s.~new", s->path);
    int e = s->err;
    if ((((!e) && have) && st.is_dir))
        e = SGX_EISDIR;
    if ((!e)) {
        e = join_all(s, b, old, tmp);
        if (((!e) && have))
            e = SA->remove(s->path); // 読み出し専用ならここで断られる
        if (e)
            (void)SA->remove(tmp);
        else
            e = SA->rename(tmp, s->path);
    }
    release(s);
    *err = e;
    return true;
}
