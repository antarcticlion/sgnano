// smf2vgm: SMF（標準 MIDI ファイル）とサウンドフォント（SF2）から VGM / VGZ を作る（実機の SGX、2026-11-14、ユーザー指示）。
// 中身（s2v.c）は scripts/smf2vgm.py を C に移したもので、同じ引数なら同じ VGM を出す（scripts/test_smf2vgm_c.py）。
//   smf2vgm in.mid [out.vgz] [--chip c352|c140|segapcm|auto|ym2151] [--sf2 FILE]... （s2v_args.c の usage）
// - 出力を省くと、入力と同じフォルダ・同じ名前の .vgz。
// - --sf2 を省くと、各ドライブの SoundFonts フォルダから探す（MuseScore_General_Full.sf2 を先に、無ければ最初の .sf2）。
// - SF2 は目次（pdta）だけをメモリに読み、標本は ROM を作るときにファイルから読む（490MB の SF2 でも動く）。
// - .vgz は 1 回目で gzip の大きさを数え、その大きさのファイルを作って（create_file、ABI 5.6）、2 回目でその場へ書く（ra_write）。
// - ESC で止める（途中までの出力は消す）。
#include "sgx_api.h"
#include "s2v.h"
#include "s2v_args.h"
#include "s2v_gz.h"
#include "sgx_progress.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define CFG_PATH "S:/SystemSettings/smf2vgm.cfg"

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
} // 端末へ（UART にも出る）
static void sayf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sayf(const char *fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    say(b);
}

// ---- 下回り ----
static void *p_open(const char *path, uint32_t *size) {
    int e = 0;
    sgx_file_t *f = sgx->ra_open(path, (&e));
    if (f)
        *size = sgx->ra_size(f);
    return f;
}
static int p_read(void *h, uint32_t off, void *dst, uint32_t len) {
    return sgx->ra_read(h, off, dst, len);
}
static void p_close(void *h) {
    sgx->ra_close(h);
}
static sgxp_t
    PG; // 進み具合（シェルは 1 行を書き替え、ファイラーの ! は窓。2026-11-16）
static uint64_t pg_done, pg_total, pg_out,
    pg_out_total; // 出した VGM のバイト（gzip は 2 回とおすので 2 倍）・書いた大きさ
static void p_msg(const char *s) {
    sgxp_msg((&PG), s);
}
static bool stop;
static bool p_cancel(void) {
    for (int k; ((k = sgx->key(false)) >= 0);)
        if (((k & 0xFF) == 0x1B))
            stop = true;
    if (sgx->stop_requested())
        stop = true; // ファームが ESC を受けた
    return stop;
}

// ---- 出力: 16KB ずつ、その場へ書く ----
#define WBUF (16u * 1024u)
typedef struct {
    sgx_file_t *f;
    uint32_t off, n, total;
    int err;
    uint8_t buf[WBUF];
} wr_t;
static int wr_flush(wr_t *w) {
    if ((w->n && (!w->err)))
        w->err = sgx->ra_write(w->f, w->off, w->buf, w->n);
    w->off += w->n;
    w->n = 0;
    pg_out = w->off;
    return w->err;
}
static int wr_sink(void *ctx, const uint8_t *p, uint32_t n) {
    wr_t *w = ctx;
    while ((n && (!w->err))) {
        uint32_t c = ((WBUF - w->n));
        if ((c > n))
            c = n;
        memcpy((w->buf + w->n), p, c);
        w->n += c;
        p += c;
        n -= c;
        if ((w->n == WBUF))
            (void)wr_flush(w);
    }
    return w->err;
}

// gzip へ渡す前に数える（全体の割合）
static int count_gz_write(void *ctx, const uint8_t *p, uint32_t n) {
    pg_done += n;
    sgxp_update((&PG), pg_done, pg_total, pg_out, pg_out_total);
    return s2v_gz_write(ctx, p, n);
}
static int count_sink(void *ctx, const uint8_t *p, uint32_t n) {
    pg_done += n;
    const int r = wr_sink(ctx, p, n);
    sgxp_update((&PG), pg_done, pg_total, pg_out, pg_out_total);
    return r;
}

