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
int c_compress1(int argc, char **argv, io_t *io) {
    const one_t *k = NULL;
    for (unsigned i = 0; (i < (sizeof ONE / sizeof ONE[0])); (i++))
        if ((!strcmp(argv[0], ONE[i].name)))
            k = (&ONE[i]);
    if (((!k) || (!need_abi(io, argv[0]))))
        return 1;
    bool dec = k->dec, keep = false, force = false, verbose = false;
    int level = 6, i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if ((!strcmp(argv[i], "--"))) {
            i++;
            break;
        }
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if (((*o) == 'd'))
                dec = true;
            else if (((*o) == 'k'))
                keep = true;
            else if (((*o) == 'f'))
                force = true;
            else if (((*o) == 'v'))
                verbose = true;
            else if ((((*o) >= '0') && ((*o) <= '9')))
                level = (((*o) - '0'));
            else {
                io_eprintf(
                    io,
                    "usage: %s [-d] [-k] [-f] [-v] [-1..-9] file...  (-c is not supported)\n",
                    argv[0]);
                return 1;
            }
        }
    }
    if ((i >= argc)) {
        io_eprintf(io, "%s: no file (reading stdin is not supported)\n",
                   argv[0]);
        return 1;
    }
    int st = 0;
    for (; ((i < argc) && (!sh_intr())); (i++)) {
        char in[SH_PATH], out[SH_PATH];
        if ((!sh_resolve(argv[i], in, SH_PATH))) {
            io_eprintf(io, "%s: %s: bad path\n", argv[0], argv[i]);
            st = 1;
            continue;
        }
        sgx_stat_t s;
        if ((!sh_stat(in, (&s)))) {
            io_eprintf(io, "%s: %s: No such file or directory\n", argv[0],
                       argv[i]);
            st = 1;
            continue;
        }
        if (s.is_dir) {
            io_eprintf(io, "%s: %s: is a directory (use tar)\n", argv[0],
                       argv[i]);
            st = 1;
            continue;
        }
        if (dec) {
            const size_t n = strlen(in);
            if (ends_with(in, k->ext)) {
                snprintf(out, sizeof out, "%.*s", (int)(n - strlen(k->ext)),
                         in);
            } else if (((k->fmt == SGX_ARC_GZIP) && ends_with(in, ".tgz")))
                snprintf(out, sizeof out, "%.*s.tar", (int)(n - 4u), in);
            else if (((k->fmt == SGX_ARC_BZIP2) && ends_with(in, ".tbz2")))
                snprintf(out, sizeof out, "%.*s.tar", (int)(n - 5u), in);
            else if (((k->fmt == SGX_ARC_XZ) && ends_with(in, ".txz")))
                snprintf(out, sizeof out, "%.*s.tar", (int)(n - 4u), in);
            else {
                io_eprintf(io, "%s: %s: unknown suffix -- ignored\n", argv[0],
                           argv[i]);
                st = 1;
                continue;
            }
        } else {
            if (ends_with(in, k->ext)) {
                io_eprintf(io, "%s: %s already has %s suffix -- unchanged\n",
                           argv[0], argv[i], k->ext);
                st = 1;
                continue;
            }
            if (((strlen(in) + strlen(k->ext)) >= sizeof out)) {
                io_eprintf(io, "%s: %s: name too long\n", argv[0], argv[i]);
                st = 1;
                continue;
            }
            snprintf(out, sizeof out, "%s%s", in, k->ext);
        }
        sgx_stat_t o;
        if (((!force) && sh_stat(out, (&o)))) {
            io_eprintf(io, "%s: %s already exists (use -f)\n", argv[0], out);
            st = 1;
            continue;
        }
        const uint32_t t0 = SA->ms();
        const int e =
            SA->arc_file((dec ? SGX_ARC_DECOMPRESS : SGX_ARC_COMPRESS),
                         (dec ? SGX_ARC_AUTO : k->fmt), level, in, out, (&CB));
        if (e) {
            io_eprintf(io, "%s: %s: %s\n", argv[0], argv[i], arc_msg(e));
            st = 1;
            continue;
        }
        if (verbose) {
            sgx_stat_t a;
            sh_stat(out, (&a));
            const uint32_t big = ((dec ? a.size : s.size)),
                           small = ((dec ? s.size : a.size));
            io_printf(
                io, "%s: %lu -> %lu bytes (%u%%), %u.%03u s\n", argv[i],
                (unsigned long)s.size, (unsigned long)a.size,
                (big ? (unsigned)(100u -
                                  (uint32_t)(((uint64_t)small * 100u) / big))
                     : 0u),
                (unsigned)((SA->ms() - t0) / 1000u),
                (unsigned)((SA->ms() - t0) % 1000u));
        }
        if ((!keep)) {
            const int r = SA->remove(in);
            if (r)
                io_eprintf(io, "%s: cannot remove %s: %s\n", argv[0], argv[i],
                           sh_strerror(r));
        }
    }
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
int c_zip(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "zip")))
        return 1;
    int i = 1, level = 6;
    unsigned method = SGX_ARC_DEFLATE;
    bool quiet = false;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if (((!strcmp(argv[i], "-Z")) && ((i + 1) < argc))) {
            const char *m = argv[(++i)];
            method = (((!strcmp(m, "store"))
                           ? SGX_ARC_STORE
                           : ((!strcmp(m, "deflate"))
                                  ? SGX_ARC_DEFLATE
                                  : ((!strcmp(m, "bzip2"))
                                         ? SGX_ARC_BZIP2
                                         : ((!strcmp(m, "lzma")) ? SGX_ARC_LZMA
                                                                 : 99u)))));
            if ((method == 99u)) {
                io_eprintf(
                    io, "zip: -Z %s: use store, deflate, bzip2 or lzma\n", m);
                return 1;
            }
            continue;
        }
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if ((((*o) == 'r') || ((*o) == 'y')))
                continue; // フォルダはいつも中身ごと
            if (((*o) == 'q'))
                quiet = true;
            else if ((((*o) >= '0') && ((*o) <= '9'))) {
                level = (((*o) - '0'));
                if ((level == 0))
                    method = SGX_ARC_STORE;
            } else {
                io_eprintf(
                    io,
                    "usage: zip [-r] [-q] [-0..-9] [-Z store|deflate|bzip2|lzma] archive[.zip] path...\n");
                return 1;
            }
        }
    }
    if (((argc - i) < 2)) {
        io_eprintf(
            io,
            "usage: zip [-r] [-q] [-0..-9] [-Z store|deflate|bzip2|lzma] archive[.zip] path...\n");
        return 1;
    }
    char a[SH_PATH], name[SH_PATH];
    snprintf(
        name, sizeof name, "%s%s", argv[i],
        (strchr((strrchr(argv[i], '/') ? strrchr(argv[i], '/') : argv[i]), '.')
             ? ""
             : ".zip"));
    if ((!sh_resolve(name, a, SH_PATH))) {
        io_eprintf(io, "zip: %s: bad path\n", argv[i]);
        return 1;
    }
    return create(io, "zip", a, SGX_ARC_ZIP, method, level, ((argv + i) + 1),
                  ((argc - i) - 1), quiet);
}
int c_unzip(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "unzip")))
        return 1;
    int i = 1;
    bool list = false, quiet = false, flat = false;
    const char *dest = NULL;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if (((!strcmp(argv[i], "-d")) && ((i + 1) < argc))) {
            dest = argv[(++i)];
            continue;
        }
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if ((((*o) == 'l') || ((*o) == 'v')))
                list = true;
            else if (((*o) == 'q'))
                quiet = true;
            else if (((*o) == 'j'))
                flat = true;
            else if ((((*o) == 'o') || ((*o) == 'n')))
                continue;
            else {
                io_eprintf(
                    io,
                    "usage: unzip [-l] [-q] [-j] [-o] [-d dir] archive [name...]\n");
                return 1;
            }
        }
    }
    if ((i >= argc)) {
        io_eprintf(
            io,
            "usage: unzip [-l] [-q] [-j] [-o] [-d dir] archive [name...]\n");
        return 1;
    }
    char a[SH_PATH], d[SH_PATH];
    if ((!sh_resolve(argv[i], a, SH_PATH))) {
        io_eprintf(io, "unzip: %s: bad path\n", argv[i]);
        return 1;
    }
    if (list)
        return list_archive(io, "unzip", a, true);
    if ((!sh_resolve((dest ? dest : "."), d, SH_PATH))) {
        io_eprintf(io, "unzip: %s: bad path\n", dest);
        return 1;
    }
    return extract(io, "unzip", a, d, ((argv + i) + 1), ((argc - i) - 1), flat,
                   quiet);
}

