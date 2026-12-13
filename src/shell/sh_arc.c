// sgsh の圧縮と書庫のコマンド（2026-11-17）。中身はファームの SGX ABI 5.12（arc_*、src/archive/）で、シェルは引数を読むだけ。
//   gzip / gunzip / bzip2 / bunzip2 / xz / unxz / lzma / unlzma   1 つのファイル（元は消す。-k で残す）
//   zip / unzip（Info-ZIP の形）、7z a / x / e / l（7-Zip の形）、tar c / x / t（GNU tar の形、z j J と --lzma）
// Ctrl-C で止める（書きかけの出力は消す）。
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh_int.h"

static bool tick(void *u, uint64_t in, uint64_t out, const char *name) {
    (void)u;
    (void)in;
    (void)out;
    (void)name;
    return (!sh_intr());
}
static const sgx_arc_cb_t CB = {tick, NULL};

static const char *arc_msg(int e) {
    const char *w = ((SA->arc_why ? SA->arc_why() : NULL));
    if (w)
        return w;
    switch ((-e)) {
    case SGX_EDATA:
        return "corrupt data (the archive is damaged)";
    case SGX_ECANCELED:
        return "interrupted";
    case SGX_ENOTSUP:
        return "unsupported format or method";
    case SGX_ENOMEM:
        return "not enough memory";
    default:
        return sh_strerror((-e));
    }
}
static bool need_abi(io_t *io, const char *cmd) {
    if (((((((SA->size >=
              (offsetof(sgx_api_t, arc_why) + sizeof SA->arc_why)) &&
             SA->arc_file) &&
            SA->arc_list) &&
           SA->arc_extract) &&
          SA->arc_create) &&
         SA->arc_why))
        return true;
    io_eprintf(io, "%s: needs SGX ABI 5.12\n", cmd);
    return false;
}
static bool ends_with(const char *s, const char *t) {
    const size_t a = strlen(s), b = strlen(t);
    if ((b > a))
        return false;
    for (size_t i = 0; (i < b); (i++)) {
        char c = s[((a - b) + i)];
        if (((c >= 'A') && (c <= 'Z')))
            c = (char)(c + 32);
        if ((c != t[i]))
            return false;
    }
    return true;
}
static void when(uint32_t t, char *out,
                 size_t n) { // 日本時間の YYYY-MM-DD HH:MM
    if ((!t)) {
        snprintf(out, n, "                ");
        return;
    }
    t += ((9u * 3600u));
    const int64_t z = (((int64_t)(t / 86400u) + 719468)), era = ((z / 146097)),
                  doe = ((z - (era * 146097)));
    const int64_t yoe = (((((doe - (doe / 1460)) + (doe / 36524)) -
                           (doe / 146096)) /
                          365)),
                  doy = ((doe - (((365 * yoe) + (yoe / 4)) - (yoe / 100)))),
                  mp = ((((5 * doy) + 2) / 153));
    const int d = (int)((doy - (((153 * mp) + 2) / 5)) + 1),
              m = (int)((mp < 10) ? (mp + 3) : (mp - 9)),
              y = (int)((yoe + (era * 400)) + (m <= 2));
    snprintf(out, n, "%04d-%02d-%02d %02u:%02u", y, m, d,
             (unsigned)((t / 3600u) % 24u), (unsigned)((t / 60u) % 60u));
}

// ---- 1 つのファイル ----
typedef struct {
    const char *name;
    unsigned fmt;
    const char *ext;
    bool dec;
} one_t;
static const one_t ONE[] = {
    {"gzip", SGX_ARC_GZIP, ".gz", false},
    {"gunzip", SGX_ARC_GZIP, ".gz", true},
    {"bzip2", SGX_ARC_BZIP2, ".bz2", false},
    {"bunzip2", SGX_ARC_BZIP2, ".bz2", true},
    {"xz", SGX_ARC_XZ, ".xz", false},
    {"unxz", SGX_ARC_XZ, ".xz", true},
    {"lzma", SGX_ARC_LZMA, ".lzma", false},
    {"unlzma", SGX_ARC_LZMA, ".lzma", true},
};
typedef struct {
    const one_t *k;
    bool dec, keep, force, verbose;
    int level;
} c1_opt_t;

