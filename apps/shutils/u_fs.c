// ファイル・ディレクトリ操作系 SGX コマンド群
// 2026-12-14: basename, dirname, realpath, cat, cp, mkdir, mv, rm, rmdir, touch, ls, du
#include "shutil.h"

#if defined(CMD_BASENAME)
static int run_basename(int argc, char **argv) {
    if (argc < 2) { su_err("usage: basename PATH [SUFFIX]\n"); return 1; }
    const char *p = argv[1];
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') n--;
    if (n == 1 && p[0] == '/') {
        su_puts("/\n");
        return 0;
    }
    size_t s = n;
    while (s > 0 && p[s - 1] != '/') s--;
    const char *base = p + s;
    size_t bl = n - s;
    if (argc >= 3) {
        size_t sl = strlen(argv[2]);
        if (sl > 0 && sl < bl && memcmp(base + bl - sl, argv[2], sl) == 0)
            bl -= sl;
    }
    su_out(base, (uint32_t)bl);
    su_puts("\n");
    return 0;
}
SU_MAIN(run_basename)

#elif defined(CMD_DIRNAME)
static int run_dirname(int argc, char **argv) {
    if (argc < 2) { su_err("usage: dirname PATH\n"); return 1; }
    const char *p = argv[1];
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') n--;
    while (n > 0 && p[n - 1] != '/') n--;
    while (n > 1 && p[n - 1] == '/') n--;
    if (n == 0) su_puts(".\n");
    else { su_out(p, (uint32_t)n); su_puts("\n"); }
    return 0;
}
SU_MAIN(run_dirname)

#elif defined(CMD_REALPATH)
static int run_realpath(int argc, char **argv) {
    if (argc < 2) { su_err("usage: realpath PATH...\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        char out[320];
        su_norm_path(argv[i], out, sizeof out);
        su_puts(out);
        su_puts("\n");
    }
    return 0;
}
SU_MAIN(run_realpath)

#elif defined(CMD_CAT)
static int run_cat(int argc, char **argv) {
    bool num = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        if (strcmp(argv[i], "-n") == 0) { num = true; i++; }
        else { su_err("usage: cat [-n] [FILE...]\n"); return 1; }
    }
    int rc = 0;
    uint32_t lno = 1;
    bool bol = true;
    int nf = (i < argc) ? (argc - i) : 1;
    for (int f = 0; f < nf && !su_stop(); f++) {
        const char *fn = (i < argc) ? argv[i + f] : "-";
        uint32_t len = 0;
        char *b = su_read_arg(fn, &len);
        if (!b) { su_err("cat: cannot open "); su_err(fn); su_err("\n"); rc = 1; continue; }
        if (!num) {
            su_out(b, len);
        } else {
            for (uint32_t k = 0; k < len; k++) {
                if (bol) {
                    char nb[16];
                    int nn = snprintf(nb, sizeof nb, "%6lu\t", (unsigned long)lno++);
                    if (nn > 0) su_out(nb, (uint32_t)nn);
                    bol = false;
                }
                su_out(&b[k], 1u);
                if (b[k] == '\n') bol = true;
            }
        }
        su_free(b);
    }
    return rc;
}
SU_MAIN(run_cat)

#elif defined(CMD_CP)
static bool cp_one(const char *src, const char *dst, bool rec, uint32_t depth) {
    if (depth > 32u || su_stop()) return false;
    su_stat_t st;
    if (!su_stat(src, &st)) { su_err("cp: cannot stat "); su_err(src); su_err("\n"); return false; }
    if (st.is_dir) {
        if (!rec) { su_err("cp: omitting directory "); su_err(src); su_err("\n"); return false; }
        su_mkdir(dst);
        su_list_t l = {0};
        if (!su_list_dir(src, &l)) return false;
        bool ok = true;
        for (uint32_t i = 0; i < l.n; i++) {
            char s2[320], d2[320];
            snprintf(s2, sizeof s2, "%s/%s", src, l.v[i].name);
            snprintf(d2, sizeof d2, "%s/%s", dst, l.v[i].name);
            if (!cp_one(s2, d2, true, depth + 1u)) ok = false;
        }
        su_list_free(&l);
        return ok;
    }
    uint32_t len = 0;
    char *b = su_read_file(src, &len);
    if (!b) { su_err("cp: cannot read "); su_err(src); su_err("\n"); return false; }
    bool ok = su_write_file(dst, b, len);
    if (!ok) { su_err("cp: cannot write "); su_err(dst); su_err("\n"); }
    su_free(b);
    return ok;
}
static int run_cp(int argc, char **argv) {
    bool rec = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "-R") == 0) { rec = true; i++; }
        else if (strcmp(argv[i], "-f") == 0) { i++; }
        else break;
    }
    if (argc - i < 2) { su_err("usage: cp [-r] SRC... DST\n"); return 1; }
    const char *dst = argv[argc - 1];
    su_stat_t dst_st;
    bool dst_is_dir = su_stat(dst, &dst_st) && dst_st.is_dir;
    if (argc - i > 2 && !dst_is_dir) { su_err("cp: target is not a directory\n"); return 1; }
    int rc = 0;
    for (; i < argc - 1; i++) {
        char out[320];
        if (dst_is_dir) {
            const char *bn = strrchr(argv[i], '/');
            bn = bn ? (bn + 1) : argv[i];
            snprintf(out, sizeof out, "%s/%s", dst, bn);
        } else {
            snprintf(out, sizeof out, "%s", dst);
        }
        if (!cp_one(argv[i], out, rec, 0u)) rc = 1;
    }
    return rc;
}
SU_MAIN(run_cp)

