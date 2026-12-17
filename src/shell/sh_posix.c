// sgsh の POSIX 互換ビルトインコマンド群（2026-12-14）
// command / getopts / hash / kill / read / test ([) / umask
#include "sh_int.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb)
            return false;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

// ---- umask ----
// FAT 系（FAT12/16/32・exFAT 等）ではファイル操作へ適用しない。
// 将来 UFS や ext4 等をサポートした際に sh_umask() を参照して権限へ反映する。
static uint16_t g_umask = 0022u;

uint16_t sh_umask(void) {
    return g_umask;
}

static void format_rwx(unsigned perm, char out[4]) {
    unsigned n = 0;
    if (perm & 4u)
        out[n++] = 'r';
    if (perm & 2u)
        out[n++] = 'w';
    if (perm & 1u)
        out[n++] = 'x';
    out[n] = '\0';
}

int c_umask(int argc, char **argv, io_t *io) {
    bool symbolic = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (strcmp(argv[i], "-S") == 0) {
            symbolic = true;
            i++;
        } else {
            io_eprintf(io, "usage: umask [-S] [mode]\n");
            return 1;
        }
    }
    if (i >= argc) {
        if (symbolic) {
            unsigned allow = (~g_umask) & 0777u;
            char su[4], sg[4], so[4];
            format_rwx((allow >> 6) & 7u, su);
            format_rwx((allow >> 3) & 7u, sg);
            format_rwx(allow & 7u, so);
            io_printf(io, "u=%s,g=%s,o=%s\n", su, sg, so);
        } else {
            io_printf(io, "%04o\n", (unsigned)g_umask);
        }
        return 0;
    }
    const char *s = argv[i];
    if (!s[0]) {
        io_eprintf(io, "umask: invalid mode\n");
        return 1;
    }
    unsigned val = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '7') {
            io_eprintf(io, "umask: invalid octal mode: %s\n", s);
            return 1;
        }
        val = (val << 3) | (unsigned)(*p - '0');
    }
    if (val > 0777u) {
        io_eprintf(io, "umask: mode out of range: %s\n", s);
        return 1;
    }
    g_umask = (uint16_t)val;
    return 0;
}

// ---- hash ----
#define SH_HASH_MAX 32u
typedef struct {
    bool used;
    char name[32];
    char path[SH_PATH];
    uint32_t hits;
} sh_hash_ent_t;

static sh_hash_ent_t *g_hash;

static void hash_clear(void) {
    if (g_hash)
        memset(g_hash, 0, sizeof(sh_hash_ent_t) * SH_HASH_MAX);
}

static void hash_put(const char *name, const char *path) {
    if (!g_hash) {
        g_hash = (sh_hash_ent_t *)sh_alloc(sizeof(sh_hash_ent_t) * SH_HASH_MAX);
        if (!g_hash)
            return;
        memset(g_hash, 0, sizeof(sh_hash_ent_t) * SH_HASH_MAX);
    }
    int free_slot = -1;
    for (unsigned i = 0; i < SH_HASH_MAX; i++) {
        if (g_hash[i].used && strcmp(g_hash[i].name, name) == 0) {
            snprintf(g_hash[i].path, sizeof g_hash[i].path, "%s", path);
            g_hash[i].hits++;
            return;
        }
        if (!g_hash[i].used && free_slot < 0)
            free_slot = (int)i;
    }
    if (free_slot >= 0) {
        g_hash[free_slot].used = true;
        snprintf(g_hash[free_slot].name, sizeof g_hash[free_slot].name, "%.31s",
                 name);
        snprintf(g_hash[free_slot].path, sizeof g_hash[free_slot].path, "%s",
                 path);
        g_hash[free_slot].hits = 0;
    }
}