// -d -k -f -v -1..-9 を読む。誤りなら知らせて -1、ほかは名前の頭の位置
static int c1_opts(int argc, char **argv, c1_opt_t *o, io_t *io) {
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if ((!strcmp(argv[i], "--")))
            return ((i + 1));
        for (const char *c = (argv[i] + 1); (*c); (c++)) {
            if (((*c) == 'd'))
                o->dec = true;
            else if (((*c) == 'k'))
                o->keep = true;
            else if (((*c) == 'f'))
                o->force = true;
            else if (((*c) == 'v'))
                o->verbose = true;
            else if ((((*c) >= '0') && ((*c) <= '9')))
                o->level = (((*c) - '0'));
            else {
                io_eprintf(io,
                           "usage: %s [-d] [-k] [-f] [-v] [-1..-9] file...  "
                           "(-c is not supported)\n",
                           argv[0]);
                return -1;
            }
        }
    }
    return i;
}

// 伸ばすときの出力の名前（.gz を取る、.tgz なら .tar に、など）。
// 分からなければ false
static bool c1_dec_name(const one_t *k, const char *in, char *out) {
    const size_t n = strlen(in);
    if (ends_with(in, k->ext))
        snprintf(out, SH_PATH, "%.*s", (int)(n - strlen(k->ext)), in);
    else if (((k->fmt == SGX_ARC_GZIP) && ends_with(in, ".tgz")))
        snprintf(out, SH_PATH, "%.*s.tar", (int)(n - 4u), in);
    else if (((k->fmt == SGX_ARC_BZIP2) && ends_with(in, ".tbz2")))
        snprintf(out, SH_PATH, "%.*s.tar", (int)(n - 5u), in);
    else if (((k->fmt == SGX_ARC_XZ) && ends_with(in, ".txz")))
        snprintf(out, SH_PATH, "%.*s.tar", (int)(n - 4u), in);
    else
        return false;
    return true;
}

// 出力の名前を決める。だめなら知らせて false
static bool c1_out_name(const c1_opt_t *o, const char *cmd, const char *word,
                        const char *in, char *out, io_t *io) {
    if (o->dec) {
        if (c1_dec_name(o->k, in, out))
            return true;
        io_eprintf(io, "%s: %s: unknown suffix -- ignored\n", cmd, word);
        return false;
    }
    if (ends_with(in, o->k->ext)) {
        io_eprintf(io, "%s: %s already has %s suffix -- unchanged\n", cmd,
                   word, o->k->ext);
        return false;
    }
    if (((strlen(in) + strlen(o->k->ext)) >= SH_PATH)) {
        io_eprintf(io, "%s: %s: name too long\n", cmd, word);
        return false;
    }
    snprintf(out, SH_PATH, "%s%s", in, o->k->ext);
    return true;
}

// 元のファイルを確かめる。だめなら知らせて false
static bool c1_source(const char *cmd, const char *word, char *in,
                      sgx_stat_t *s, io_t *io) {
    if ((!sh_resolve(word, in, SH_PATH))) {
        io_eprintf(io, "%s: %s: bad path\n", cmd, word);
        return false;
    }
    if ((!sh_stat(in, s))) {
        io_eprintf(io, "%s: %s: No such file or directory\n", cmd, word);
        return false;
    }
    if (s->is_dir) {
        io_eprintf(io, "%s: %s: is a directory (use tar)\n", cmd, word);
        return false;
    }
    return true;
}

// -v の 1 行: 大きさ・縮んだ割合・かかった時間
static void c1_report(const c1_opt_t *o, const char *word, const char *out,
                      uint32_t in_size, uint32_t t0, io_t *io) {
    sgx_stat_t a;
    sh_stat(out, (&a));
    const uint32_t big = ((o->dec ? a.size : in_size)),
                   small = ((o->dec ? in_size : a.size));
    // 縮まなかったとき（小さいファイルなど）は負の割合（GNU gzip と同じ）。
    // 【2026-12-13】以前は符号なしで引いて 4294967120% と出ていた
    io_printf(
        io, "%s: %lu -> %lu bytes (%d%%), %u.%03u s\n", word,
        (unsigned long)in_size, (unsigned long)a.size,
        (big ? (int)(100 - (int64_t)(((uint64_t)small * 100u) / big)) : 0),
        (unsigned)((SA->ms() - t0) / 1000u),
        (unsigned)((SA->ms() - t0) % 1000u));
}