#elif defined(CMD_MKDIR)
static int run_mkdir(int argc, char **argv) {
    bool parents = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-p") == 0) { parents = true; i++; }
        else break;
    }
    if (i >= argc) { su_err("usage: mkdir [-p] DIR...\n"); return 1; }
    int rc = 0;
    for (; i < argc; i++) {
        if (!parents) {
            if (!su_mkdir(argv[i])) { su_err("mkdir: cannot create "); su_err(argv[i]); su_err("\n"); rc = 1; }
        } else {
            char buf[320];
            snprintf(buf, sizeof buf, "%s", argv[i]);
            for (char *p = buf; *p; p++) {
                if (*p == '/' && p != buf && p[-1] != ':') {
                    *p = '\0';
                    su_stat_t st;
                    if (!su_stat(buf, &st)) su_mkdir(buf);
                    *p = '/';
                }
            }
            su_stat_t st;
            if (!su_stat(buf, &st) && !su_mkdir(buf)) { su_err("mkdir: cannot create "); su_err(argv[i]); su_err("\n"); rc = 1; }
        }
    }
    return rc;
}
SU_MAIN(run_mkdir)

#elif defined(CMD_MV)
static int run_mv(int argc, char **argv) {
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) i++;
    if (argc - i < 2) { su_err("usage: mv SRC... DST\n"); return 1; }
    const char *dst = argv[argc - 1];
    su_stat_t dst_st;
    bool dst_is_dir = su_stat(dst, &dst_st) && dst_st.is_dir;
    int rc = 0;
    for (; i < argc - 1; i++) {
        char out[320];
        if (dst_is_dir) {
            const char *bn = strrchr(argv[i], '/');
            bn = bn ? (bn + 1) : argv[i];
            snprintf(out, sizeof out, "%s/%s", dst, bn);
        } else {
            snprintf(out, sizeof out, "%s", dst);
        }
        if (!su_rename(argv[i], out)) { su_err("mv: cannot move "); su_err(argv[i]); su_err("\n"); rc = 1; }
    }
    return rc;
}
SU_MAIN(run_mv)

#elif defined(CMD_RM)
static bool rm_one(const char *path, bool rec, bool force, uint32_t depth) {
    if (depth > 32u || su_stop()) return false;
    su_stat_t st;
    if (!su_stat(path, &st)) {
        if (!force) { su_err("rm: cannot remove "); su_err(path); su_err("\n"); return false; }
        return true;
    }
    if (st.is_dir) {
        if (!rec) { su_err("rm: is a directory: "); su_err(path); su_err("\n"); return false; }
        su_list_t l = {0};
        if (su_list_dir(path, &l)) {
            for (uint32_t i = 0; i < l.n; i++) {
                char ch[320];
                snprintf(ch, sizeof ch, "%s/%s", path, l.v[i].name);
                rm_one(ch, true, force, depth + 1u);
            }
            su_list_free(&l);
        }
    }
    if (!su_remove(path) && !force) {
        su_err("rm: cannot remove "); su_err(path); su_err("\n");
        return false;
    }
    return true;
}
static int run_rm(int argc, char **argv) {
    bool rec = false, force = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'r' || *o == 'R') rec = true;
            else if (*o == 'f') force = true;
        }
        i++;
    }
    if (i >= argc) { if (force) return 0; su_err("usage: rm [-rf] FILE...\n"); return 1; }
    int rc = 0;
    for (; i < argc; i++) if (!rm_one(argv[i], rec, force, 0u)) rc = 1;
    return rc;
}
SU_MAIN(run_rm)

#elif defined(CMD_RMDIR)
static int run_rmdir(int argc, char **argv) {
    if (argc < 2) { su_err("usage: rmdir DIR...\n"); return 1; }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        su_stat_t st;
        if (!su_stat(argv[i], &st) || !st.is_dir || !su_remove(argv[i])) {
            su_err("rmdir: failed to remove "); su_err(argv[i]); su_err("\n");
            rc = 1;
        }
    }
    return rc;
}
SU_MAIN(run_rmdir)