int c_hash(int argc, char **argv, io_t *io) {
    int i = 1;
    bool cleared = false;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (strcmp(argv[i], "-r") == 0) {
            hash_clear();
            cleared = true;
            i++;
        } else {
            io_eprintf(io, "usage: hash [-r] [name...]\n");
            return 1;
        }
    }
    if (i >= argc) {
        if (cleared)
            return 0;
        unsigned cnt = 0;
        for (unsigned k = 0; g_hash && k < SH_HASH_MAX; k++) {
            if (!g_hash[k].used)
                continue;
            if (cnt == 0)
                io_puts(io, "hits\tcommand\n");
            io_printf(io, "%4lu\t%s\n", (unsigned long)g_hash[k].hits,
                      g_hash[k].path);
            cnt++;
        }
        if (cnt == 0)
            io_puts(io, "hash: hash table empty\n");
        return 0;
    }
    int rc = 0;
    for (; i < argc; i++) {
        if (sh_find_cmd(argv[i]))
            continue;
        char abs[SH_PATH];
        if (sh_find_path(argv[i], abs, sizeof abs)) {
            hash_put(argv[i], abs);
        } else {
            io_eprintf(io, "hash: %s: not found\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

// ---- kill ----
// 内部ジョブ制御（ends / suspend / bg）への POSIX 互換インタフェース
int c_kill(int argc, char **argv, io_t *io) {
    int i = 1;
    int act = 0; // 0 = term, 1 = force, 2 = stop, 3 = cont
    if (i < argc && strcmp(argv[i], "-l") == 0) {
        io_puts(io, "1) HUP  2) INT  3) QUIT  9) KILL  15) TERM  18) CONT  19) STOP  20) TSTP\n");
        return 0;
    }
    if (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        const char *sig = argv[i] + 1;
        if (strcmp(sig, "s") == 0) {
            if (i + 1 >= argc) {
                io_eprintf(io, "usage: kill [-s SIG | -SIG | -l] job_id | %%job_id ...\n");
                return 1;
            }
            sig = argv[i + 1];
            i += 2;
        } else {
            i++;
        }
        if (eq_ci(sig, "9") || eq_ci(sig, "KILL") || eq_ci(sig, "SIGKILL") ||
            eq_ci(sig, "f")) {
            act = 1;
        } else if (eq_ci(sig, "19") || eq_ci(sig, "20") || eq_ci(sig, "STOP") ||
                   eq_ci(sig, "SIGSTOP") || eq_ci(sig, "TSTP") ||
                   eq_ci(sig, "SIGTSTP")) {
            act = 2;
        } else if (eq_ci(sig, "18") || eq_ci(sig, "CONT") ||
                   eq_ci(sig, "SIGCONT")) {
            act = 3;
        } else if (eq_ci(sig, "15") || eq_ci(sig, "TERM") ||
                   eq_ci(sig, "SIGTERM") || eq_ci(sig, "2") ||
                   eq_ci(sig, "INT") || eq_ci(sig, "SIGINT") ||
                   eq_ci(sig, "1") || eq_ci(sig, "HUP") ||
                   eq_ci(sig, "SIGHUP") || eq_ci(sig, "3") ||
                   eq_ci(sig, "QUIT") || eq_ci(sig, "SIGQUIT")) {
            act = 0;
        } else {
            io_eprintf(io, "kill: unknown signal: %s\n", sig);
            return 1;
        }
    }
    if (i >= argc) {
        io_eprintf(io, "usage: kill [-s SIG | -SIG | -l] job_id | %%job_id ...\n");
        return 1;
    }
    int rc = 0;
    for (; i < argc; i++) {
        int r = 0;
        if (act == 2)
            r = sh_job_suspend(argv[i], io);
        else if (act == 3)
            r = sh_job_bg(argv[i], io);
        else
            r = sh_job_ends(argv[i], (act == 1), io);
        if (r != 0)
            rc = 1;
    }
    return rc;
}

// ---- command ----
// エイリアスをバイパスして組み込みまたは外部コマンドを実行・検索する
int c_command(int argc, char **argv, io_t *io) {
    bool opt_v = false, opt_V = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'p') {
                /* 既定パス検索（現状の sh_find_path と同じ） */
            } else if (*o == 'v') {
                opt_v = true;
                opt_V = false;
            } else if (*o == 'V') {
                opt_V = true;
                opt_v = false;
            } else {
                io_eprintf(io, "usage: command [-p] [-v|-V] name [args...]\n");
                return 2;
            }
        }
        i++;
    }
    if (i >= argc) {
        io_eprintf(io, "usage: command [-p] [-v|-V] name [args...]\n");
        return 2;
    }
    const char *name = argv[i];
    if (opt_v || opt_V) {
        const char *al = sh_alias_get(name);
        const sh_cmd_t *bi = sh_find_cmd(name);
        char abs[SH_PATH];
        bool ext = (!bi) && sh_find_path(name, abs, sizeof abs);
        if (opt_v) {
            if (bi) {
                io_printf(io, "%s\n", name);
                return 0;
            }
            if (al) {
                io_printf(io, "alias %s='%s'\n", name, al);
                return 0;
            }
            if (ext) {
                io_printf(io, "%s\n", abs);
                return 0;
            }
            return 1;
        }
        if (al) {
            io_printf(io, "%s is aliased to `%s'\n", name, al);
            return 0;
        }
        if (bi) {
            io_printf(io, "%s is a shell builtin\n", name);
            return 0;
        }
        if (ext) {
            io_printf(io, "%s is %s\n", name, abs);
            return 0;
        }
        io_eprintf(io, "command: %s: not found\n", name);
        return 1;
    }
    const sh_cmd_t *bi = sh_find_cmd(name);
    if (bi) {
        return bi->fn(argc - i, argv + i, io);
    }
    return sh_launch_argv(SH_LAUNCH_FG, argc - i, argv + i, io);
}