// ファイル 1 つを縮める・伸ばす。誤りがあれば 1
static int c1_one(const c1_opt_t *o, const char *cmd, const char *word,
                  io_t *io) {
    char in[SH_PATH], out[SH_PATH];
    sgx_stat_t s;
    if (((!c1_source(cmd, word, in, (&s), io)) ||
         (!c1_out_name(o, cmd, word, in, out, io))))
        return 1;
    sgx_stat_t x;
    if (((!o->force) && sh_stat(out, (&x)))) {
        io_eprintf(io, "%s: %s already exists (use -f)\n", cmd, out);
        return 1;
    }
    const uint32_t t0 = SA->ms();
    const int e =
        SA->arc_file((o->dec ? SGX_ARC_DECOMPRESS : SGX_ARC_COMPRESS),
                     (o->dec ? SGX_ARC_AUTO : o->k->fmt), o->level, in, out,
                     (&CB));
    if (e) {
        io_eprintf(io, "%s: %s: %s\n", cmd, word, arc_msg(e));
        return 1;
    }
    if (o->verbose)
        c1_report(o, word, out, s.size, t0, io);
    if ((!o->keep)) {
        const int r = SA->remove(in);
        if (r)
            io_eprintf(io, "%s: cannot remove %s: %s\n", cmd, word,
                       sh_strerror(r));
    }
    return 0;
}

int c_compress1(int argc, char **argv, io_t *io) {
    c1_opt_t o = {NULL, false, false, false, false, 6};
    for (unsigned i = 0; (i < (sizeof ONE / sizeof ONE[0])); (i++))
        if ((!strcmp(argv[0], ONE[i].name)))
            o.k = (&ONE[i]);
    if (((!o.k) || (!need_abi(io, argv[0]))))
        return 1;
    o.dec = o.k->dec;
    int i = c1_opts(argc, argv, (&o), io);
    if ((i < 0))
        return 1;
    if ((i >= argc)) {
        io_eprintf(io, "%s: no file (reading stdin is not supported)\n",
                   argv[0]);
        return 1;
    }
    int st = 0;
    for (; ((i < argc) && (!sh_intr())); (i++))
        if (c1_one((&o), argv[0], argv[i], io))
            st = 1;
    return st;
}