// ---- SF2 を探す ----
typedef struct {
    char first[160];
    bool muse;
    const char *dir;
} sfscan_t;
static void sf_seen(const sgx_dirent_t *e, void *user) {
    sfscan_t *s = user;
    if (((e->is_dir || (e->name_len < 5u)) || (e->name_len > 100u)))
        return;
    const char *x = (((e->name + e->name_len) - 4u));
    if ((!((((x[0] == '.') && ((x[1] == 's') || (x[1] == 'S'))) &&
            ((x[2] == 'f') || (x[2] == 'F'))) &&
           (x[3] == '2'))))
        return;
    const bool muse = (((e->name_len == 26u) &&
                        (!strncmp(e->name, "MuseScore_General_Full.sf2", 26))));
    if (s->muse)
        return;
    if ((muse || (!s->first[0])))
        snprintf(s->first, sizeof s->first, "%s/%.*s", s->dir, (int)e->name_len,
                 e->name);
    if (muse)
        s->muse = true;
}
static bool find_sf2(char *out, size_t n) {
    sgx_drive_t d[26];
    const unsigned nd = sgx->drives(d, 26);
    sfscan_t s;
    memset((&s), 0, sizeof s);
    for (unsigned i = 0; ((i < nd) && (!s.muse)); (i++)) {
        if ((((!d[i].ready) || (d[i].type == 2u)) || (d[i].type == 6u)))
            continue;
        char dir[32];
        snprintf(dir, sizeof dir, "%c:/SoundFonts", d[i].letter);
        s.dir = dir;
        (void)sgx->list(dir, sf_seen, (&s));
    }
    if ((!s.first[0]))
        return false;
    snprintf(out, n, "%s", s.first);
    return true;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    static s2v_args_t a;
    char err[200] = "";
    if ((sgx->size < (offsetof(sgx_api_t, ra_write) + sizeof sgx->ra_write))) {
        say("smf2vgm needs firmware with SGX ABI 5.6\n");
        return 1;
    }
    // 既定の引数: S:/SystemSettings/smf2vgm.cfg（引数を空白・改行で区切って書く。# から行末は注釈。コマンドの引数が後から重なる）
    s2v_args_init((&a));
    static char cfg[1024];
    uint32_t cn = 0;
    if (((!sgx->read_file(CFG_PATH, cfg, (sizeof cfg - 1u), (&cn))) && cn)) {
        static char *cv[64];
        cfg[cn] = 0;
        int cc = 0;
        for (char *p = cfg; ((*p) && (cc < 64));) {
            while ((((((*p) == ' ') || ((*p) == '\t')) || ((*p) == '\r')) ||
                    ((*p) == '\n')))
                p++;
            if (((*p) == '#')) {
                while (((*p) && ((*p) != '\n')))
                    p++;
                continue;
            }
            if ((!(*p)))
                break;
            cv[(cc++)] = p;
            while ((((((*p) && ((*p) != ' ')) && ((*p) != '\t')) &&
                     ((*p) != '\r')) &&
                    ((*p) != '\n')))
                p++;
            if ((*p))
                *p++ = 0;
        }
        if (s2v_parse_more(cc, cv, 0, false, (&a), err, sizeof err)) {
            sayf("%s: %s\n", CFG_PATH, err);
            return 2;
        }
    }
    if (((s2v_parse_more(argc, argv, 1, true, (&a), err, sizeof err) ||
          a.help) ||
         (!a.in))) {
        if (err[0])
            sayf("%s\n", err);
        else if ((!a.help))
            say("no input file\n");
        say(s2v_usage());
        sayf("defaults: %s\n", CFG_PATH);
        return ((a.help ? 0 : 2));
    }
    // 出力の名前
    static char out[260];
    if (a.out)
        snprintf(out, sizeof out, "%s", a.out);
    else {
        snprintf(out, (sizeof out - 4), "%s", a.in);
        char *dot = strrchr(out, '.');
        const char *sl = strrchr(out, '/');
        if ((dot && ((!sl) || (dot > sl))))
            *dot = 0;
        strcat(out, ".vgz");
    }
    static char sf[160];
    if (((a.o.chip != S2V_YM2151) && (!a.o.nsf2))) {
        if ((!find_sf2(sf, sizeof sf))) {
            say("no SoundFont: put a .sf2 in <drive>:/SoundFonts or use --sf2\n");
            return 1;
        }
        a.o.sf2[0] = sf;
        a.o.nsf2 = 1;
    }
    static char title[300];
    {
        const char *ib = strrchr(a.in, '/');
        snprintf(title, sizeof title, "smf2vgm: %s", (ib ? (ib + 1) : a.in));
    }
    sgxp_begin((&PG), title, out);
    if ((!sgxp_popup((&PG))))
        sayf("smf2vgm: %s -> %s\n", a.in, out);
    sgxp_msg((&PG), "reading the MIDI file and the SoundFont...");
    const uint32_t t0 = sgx->ms();
    const s2v_plat_t pl = {p_open, p_read, p_close, p_msg, p_cancel};
    s2v_t *s = s2v_open((&pl), a.in, (&a.o), err, sizeof err);
    if ((!s))
        return sgxp_end((&PG), (stop ? SGXP_CANCELED : SGXP_FAIL), err, 0);
    {
        char m[200];
        snprintf(m, sizeof m,
                 "%s, %u voices, %.2f s, ROM %lu KB, VGM %lu KB (%lu s)",
                 s2v_chip_name(s), s2v_voices(s), (s2v_samples(s) / 44100.0),
                 (unsigned long)(s2v_rom_bytes(s) / 1024u),
                 (unsigned long)(s2v_size(s) / 1024u),
                 (unsigned long)((sgx->ms() - t0) / 1000u));
        sgxp_msg((&PG), m);
    }
    const bool gz = s2v_out_is_gz(out);
    uint32_t total = s2v_size(s);
    pg_total = (((uint64_t)total * (gz ? 2u : 1u)));
    pg_done = 0;
    int r = 0;
    if (gz) { // 1 回目: gzip の大きさを数える
        sgxp_stage((&PG), "compressing, pass 1 of 2");
        s2v_gz_t *g = s2v_gz_begin(NULL, NULL, a.level);
        r = ((g ? s2v_emit(s, count_gz_write, g, err, sizeof err) : -1));
        if ((!g))
            snprintf(err, sizeof err, "out of memory (gzip)");
        if (g) {
            const int e = s2v_gz_end(g, (&total));
            if (((!r) && e)) {
                r = e;
                snprintf(err, sizeof err, "gzip failed");
            }
        }
    }
    wr_t *w = NULL;
    bool made = false;
    if ((!r)) {
        int e = sgx->create_file(out, total);
        if (e) {
            r = -1;
            snprintf(err, sizeof err, "cannot create %s: %s", out,
                     sgx->strerror(e));
        } else
            made = true;
    }
    if ((!r)) {
        w = calloc(1, sizeof *w);
        int e = 0;
        if (w)
            w->f = sgx->ra_open(out, (&e));
        if (((!w) || (!w->f))) {
            r = -1;
            snprintf(err, sizeof err, "cannot open %s: %s", out,
                     (w ? sgx->strerror(e) : "out of memory"));
        }
    }
    if ((!r)) {
        w->total = total;
        pg_out_total = total;
        sgxp_stage((&PG), (gz ? "writing, pass 2 of 2" : "writing"));
        if (gz) {
            s2v_gz_t *g = s2v_gz_begin(wr_sink, w, a.level);
            uint32_t t2 = 0;
            r = ((g ? s2v_emit(s, count_gz_write, g, err, sizeof err) : -1));
            if (g) {
                const int e = s2v_gz_end(g, (&t2));
                if (((!r) && e)) {
                    r = e;
                    snprintf(err, sizeof err, "write failed");
                }
            }
            if (((!r) && (t2 != total))) {
                r = -1;
                snprintf(err, sizeof err,
                         "internal error: gzip size changed (%lu / %lu)",
                         (unsigned long)total, (unsigned long)t2);
            }
        } else
            r = s2v_emit(s, count_sink, w, err, sizeof err);
        if (((!r) && wr_flush(w))) {
            r = -1;
            snprintf(err, sizeof err, "write failed: %s",
                     sgx->strerror(w->err));
        }
        if (((!r) && (w->off != total))) {
            r = -1;
            snprintf(err, sizeof err, "internal error: wrote %lu of %lu bytes",
                     (unsigned long)w->off, (unsigned long)total);
        }
    }
    if ((w && w->f))
        sgx->ra_close(w->f);
    free(w);
    if (r) {
        if (made)
            (void)sgx->remove(out); // 途中までの出力を残さない
        s2v_close(s);
        return sgxp_end((&PG), (stop ? SGXP_CANCELED : SGXP_FAIL),
                        (err[0] ? err : "failed"), 0);
    }
    sgxp_stage((&PG), NULL);
    if ((!sgxp_popup((&PG))))
        sayf(
            "%s: %s, %lu samples, %.2f s, %u voices, %u steals, %lu bytes (%lu s)\n",
            out, s2v_chip_name(s), (unsigned long)s2v_samples(s),
            (s2v_samples(s) / 44100.0), s2v_voices(s), s2v_steals(s),
            (unsigned long)total, (unsigned long)((sgx->ms() - t0) / 1000u));
    s2v_close(s);
    return sgxp_end((&PG), SGXP_OK, NULL, total);
}