// ---- read ----
static bool is_ifs(char c, const char *ifs) {
    for (const char *p = ifs; *p; p++) {
        if (*p == c)
            return true;
    }
    return false;
}

int c_read(int argc, char **argv, io_t *io) {
    bool raw = false;
    const char *prompt = NULL;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (strcmp(argv[i], "-r") == 0) {
            raw = true;
            i++;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            prompt = argv[i + 1];
            i += 2;
        } else {
            io_eprintf(io, "usage: read [-r] [-p prompt] [var...]\n");
            return 1;
        }
    }

    sbuf_t line = {0};
    bool ok = false;
    if (io->in == NULL) {
        char b[512];
        int n = edit_line(prompt ? prompt : "", b, sizeof b, false);
        if (n >= 0) {
            sb_add(&line, b, (uint32_t)n);
            ok = true;
        }
    } else {
        ok = io_getline(io, &line);
    }
    if (!ok) {
        sb_free(&line);
        return 1;
    }

    // -r でないときはバックスラッシュエスケープを解除
    sbuf_t clean = {0};
    const char *src = sb_str(&line);
    if (raw) {
        sb_adds(&clean, src);
    } else {
        for (const char *p = src; *p; p++) {
            if (*p == '\\' && p[1])
                p++;
            sb_addc(&clean, *p);
        }
    }
    sb_free(&line);

    const char *s = sb_str(&clean);
    int nvars = argc - i;
    if (nvars <= 0) {
        sh_setvar1("REPLY", s);
        sb_free(&clean);
        return 0;
    }

    const char *ifs = sh_getvar("IFS");
    if (!ifs || !ifs[0])
        ifs = " \t";

    const char *p = s;
    for (int v = 0; v < nvars; v++) {
        while (*p && is_ifs(*p, ifs))
            p++;
        if (v == nvars - 1) {
            // 最後の変数には残りの行（末尾の IFS を除いたもの）を代入
            size_t rem = strlen(p);
            while (rem > 0 && is_ifs(p[rem - 1], ifs))
                rem--;
            char *tmp = sh_strndup(p, rem);
            sh_setvar1(argv[i + v], tmp ? tmp : "");
            sh_free(tmp);
        } else {
            const char *st = p;
            while (*p && !is_ifs(*p, ifs))
                p++;
            char *tmp = sh_strndup(st, (size_t)(p - st));
            sh_setvar1(argv[i + v], tmp ? tmp : "");
            sh_free(tmp);
        }
    }
    sb_free(&clean);
    return 0;
}

// ---- test / [ ----
typedef struct {
    char **v;
    int n;
    int pos;
    bool err;
    io_t *io;
} tparse_t;

static bool tp_parse_num(const char *s, long long *out) {
    if (!s || !s[0])
        return false;
    while (*s == ' ' || *s == '\t')
        s++;
    char *e = NULL;
    long long v = strtoll(s, &e, 10);
    if (e == s)
        return false;
    while (*e == ' ' || *e == '\t')
        e++;
    if (*e != '\0')
        return false;
    *out = v;
    return true;
}

static bool tp_file_op(const char *op, const char *path) {
    char abs[SH_PATH];
    if (!sh_resolve(path, abs, sizeof abs))
        return false;
    sgx_stat_t st;
    bool exists = sh_stat(abs, &st);
    if (strcmp(op, "-e") == 0 || strcmp(op, "-r") == 0)
        return exists;
    if (strcmp(op, "-d") == 0)
        return exists && st.is_dir;
    if (strcmp(op, "-f") == 0)
        return exists && !st.is_dir;
    if (strcmp(op, "-s") == 0)
        return exists && !st.is_dir && st.size > 0u;
    if (strcmp(op, "-w") == 0)
        return exists && SA->writable(abs);
    if (strcmp(op, "-x") == 0) {
        if (!exists)
            return false;
        if (st.is_dir)
            return true;
        const char *dot = strrchr(abs, '.');
        if (!dot)
            return false;
        return eq_ci(dot, ".sgx") || eq_ci(dot, ".rb") || eq_ci(dot, ".mrb") ||
               eq_ci(dot, ".py") || eq_ci(dot, ".bas") || eq_ci(dot, ".sgb");
    }
    return false;
}

static bool tp_or(tparse_t *T);