// ---- 一覧 ----
static int list_archive(io_t *io, const char *cmd, const char *abs,
                        bool verbose) {
    unsigned total = 0;
    int e = SA->arc_list(abs, NULL, 0, (&total));
    if (e) {
        io_eprintf(io, "%s: %s: %s\n", cmd, abs, arc_msg(e));
        return 1;
    }
    sgx_arc_entry_t *v =
        ((total ? (sgx_arc_entry_t *)sh_alloc((total * sizeof *v)) : NULL));
    if ((total && (!v))) {
        io_eprintf(io, "%s: not enough memory for %u entries\n", cmd, total);
        return 1;
    }
    unsigned got = 0;
    if ((total && (e = SA->arc_list(abs, v, total, (&got))))) {
        sh_free(v);
        io_eprintf(io, "%s: %s: %s\n", cmd, abs, arc_msg(e));
        return 1;
    }
    if ((got > total))
        got = total;
    uint64_t sum = 0, csum = 0;
    unsigned files = 0;
    if (verbose)
        io_puts(
            io,
            "      Length   Compressed  Date       Time   Name\n  -----------  -----------  ---------- -----  ----\n");
    for (unsigned i = 0; ((i < got) && (!sh_intr())); (i++)) {
        char t[32];
        when(v[i].mtime, t, sizeof t);
        if (verbose)
            io_printf(io, "  %11llu  %11llu  %s  %s%s\n",
                      (unsigned long long)v[i].size,
                      (unsigned long long)v[i].csize, t, v[i].name,
                      (v[i].is_dir ? "/" : ""));
        else
            io_printf(io, "%s%s\n", v[i].name, (v[i].is_dir ? "/" : ""));
        if ((!v[i].is_dir)) {
            sum += v[i].size;
            csum += v[i].csize;
            files++;
        }
    }
    if (verbose)
        io_printf(
            io,
            "  -----------  -----------                    ----\n  %11llu  %11llu                    %u files, %u entries\n",
            (unsigned long long)sum, (unsigned long long)csum, files, got);
    sh_free(v);
    return 0;
}
static int extract(io_t *io, const char *cmd, const char *abs, const char *dest,
                   char **names, int nn, bool flat, bool quiet) {
    unsigned files = 0, all = 0;
    int st = 0;
    for (int k = 0; (k < (nn ? nn : 1)); (k++)) {
        const int e =
            SA->arc_extract(abs, dest, (nn ? names[k] : NULL),
                            (flat ? SGX_ARC_X_FLAT : 0u), (&CB), (&files));
        if (e) {
            io_eprintf(io, "%s: %s: %s\n", cmd, (nn ? names[k] : abs),
                       arc_msg(e));
            st = 1;
            if ((e == -SGX_ECANCELED))
                break;
            continue;
        }
        if ((nn && (!files))) {
            io_eprintf(io, "%s: %s: not in the archive\n", cmd, names[k]);
            st = 1;
        }
        all += files;
    }
    if ((!quiet))
        io_printf(io, "%s: %u file%s into %s\n", cmd, all,
                  ((all == 1) ? "" : "s"), dest);
    return st;
}
static int create(io_t *io, const char *cmd, const char *abs, unsigned kind,
                  unsigned method, int level, char **paths, int n, bool quiet) {
    const char **ap = (const char **)sh_alloc(((size_t)n * sizeof(char *)));
    char (*buf)[SH_PATH] = (char (*)[SH_PATH])sh_alloc(((size_t)n * SH_PATH));
    if (((!ap) || (!buf))) {
        sh_free(ap);
        sh_free(buf);
        io_eprintf(io, "%s: not enough memory\n", cmd);
        return 1;
    }
    for (int i = 0; (i < n); (i++)) {
        if ((!sh_resolve(paths[i], buf[i], SH_PATH))) {
            io_eprintf(io, "%s: %s: bad path\n", cmd, paths[i]);
            sh_free(ap);
            sh_free(buf);
            return 1;
        }
        ap[i] = buf[i];
    }
    unsigned items = 0;
    const uint32_t t0 = SA->ms();
    const int e = SA->arc_create(abs, kind, method, level, ap, (unsigned)n,
                                 (&CB), (&items));
    sh_free(ap);
    sh_free(buf);
    if (e) {
        io_eprintf(io, "%s: %s: %s\n", cmd, abs, arc_msg(e));
        return 1;
    }
    if ((!quiet)) {
        sgx_stat_t s;
        sh_stat(abs, (&s));
        const uint32_t ms = ((SA->ms() - t0));
        io_printf(io, "%s: %u entr%s, %lu bytes, %u.%03u s\n", abs, items,
                  ((items == 1) ? "y" : "ies"), (unsigned long)s.size,
                  (unsigned)(ms / 1000u), (unsigned)(ms % 1000u));
    }
    return 0;
}

// ---- zip / unzip（Info-ZIP の形） ----
static const char ZIP_USAGE[] = "usage: zip [-r] [-q] [-0..-9] "
                                "[-Z store|deflate|bzip2|lzma] archive[.zip] "
                                "path...\n";

// -Z の名前を方式に。知らない名前なら 99
static unsigned zip_method(const char *m) {
    static const struct {
        const char *name;
        unsigned method;
    } M[] = {{"store", SGX_ARC_STORE},
             {"deflate", SGX_ARC_DEFLATE},
             {"bzip2", SGX_ARC_BZIP2},
             {"lzma", SGX_ARC_LZMA}};
    for (unsigned k = 0; (k < (sizeof M / sizeof M[0])); (k++))
        if ((!strcmp(m, M[k].name)))
            return M[k].method;
    return 99u;
}

// 字の印（-r -y -q -0..-9）を 1 語読む。知らない字なら知らせて false
static bool zip_letters(const char *s, int *level, unsigned *method,
                        bool *quiet, io_t *io) {
    for (const char *o = s; (*o); (o++)) {
        if ((((*o) == 'r') || ((*o) == 'y')))
            continue; // フォルダはいつも中身ごと
        if (((*o) == 'q'))
            *quiet = true;
        else if ((((*o) >= '0') && ((*o) <= '9'))) {
            *level = (((*o) - '0'));
            if (((*level) == 0))
                *method = SGX_ARC_STORE;
        } else {
            io_eprintf(io, "%s", ZIP_USAGE);
            return false;
        }
    }
    return true;
}