// ---- 7z（7-Zip の形: 7z a / x / e / l） ----
int c_7z(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "7z")))
        return 1;
    if ((argc < 3)) {
        io_eprintf(
            io,
            "usage: 7z a archive.7z path... | 7z x archive [-oDIR] [name...] | 7z e archive [-oDIR] | 7z l archive  (-mx=N: level)\n");
        return 1;
    }
    const char *cmd = argv[1], *dest = NULL;
    int level = 6;
    char *rest[256];
    int nr = 0;
    for (int i = 2; (i < argc); (i++)) {
        if ((!strncmp(argv[i], "-o", 2)))
            dest = ((argv[i] + 2));
        else if (((!strncmp(argv[i], "-mx=", 4)) ||
                  (!strncmp(argv[i], "-mx", 3))))
            level = atoi((argv[i] + ((argv[i][3] == '=') ? 4 : 3)));
        else if (((!strcmp(argv[i], "-y")) || (!strcmp(argv[i], "-r"))))
            continue;
        else if ((nr < 256))
            rest[(nr++)] = argv[i];
    }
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
    if ((!strcmp(cmd, "a"))) {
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
    io_eprintf(io, "7z: %s: unknown command (a, x, e, l)\n", cmd);
    return 1;
}

// ---- tar（GNU tar の形） ----
int c_tar(int argc, char **argv, io_t *io) {
    if ((!need_abi(io, "tar")))
        return 1;
    char mode = 0;
    bool verbose = false;
    unsigned comp = 0xFFu;
    const char *file = NULL, *dir = NULL;
    int level = 6;
    char *rest[256];
    int nr = 0;
    for (int i = 1; (i < argc); (i++)) {
        const char *s = argv[i];
        if ((!strcmp(s, "--lzma"))) {
            comp = SGX_ARC_LZMA;
            continue;
        }
        if ((!strcmp(s, "--gzip"))) {
            comp = SGX_ARC_GZIP;
            continue;
        }
        if ((!strcmp(s, "--bzip2"))) {
            comp = SGX_ARC_BZIP2;
            continue;
        }
        if ((!strcmp(s, "--xz"))) {
            comp = SGX_ARC_XZ;
            continue;
        }
        if ((!strncmp(s, "--file=", 7))) {
            file = ((s + 7));
            continue;
        }
        if ((!strncmp(s, "--directory=", 12))) {
            dir = ((s + 12));
            continue;
        }
        const bool opt = (((s[0] == '-') ||
                           (((i == 1) && s[0]) && strchr("cxtzjJvf", s[0]))));
        if (((!opt) || (!strcmp(s, "-")))) {
            if ((nr < 256))
                rest[(nr++)] = argv[i];
            continue;
        }
        if (((s[0] == '-') && (s[1] == 'C'))) {
            if (s[2])
                dir = ((s + 2));
            else if (((i + 1) < argc))
                dir = argv[(++i)];
            continue;
        }
        for (const char *o = (s + (s[0] == '-')); (*o); (o++)) {
            switch ((*o)) {
            case 'c':
            case 'x':
            case 't':
                mode = (*o);
                break;
            case 'z':
                comp = SGX_ARC_GZIP;
                break;
            case 'j':
                comp = SGX_ARC_BZIP2;
                break;
            case 'J':
                comp = SGX_ARC_XZ;
                break;
            case 'v':
                verbose = true;
                break;
            case 'f':
                if (((i + 1) < argc))
                    file = argv[(++i)];
                break;
            case 'p':
            case 'o':
            case 'h':
                break;
            default:
                if ((((*o) >= '0') && ((*o) <= '9'))) {
                    level = (((*o) - '0'));
                    break;
                }
                io_eprintf(io, "tar: -%c: not supported\n", (*o));
                return 1;
            }
        }
    }
    if (((!mode) || (!file))) {
        io_eprintf(
            io,
            "usage: tar -c|-x|-t [-z|-j|-J|--lzma] [-v] -f archive [-C dir] [path...]\n");
        return 1;
    }
    char a[SH_PATH], d[SH_PATH];
    if ((!sh_resolve(file, a, SH_PATH))) {
        io_eprintf(io, "tar: %s: bad path\n", file);
        return 1;
    }
    if ((mode == 't'))
        return list_archive(io, "tar", a, verbose);
    if ((mode == 'x')) {
        if ((!sh_resolve((dir ? dir : "."), d, SH_PATH))) {
            io_eprintf(io, "tar: %s: bad path\n", dir);
            return 1;
        }
        return extract(io, "tar", a, d, rest, nr, false, (!verbose));
    }
    if ((!nr)) {
        io_eprintf(io, "tar: refusing to create an empty archive\n");
        return 1;
    }
    if (dir) { // -C dir: パスはそのフォルダから
        char *base = (char *)sh_alloc(SH_PATH);
        if (((!base) || (!sh_resolve(dir, base, SH_PATH)))) {
            sh_free(base);
            io_eprintf(io, "tar: %s: bad path\n", dir);
            return 1;
        }
        char **p2 = (char **)sh_alloc(((size_t)nr * sizeof(char *)));
        char (*b2)[SH_PATH] =
            (char (*)[SH_PATH])sh_alloc(((size_t)nr * SH_PATH));
        if (((!p2) || (!b2))) {
            sh_free(base);
            sh_free(p2);
            sh_free(b2);
            io_eprintf(io, "tar: not enough memory\n");
            return 1;
        }
        for (int k = 0; (k < nr); (k++)) {
            snprintf(b2[k], SH_PATH, "%s/%s", base, rest[k]);
            p2[k] = b2[k];
        }
        const int r = create(
            io, "tar", a, ((comp == 0xFFu) ? SGX_ARC_AUTO : SGX_ARC_TAR),
            ((comp == 0xFFu) ? SGX_ARC_AUTO : comp), level, p2, nr, (!verbose));
        sh_free(base);
        sh_free(p2);
        sh_free(b2);
        return r;
    }
    if ((comp == 0xFFu))
        return create(io, "tar", a, SGX_ARC_AUTO, SGX_ARC_AUTO, level, rest, nr,
                      (!verbose)); // 名前から（.tar.gz など）
    return create(io, "tar", a, SGX_ARC_TAR, comp, level, rest, nr, (!verbose));
}