static bool tp_primary(tparse_t *T) {
    if (T->pos >= T->n)
        return false;
    const char *a = T->v[T->pos];
    if (strcmp(a, "!") == 0) {
        T->pos++;
        return !tp_primary(T);
    }
    if (strcmp(a, "(") == 0) {
        T->pos++;
        bool v = tp_or(T);
        if (T->pos < T->n && strcmp(T->v[T->pos], ")") == 0) {
            T->pos++;
        } else {
            io_eprintf(T->io, "test: missing ')'\n");
            T->err = true;
        }
        return v;
    }
    // 二項演算子の先読み
    if (T->pos + 2 < T->n) {
        const char *op = T->v[T->pos + 1];
        const char *b = T->v[T->pos + 2];
        if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) {
            T->pos += 3;
            return strcmp(a, b) == 0;
        }
        if (strcmp(op, "!=") == 0) {
            T->pos += 3;
            return strcmp(a, b) != 0;
        }
        if (strcmp(op, "-eq") == 0 || strcmp(op, "-ne") == 0 ||
            strcmp(op, "-lt") == 0 || strcmp(op, "-le") == 0 ||
            strcmp(op, "-gt") == 0 || strcmp(op, "-ge") == 0) {
            T->pos += 3;
            long long na = 0, nb = 0;
            if (!tp_parse_num(a, &na) || !tp_parse_num(b, &nb)) {
                io_eprintf(T->io, "test: integer expression expected\n");
                T->err = true;
                return false;
            }
            if (strcmp(op, "-eq") == 0)
                return na == nb;
            if (strcmp(op, "-ne") == 0)
                return na != nb;
            if (strcmp(op, "-lt") == 0)
                return na < nb;
            if (strcmp(op, "-le") == 0)
                return na <= nb;
            if (strcmp(op, "-gt") == 0)
                return na > nb;
            return na >= nb;
        }
    }
    // 単項演算子
    if (T->pos + 1 < T->n && a[0] == '-' && a[1] != '\0' && a[2] == '\0') {
        const char *arg = T->v[T->pos + 1];
        if (a[1] == 'z') {
            T->pos += 2;
            return arg[0] == '\0';
        }
        if (a[1] == 'n') {
            T->pos += 2;
            return arg[0] != '\0';
        }
        if (a[1] == 'e' || a[1] == 'f' || a[1] == 'd' || a[1] == 's' ||
            a[1] == 'r' || a[1] == 'w' || a[1] == 'x') {
            T->pos += 2;
            return tp_file_op(a, arg);
        }
    }
    T->pos++;
    return a[0] != '\0';
}

static bool tp_and(tparse_t *T) {
    bool v = tp_primary(T);
    while (!T->err && T->pos < T->n && strcmp(T->v[T->pos], "-a") == 0) {
        T->pos++;
        bool r = tp_primary(T);
        v = v && r;
    }
    return v;
}

static bool tp_or(tparse_t *T) {
    bool v = tp_and(T);
    while (!T->err && T->pos < T->n && strcmp(T->v[T->pos], "-o") == 0) {
        T->pos++;
        bool r = tp_and(T);
        v = v || r;
    }
    return v;
}

int c_test(int argc, char **argv, io_t *io) {
    int end = argc;
    if (strcmp(argv[0], "[") == 0) {
        if (argc < 2 || strcmp(argv[argc - 1], "]") != 0) {
            io_eprintf(io, "[: missing ']'\n");
            return 2;
        }
        end = argc - 1;
    }
    if (end <= 1)
        return 1;
    tparse_t T = {argv + 1, end - 1, 0, false, io};
    bool res = tp_or(&T);
    if (T.err)
        return 2;
    if (T.pos < T.n) {
        io_eprintf(io, "test: unexpected argument: %s\n", T.v[T.pos]);
        return 2;
    }
    return res ? 0 : 1;
}

// ---- getopts ----
static int g_getopts_last_ind = 1;
static unsigned g_getopts_chpos = 0;

void sh_posix_reset(void) {
    g_hash = NULL;
    g_getopts_last_ind = 1;
    g_getopts_chpos = 0;
}