// 印を読む。誤りなら知らせて -1、ほかは書庫の名前の位置
static int zip_opts(int argc, char **argv, int *level, unsigned *method,
                    bool *quiet, io_t *io) {
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if (((!strcmp(argv[i], "-Z")) && ((i + 1) < argc))) {
            const char *m = argv[(++i)];
            *method = zip_method(m);
            if (((*method) == 99u)) {
                io_eprintf(io,
                           "zip: -Z %s: use store, deflate, bzip2 or lzma\n",
                           m);
                return -1;
            }
            continue;
        }
        if ((!zip_letters((argv[i] + 1), level, method, quiet, io)))
            return -1;
    }
    return i;
}

int c_zip(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "zip")))
        return 1;
    int level = 6;
    unsigned method = SGX_ARC_DEFLATE;
    bool quiet = false;
    const int i = zip_opts(argc, argv, (&level), (&method), (&quiet), io);
    if ((i < 0))
        return 1;
    if (((argc - i) < 2)) {
        io_eprintf(io, "%s", ZIP_USAGE);
        return 1;
    }
    char a[SH_PATH], name[SH_PATH];
    const char *slash = strrchr(argv[i], '/');
    snprintf(name, sizeof name, "%s%s", argv[i],
             (strchr((slash ? slash : argv[i]), '.') ? "" : ".zip"));
    if ((!sh_resolve(name, a, SH_PATH))) {
        io_eprintf(io, "zip: %s: bad path\n", argv[i]);
        return 1;
    }
    return create(io, "zip", a, SGX_ARC_ZIP, method, level, ((argv + i) + 1),
                  ((argc - i) - 1), quiet);
}

static const char UNZIP_USAGE[] =
    "usage: unzip [-l] [-q] [-j] [-o] [-d dir] archive [name...]\n";

typedef struct {
    bool list, quiet, flat;
    const char *dest;
} unzip_opt_t;

// 印を読む。誤りなら知らせて -1、ほかは書庫の名前の位置
static int unzip_opts(int argc, char **argv, unzip_opt_t *u, io_t *io) {
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if (((!strcmp(argv[i], "-d")) && ((i + 1) < argc))) {
            u->dest = argv[(++i)];
            continue;
        }
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if ((((*o) == 'l') || ((*o) == 'v')))
                u->list = true;
            else if (((*o) == 'q'))
                u->quiet = true;
            else if (((*o) == 'j'))
                u->flat = true;
            else if ((((*o) != 'o') && ((*o) != 'n'))) {
                io_eprintf(io, "%s", UNZIP_USAGE);
                return -1;
            }
        }
    }
    return i;
}

int c_unzip(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "unzip")))
        return 1;
    unzip_opt_t u = {false, false, false, NULL};
    const int i = unzip_opts(argc, argv, (&u), io);
    if ((i < 0))
        return 1;
    if ((i >= argc)) {
        io_eprintf(io, "%s", UNZIP_USAGE);
        return 1;
    }
    char a[SH_PATH], d[SH_PATH];
    if ((!sh_resolve(argv[i], a, SH_PATH))) {
        io_eprintf(io, "unzip: %s: bad path\n", argv[i]);
        return 1;
    }
    if (u.list)
        return list_archive(io, "unzip", a, true);
    if ((!sh_resolve((u.dest ? u.dest : "."), d, SH_PATH))) {
        io_eprintf(io, "unzip: %s: bad path\n", u.dest);
        return 1;
    }
    return extract(io, "unzip", a, d, ((argv + i) + 1), ((argc - i) - 1),
                   u.flat, u.quiet);
}

// ---- 7z（7-Zip の形: 7z a / x / e / l） ----
// 7z a: 書庫の名前の拡張子で形を決めて作る
static int sz_add(const char *a, char **rest, int nr, int level, io_t *io) {
    if ((nr < 2)) {
        io_eprintf(io, "7z: nothing to add\n");
        return 1;
    }
    unsigned kind = SGX_ARC_7Z, method = SGX_ARC_LZMA;
    if (ends_with(a, ".zip")) {
        kind = SGX_ARC_ZIP;
        method = SGX_ARC_DEFLATE;
    } else if ((!ends_with(a, ".7z"))) {
        kind = SGX_ARC_AUTO;
        method = SGX_ARC_AUTO;
    }
    return create(io, "7z", a, kind, method, level, (rest + 1), (nr - 1),
                  false);
}