#elif defined(CMD_TOUCH)
static int run_touch(int argc, char **argv) {
    if (argc < 2) { su_err("usage: touch FILE...\n"); return 1; }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        su_stat_t st;
        if (!su_stat(argv[i], &st)) {
            if (!su_write_file(argv[i], "", 0u)) {
                su_err("touch: cannot create "); su_err(argv[i]); su_err("\n");
                rc = 1;
            }
        }
    }
    return rc;
}
SU_MAIN(run_touch)

#elif defined(CMD_LS)
static int ent_cmp(const void *a, const void *b) {
    return strcmp(((const su_ent_t *)a)->name, ((const su_ent_t *)b)->name);
}
static int run_ls(int argc, char **argv) {
    bool lng = false, all = false, one = false, cls = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'l') lng = true;
            else if (*o == 'a') all = true;
            else if (*o == '1') one = true;
            else if (*o == 'F') cls = true;
        }
        i++;
    }
    const char *def[1] = {"."};
    char **paths = (i < argc) ? (argv + i) : (char **)def;
    int np = (i < argc) ? (argc - i) : 1;
    bool color = su_stdout_tty();
    if (!color) one = true;
    int rc = 0;
    for (int p = 0; p < np; p++) {
        if (np > 1) { su_puts(paths[p]); su_puts(":\n"); }
        su_list_t l = {0};
        if (!su_list_dir(paths[p], &l)) {
            su_stat_t st;
            if (su_stat(paths[p], &st)) {
                su_puts(paths[p]); su_puts("\n");
            } else {
                su_err("ls: cannot access "); su_err(paths[p]); su_err("\n");
                rc = 1;
            }
            continue;
        }
        if (l.n > 1) qsort(l.v, l.n, sizeof(su_ent_t), ent_cmp);
        for (uint32_t k = 0; k < l.n; k++) {
            if (!all && l.v[k].name[0] == '.') continue;
            if (lng) {
                char b[64];
                snprintf(b, sizeof b, "%c%c-- %9lu ",
                         l.v[k].is_dir ? 'd' : '-',
                         (l.v[k].attr & 1u) ? 'r' : 'w',
                         (unsigned long)l.v[k].size);
                su_puts(b);
            }
            if (color && l.v[k].is_dir) su_puts("\x1b[1;36m");
            su_puts(l.v[k].name);
            if (color && l.v[k].is_dir) su_puts("\x1b[0m");
            if (cls && l.v[k].is_dir) su_puts("/");
            su_puts((lng || one) ? "\n" : "  ");
        }
        if (!lng && !one && l.n > 0) su_puts("\n");
        su_list_free(&l);
    }
    return rc;
}
SU_MAIN(run_ls)

#elif defined(CMD_DU)
static void du_print(uint64_t bytes, const char *path, bool human) {
    char b[32];
    if (human) {
        if (bytes >= 1048576ULL) snprintf(b, sizeof b, "%lluM", (unsigned long long)(bytes / 1048576ULL));
        else if (bytes >= 1024ULL) snprintf(b, sizeof b, "%lluK", (unsigned long long)((bytes + 1023ULL) / 1024ULL));
        else snprintf(b, sizeof b, "%lluB", (unsigned long long)bytes);
    } else {
        snprintf(b, sizeof b, "%llu", (unsigned long long)((bytes + 1023ULL) / 1024ULL));
    }
    su_puts(b); su_puts("\t"); su_puts(path); su_puts("\n");
}
static uint64_t du_walk(const char *path, bool summ, bool all, bool human, uint32_t depth) {
    if (depth > 32u || su_stop()) return 0;
    su_stat_t st;
    if (!su_stat(path, &st)) return 0;
    if (!st.is_dir) {
        if (all && !summ) du_print(st.size, path, human);
        return st.size;
    }
    uint64_t tot = 0;
    su_list_t l = {0};
    if (su_list_dir(path, &l)) {
        for (uint32_t i = 0; i < l.n; i++) {
            char ch[320];
            size_t pl = strlen(path);
            if (pl > 0 && path[pl - 1] == '/') snprintf(ch, sizeof ch, "%s%s", path, l.v[i].name);
            else snprintf(ch, sizeof ch, "%s/%s", path, l.v[i].name);
            tot += du_walk(ch, summ, all, human, depth + 1u);
        }
        su_list_free(&l);
    }
    if (!summ || depth == 0u) du_print(tot, path, human);
    return tot;
}
static int run_du(int argc, char **argv) {
    bool summ = false, all = false, human = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 's') summ = true;
            else if (*o == 'a') all = true;
            else if (*o == 'h') human = true;
            else if (*o == 'k') human = false;
        }
        i++;
    }
    if (i >= argc) du_walk(".", summ, all, human, 0u);
    else for (; i < argc; i++) du_walk(argv[i], summ, all, human, 0u);
    return 0;
}
SU_MAIN(run_du)

#else
#error "Select one CMD_* macro for u_fs.c"
#endif