int c_getopts(int argc, char **argv, io_t *io) {
    if (argc < 3) {
        io_eprintf(io, "usage: getopts optstring name [args...]\n");
        return 2;
    }
    const char *optstr = argv[1];
    const char *vname = argv[2];
    bool silent = (optstr[0] == ':');

    const char *ind_s = sh_getvar("OPTIND");
    int optind = (ind_s && ind_s[0]) ? atoi(ind_s) : 1;
    if (optind < 1) {
        optind = 1;
        g_getopts_chpos = 0;
    }
    if (optind != g_getopts_last_ind) {
        g_getopts_chpos = 0;
    }

    // 対象引数リスト（明示指定がなければ $argv を空白分割）
    char *owned_buf = NULL;
    char *split_v[64];
    char **av = NULL;
    int ac = 0;
    if (argc > 3) {
        av = argv + 3;
        ac = argc - 3;
    } else {
        const char *av_s = sh_getvar("argv");
        if (av_s && av_s[0]) {
            owned_buf = sh_strdup(av_s);
            if (owned_buf) {
                char *p = owned_buf;
                while (*p && ac < 64) {
                    while (*p == ' ' || *p == '\t')
                        p++;
                    if (!*p)
                        break;
                    split_v[ac++] = p;
                    while (*p && *p != ' ' && *p != '\t')
                        p++;
                    if (*p)
                        *p++ = '\0';
                }
            }
        }
        av = split_v;
    }

    int rc = 1;
    if (optind > ac) {
        sh_setvar1(vname, "?");
        sh_unsetvar("OPTARG");
        goto done;
    }

    const char *cur = av[optind - 1];
    if (cur[0] != '-' || cur[1] == '\0') {
        sh_setvar1(vname, "?");
        sh_unsetvar("OPTARG");
        goto done;
    }
    if (strcmp(cur, "--") == 0) {
        optind++;
        g_getopts_chpos = 0;
        char ib[16];
        snprintf(ib, sizeof ib, "%d", optind);
        sh_setvar1("OPTIND", ib);
        g_getopts_last_ind = optind;
        sh_setvar1(vname, "?");
        sh_unsetvar("OPTARG");
        goto done;
    }

    if (g_getopts_chpos == 0)
        g_getopts_chpos = 1;
    char ch = cur[g_getopts_chpos];
    if (ch == '\0') {
        optind++;
        g_getopts_chpos = 0;
        char ib[16];
        snprintf(ib, sizeof ib, "%d", optind);
        sh_setvar1("OPTIND", ib);
        g_getopts_last_ind = optind;
        sh_setvar1(vname, "?");
        sh_unsetvar("OPTARG");
        goto done;
    }

    const char *spec = strchr(silent ? (optstr + 1) : optstr, ch);
    char chs[2] = {ch, '\0'};
    if (!spec || ch == ':') {
        g_getopts_chpos++;
        if (cur[g_getopts_chpos] == '\0') {
            optind++;
            g_getopts_chpos = 0;
        }
        char ib[16];
        snprintf(ib, sizeof ib, "%d", optind);
        sh_setvar1("OPTIND", ib);
        g_getopts_last_ind = optind;
        sh_setvar1(vname, "?");
        if (silent) {
            sh_setvar1("OPTARG", chs);
        } else {
            sh_unsetvar("OPTARG");
            io_eprintf(io, "getopts: illegal option -- %c\n", ch);
        }
        rc = 0;
        goto done;
    }

    if (spec[1] == ':') {
        const char *val = NULL;
        if (cur[g_getopts_chpos + 1] != '\0') {
            val = cur + g_getopts_chpos + 1;
            optind++;
            g_getopts_chpos = 0;
        } else if (optind < ac) {
            val = av[optind];
            optind += 2;
            g_getopts_chpos = 0;
        } else {
            optind++;
            g_getopts_chpos = 0;
            char ib[16];
            snprintf(ib, sizeof ib, "%d", optind);
            sh_setvar1("OPTIND", ib);
            g_getopts_last_ind = optind;
            if (silent) {
                sh_setvar1(vname, ":");
                sh_setvar1("OPTARG", chs);
            } else {
                sh_setvar1(vname, "?");
                sh_unsetvar("OPTARG");
                io_eprintf(io, "getopts: option requires an argument -- %c\n", ch);
            }
            rc = 0;
            goto done;
        }
        char ib[16];
        snprintf(ib, sizeof ib, "%d", optind);
        sh_setvar1("OPTIND", ib);
        g_getopts_last_ind = optind;
        sh_setvar1(vname, chs);
        sh_setvar1("OPTARG", val);
        rc = 0;
    } else {
        g_getopts_chpos++;
        if (cur[g_getopts_chpos] == '\0') {
            optind++;
            g_getopts_chpos = 0;
        }
        char ib[16];
        snprintf(ib, sizeof ib, "%d", optind);
        sh_setvar1("OPTIND", ib);
        g_getopts_last_ind = optind;
        sh_setvar1(vname, chs);
        sh_unsetvar("OPTARG");
        rc = 0;
    }

done: ;
    sh_free(owned_buf);
    return rc;
}