// -oDIR -mx=N -y -r と名前を読む。名前は rest へ
static int sz_args(int argc, char **argv, const char **dest, int *level,
                   char **rest) {
    int nr = 0;
    for (int i = 2; (i < argc); (i++)) {
        if ((!strncmp(argv[i], "-o", 2)))
            *dest = ((argv[i] + 2));
        else if ((!strncmp(argv[i], "-mx", 3))) // -mx=N も -mxN も
            *level = atoi((argv[i] + ((argv[i][3] == '=') ? 4 : 3)));
        else if (((!strcmp(argv[i], "-y")) || (!strcmp(argv[i], "-r"))))
            continue;
        else if ((nr < 256))
            rest[(nr++)] = argv[i];
    }
    return nr;
}

int c_7z(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "7z")))
        return 1;
    if ((argc < 3)) {
        io_eprintf(io, "usage: 7z a archive.7z path... | 7z x archive [-oDIR] "
                       "[name...] | 7z e archive [-oDIR] | 7z l archive  "
                       "(-mx=N: level)\n");
        return 1;
    }
    const char *cmd = argv[1], *dest = NULL;
    int level = 6;
    char *rest[256];
    const int nr = sz_args(argc, argv, (&dest), (&level), rest);
    if ((!nr)) {
        io_eprintf(io, "7z: no archive\n");
        return 1;
    }
    char a[SH_PATH], d[SH_PATH];
    if ((!sh_resolve(rest[0], a, SH_PATH))) {
        io_eprintf(io, "7z: %s: bad path\n", rest[0]);
        return 1;
    }
    if ((!strcmp(cmd, "l")))
        return list_archive(io, "7z", a, true);
    if (((!strcmp(cmd, "x")) || (!strcmp(cmd, "e")))) {
        if ((!sh_resolve(((dest && (*dest)) ? dest : "."), d, SH_PATH))) {
            io_eprintf(io, "7z: %s: bad path\n", dest);
            return 1;
        }
        return extract(io, "7z", a, d, (rest + 1), (nr - 1), (cmd[0] == 'e'),
                       false);
    }
    if ((!strcmp(cmd, "a")))
        return sz_add(a, rest, nr, level, io);
    io_eprintf(io, "7z: %s: unknown command (a, x, e, l)\n", cmd);
    return 1;
}

// ---- tar（GNU tar の形） ----
typedef struct {
    char mode;
    bool verbose;
    unsigned comp;
    const char *file, *dir;
    int level;
    char *rest[256];
    int nr;
} tar_opt_t;

// --lzma --gzip --bzip2 --xz --file= --directory=。当たれば true
static bool tar_long(tar_opt_t *o, const char *s) {
    static const struct {
        const char *name;
        unsigned comp;
    } C[] = {{"--lzma", SGX_ARC_LZMA},
             {"--gzip", SGX_ARC_GZIP},
             {"--bzip2", SGX_ARC_BZIP2},
             {"--xz", SGX_ARC_XZ}};
    for (unsigned k = 0; (k < (sizeof C / sizeof C[0])); (k++))
        if ((!strcmp(s, C[k].name))) {
            o->comp = C[k].comp;
            return true;
        }
    if ((!strncmp(s, "--file=", 7))) {
        o->file = ((s + 7));
        return true;
    }
    if ((!strncmp(s, "--directory=", 12))) {
        o->dir = ((s + 12));
        return true;
    }
    return false;
}

// 印の字 1 つ（c x t z j J v f p o h 0..9）。*i は f の値へ進める。
// 知らない字なら知らせて false
static bool tar_letter(tar_opt_t *o, char c, int argc, char **argv, int *i,
                       io_t *io) {
    if (strchr("cxt", c))
        o->mode = c;
    else if ((c == 'z'))
        o->comp = SGX_ARC_GZIP;
    else if ((c == 'j'))
        o->comp = SGX_ARC_BZIP2;
    else if ((c == 'J'))
        o->comp = SGX_ARC_XZ;
    else if ((c == 'v'))
        o->verbose = true;
    else if ((c == 'f')) {
        if ((((*i) + 1) < argc))
            o->file = argv[(++(*i))];
    } else if (((c >= '0') && (c <= '9')))
        o->level = ((c - '0'));
    else if ((!strchr("poh", c))) {
        io_eprintf(io, "tar: -%c: not supported\n", c);
        return false;
    }
    return true;
}

