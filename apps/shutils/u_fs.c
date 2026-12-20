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
// 大きいファイルは少しずつ流す（2026-12-19。丸ごと読むと 4MB を越えるものが出せなかった）。
// 開けなければ false（前からの道で）。途中で読めなければ *err
static bool cat_big(const char *fn, bool *err) {
    enum { STEP = 64 * 1024 };
    if (strcmp(fn, "-") == 0) {
        // パイプは続いた置き場に入りきらなくてよい
        char *const in = (char *)su_alloc(STEP);
        if (!in) return false;
        int got = su_stdin_some(in, STEP);
        if (got < 0) { su_free(in); return false; }
        while ((got > 0) && !su_stop()) {
            su_out(in, (uint32_t)got);
            got = su_stdin_some(in, STEP);
        }
        su_free(in);
        return true;
    }
    su_stat_t st;
    if (!su_stat(fn, &st) || st.is_dir || (st.size < (8u * STEP))) return false;
    su_ra_t *f = su_ra_open(fn);
    if (!f) return false;
    char *b = (char *)su_alloc(STEP);
    if (!b) { su_ra_close(f); return false; }
    for (uint32_t at = 0; (at < st.size) && !su_stop();) {
        const uint32_t n = (((st.size - at) < STEP) ? (st.size - at) : STEP);
        if (!su_ra_read(f, at, b, n)) { *err = true; break; }
        su_out(b, n);
        at += n;
    }
    su_free(b);
    su_ra_close(f);
    return true;
}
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
        bool err = false;
        if (!num && cat_big(fn, &err)) {
            if (err) { su_err("cat: cannot read "); su_err(fn); su_err("\n"); rc = 1; }
            continue;
        }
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
// 大きいファイルは少しずつ写す（2026-12-19。丸ごと読んでいたので、PSRAM の空きより大きい
// 数 MB のファイルが写せなかった）。別の名前で作ってから入れ替えるので、途中で失敗しても元の
// 行き先は残り、自分自身への写しでも壊れない。できなければ *tried を立てずに戻る
#define CP_BIG (512u * 1024u)
#define CP_STEP (64u * 1024u) // 書く位置と長さは 512 の倍数（終わりの端数はよい）
static bool cp_big(const char *src, const char *dst, uint32_t size, bool *tried) {
    char tmp[336];
    snprintf(tmp, sizeof tmp, "%s.~new", dst);
    *tried = false;
    su_ra_t *in = su_ra_open(src);
    if (!in) return false;
    if (!su_ra_create(tmp, size)) { // S: など
        su_ra_close(in);
        return false;
    }
    *tried = true;
    su_ra_t *out = su_ra_open(tmp);
    char *b = (char *)su_alloc(CP_STEP);
    bool ok = ((out != NULL) && (b != NULL));
    for (uint32_t at = 0; ok && (at < size);) {
        const uint32_t n = (((size - at) < CP_STEP) ? (size - at) : CP_STEP);
        ok = (!su_stop() && su_ra_read(in, at, b, n) && su_ra_write(out, at, b, n));
        at += n;
    }
    su_free(b);
    if (out) su_ra_close(out);
    su_ra_close(in);
    su_stat_t st;
    if (ok && su_stat(dst, &st)) ok = su_remove(dst); // 読み出し専用ならここで断られる
    if (!ok) {
        (void)su_remove(tmp);
        return false;
    }
    return su_rename(tmp, dst);
}