// 引数を 1 つ読む。*i は値へ進める。知らない印なら false
static bool tar_arg(tar_opt_t *o, int argc, char **argv, int *i, io_t *io) {
    const char *s = argv[(*i)];
    if (tar_long(o, s))
        return true;
    const bool opt = (((s[0] == '-') ||
                       ((((*i) == 1) && s[0]) && strchr("cxtzjJvf", s[0]))));
    if (((!opt) || (!strcmp(s, "-")))) {
        if ((o->nr < 256))
            o->rest[(o->nr++)] = argv[(*i)];
        return true;
    }
    if (((s[0] == '-') && (s[1] == 'C'))) {
        if (s[2])
            o->dir = ((s + 2));
        else if ((((*i) + 1) < argc))
            o->dir = argv[(++(*i))];
        return true;
    }
    // f は *i を進めるので、字の並びは呼ぶ前の s から読む
    for (const char *c = (s + (s[0] == '-')); (*c); (c++))
        if ((!tar_letter(o, (*c), argc, argv, i, io)))
            return false;
    return true;
}

// -C dir: パスはそのフォルダから
static int tar_create_in(tar_opt_t *o, const char *a, io_t *io) {
    char *base = (char *)sh_alloc(SH_PATH);
    if (((!base) || (!sh_resolve(o->dir, base, SH_PATH)))) {
        sh_free(base);
        io_eprintf(io, "tar: %s: bad path\n", o->dir);
        return 1;
    }
    char **p2 = (char **)sh_alloc(((size_t)o->nr * sizeof(char *)));
    char (*b2)[SH_PATH] =
        (char (*)[SH_PATH])sh_alloc(((size_t)o->nr * SH_PATH));
    if (((!p2) || (!b2))) {
        sh_free(base);
        sh_free(p2);
        sh_free(b2);
        io_eprintf(io, "tar: not enough memory\n");
        return 1;
    }
    for (int k = 0; (k < o->nr); (k++)) {
        snprintf(b2[k], SH_PATH, "%s/%s", base, o->rest[k]);
        p2[k] = b2[k];
    }
    const bool aut = ((o->comp == 0xFFu));
    const int r = create(io, "tar", a, (aut ? SGX_ARC_AUTO : SGX_ARC_TAR),
                         (aut ? SGX_ARC_AUTO : o->comp), o->level, p2, o->nr,
                         (!o->verbose));
    sh_free(base);
    sh_free(p2);
    sh_free(b2);
    return r;
}

// 読んだ印のとおりに一覧・展開・作成をする
static int tar_run(tar_opt_t *o, io_t *io) {
    char a[SH_PATH], d[SH_PATH];
    if ((!sh_resolve(o->file, a, SH_PATH))) {
        io_eprintf(io, "tar: %s: bad path\n", o->file);
        return 1;
    }
    if ((o->mode == 't'))
        return list_archive(io, "tar", a, o->verbose);
    if ((o->mode == 'x')) {
        if ((!sh_resolve((o->dir ? o->dir : "."), d, SH_PATH))) {
            io_eprintf(io, "tar: %s: bad path\n", o->dir);
            return 1;
        }
        return extract(io, "tar", a, d, o->rest, o->nr, false, (!o->verbose));
    }
    if ((!o->nr)) {
        io_eprintf(io, "tar: refusing to create an empty archive\n");
        return 1;
    }
    if (o->dir)
        return tar_create_in(o, a, io);
    if ((o->comp == 0xFFu))
        return create(io, "tar", a, SGX_ARC_AUTO, SGX_ARC_AUTO, o->level,
                      o->rest, o->nr, (!o->verbose)); // 名前から（.tar.gz など）
    return create(io, "tar", a, SGX_ARC_TAR, o->comp, o->level, o->rest, o->nr,
                  (!o->verbose));
}

int c_tar(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "tar")))
        return 1;
    tar_opt_t o;
    memset((&o), 0, sizeof o);
    o.comp = 0xFFu;
    o.level = 6;
    for (int i = 1; (i < argc); (i++))
        if ((!tar_arg((&o), argc, argv, (&i), io)))
            return 1;
    if (((!o.mode) || (!o.file))) {
        io_eprintf(io, "usage: tar -c|-x|-t [-z|-j|-J|--lzma] [-v] -f archive "
                       "[-C dir] [path...]\n");
        return 1;
    }
    return tar_run((&o), io);
}