static bool cp_one(const char *src, const char *dst, bool rec, uint32_t depth) {
    if (su_stop()) return false;
    if (depth > 32u) { su_err("cp: too deep: "); su_err(src); su_err("\n"); return false; }
    su_stat_t st;
    if (!su_stat(src, &st)) { su_err("cp: cannot stat "); su_err(src); su_err("\n"); return false; }
    if (st.is_dir) {
        if (!rec) { su_err("cp: omitting directory "); su_err(src); su_err("\n"); return false; }
        su_mkdir(dst);
        su_list_t l = {0};
        if (!su_list_dir(src, &l)) { su_err("cp: cannot read "); su_err(src); su_err("\n"); return false; }
        bool ok = true;
        for (uint32_t i = 0; i < l.n; i++) {
            char s2[320], d2[320];
            if (!su_join(s2, sizeof s2, src, l.v[i].name) || !su_join(d2, sizeof d2, dst, l.v[i].name)) {
                su_err("cp: path too long: "); su_err(src); su_err("/"); su_err(l.v[i].name); su_err("\n");
                ok = false;
                continue;
            }
            if (!cp_one(s2, d2, true, depth + 1u)) ok = false;
        }
        su_list_free(&l);
        return ok;
    }
    if (st.size >= CP_BIG) {
        bool tried = false;
        const bool done = cp_big(src, dst, st.size, &tried);
        if (tried && !done) { su_err("cp: cannot write "); su_err(dst); su_err("\n"); }
        if (tried) return done;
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
            if (!su_join(out, sizeof out, dst, bn)) {
                su_err("cp: path too long: "); su_err(argv[i]); su_err("\n");
                rc = 1;
                continue;
            }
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
    // 行き先がフォルダでないのに 2 つ以上を移すと、次々に上書きして最後の 1 つしか残らない（2026-12-19）
    if (argc - i > 2 && !dst_is_dir) { su_err("mv: target is not a directory\n"); return 1; }
    int rc = 0;
    for (; i < argc - 1; i++) {
        char out[320];
        if (dst_is_dir) {
            const char *bn = strrchr(argv[i], '/');
            bn = bn ? (bn + 1) : argv[i];
            if (!su_join(out, sizeof out, dst, bn)) {
                su_err("mv: path too long: "); su_err(argv[i]); su_err("\n");
                rc = 1;
                continue;
            }
        } else {
            snprintf(out, sizeof out, "%s", dst);
        }
        if (!su_rename(argv[i], out)) { su_err("mv: cannot move "); su_err(argv[i]); su_err("\n"); rc = 1; }
    }
    return rc;
}
SU_MAIN(run_mv)

#elif defined(CMD_RM)
// -f は「無いものを黙って飛ばす」だけ。消せなかったものは -f でも知らせて失敗を返す（2026-12-19。
// 以前は消し残しがあっても成功を返した）。中身が残ったフォルダは消そうとしない
static bool rm_err(const char *why, const char *path) {
    su_err("rm: "); su_err(why); su_err(path); su_err("\n");
    return false;
}
static bool rm_one(const char *path, bool rec, bool force, uint32_t depth) {
    if (su_stop()) return false;
    if (depth > 32u) return rm_err("too deep: ", path);
    su_stat_t st;
    if (!su_stat(path, &st)) return force ? true : rm_err("cannot remove ", path);
    if (st.is_dir) {
        if (!rec) return rm_err("is a directory: ", path);
        su_list_t l = {0};
        if (!su_list_dir(path, &l)) return rm_err("cannot read ", path);
        bool ok = true;
        for (uint32_t i = 0; i < l.n; i++) {
            char ch[320];
            if (!su_join(ch, sizeof ch, path, l.v[i].name)) ok = rm_err("path too long in ", path);
            else if (!rm_one(ch, true, force, depth + 1u)) ok = false;
        }
        su_list_free(&l);
        if (!ok) return false;
    }
    return su_remove(path) ? true : rm_err("cannot remove ", path);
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
            if (!su_join(ch, sizeof ch, path, l.v[i].name)) {
                su_err("du: path too long in "); su_err(path); su_err("\n");
                continue;
            }
            tot += du_walk(ch, summ, all, human, depth + 1u);
        }
        su_list_free(&l);
    } else {
        su_err("du: cannot read "); su_err(path); su_err("\n");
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
