// 拡張子と起動するプログラムの対応表（2026-11-06、ユーザー指示: S: の設定フォルダに表を置き、ファイラーが引く。どの拡張子にもどのプログラムでも）。
// 表は PSRAM（ファイラーのアプリ時間と長い仕事だけが触る）。読むのは起動と F5 のとき、ファイラーの長い仕事から（settings.c と同じ段取り）
#include "filer/fassoc.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "video/vga.h"
#include "pico.h" // __in_flash

#include <stdio.h>
#include <string.h>

#define CFG_PATH "S:/SystemSettings/FileTypes.cfg"
#define CFG_MAX 8192u
#define MAX_ROWS 48u

static const char __in_flash("fassoc")
    DEFAULT_CFG[] = // 起動のときに 1 回だけ読む（SRAM に置かない）
    "# 拡張子と起動するプログラムの対応表（ファイラーの Enter。2026-11-06）\n"
    "# 書き方: 拡張子 = プログラム 引数...\n"
    "#   プログラム: .sgx / .rb / .mrb / .bas / .sgb の絶対パス（S:/bin/... など）か、名前だけ（S:/bin から）\n"
    "#   引数: %f = 選んだファイルの絶対パス、%d = そのフォルダ、%n = ファイルの名前、%% = %（4 つまで、空白で区切る）\n"
    "#   ここに書いた拡張子は、ファイラーの組み込みの開き方（画像・テキスト・Ruby など）より先に使う\n"
    "#   直したら Ctrl+R で読み直す。行の頭の # は注釈\n"
    "pov = S:/bin/povray.sgx %f\n"
    "mp3 = S:/bin/mplay.sgx %f\n"
    "ogg = S:/bin/mplay.sgx %f\n"
    "wav = S:/bin/mplay.sgx %f\n"
    "sid = S:/bin/sidplay.sgx %f\n"
    "e98 = A:/pc98emu/pc98emu.sgx %f\n"
    "# vgm / vgz はファイラーに組み込み（2026-11-09）。外部の vgmplay.sgx は -wav / -bench 用\n"
    "# 例: txt = S:/bin/myviewer.sgx %f\n";

typedef struct {
    char ext[12];
    char prog[160];
    char args[160];
} row_t;
static row_t *rows; // PSRAM（MAX_ROWS 行）
static unsigned nrows;
static bool want;

void fassoc_start(void) {
    want = true;
}
bool fassoc_want(void) {
    return want;
}

static bool sp(char c) {
    return (((c == ' ') || (c == '\t')));
}
static char low(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}

// 1 行: "ext = prog args"。拡張子の頭の . は無くてよい
static void parse_line(const char *s, const char *e) {
    while (((s < e) && sp((*s))))
        s++;
    if (((s >= e) || ((*s) == '#')))
        return;
    const char *eq = memchr(s, '=', (size_t)(e - s));
    if (((!eq) || (nrows >= MAX_ROWS)))
        return;
    const char *k0 = s, *k1 = eq;
    while (((k1 > k0) && sp(k1[-1])))
        k1--;
    if (((k0 < k1) && ((*k0) == '.')))
        k0++;
    const char *v = ((eq + 1));
    while (((v < e) && sp((*v))))
        v++;
    const char *v1 = e;
    while (((v1 > v) && (sp(v1[-1]) || (v1[-1] == '\r'))))
        v1--;
    const char *p1 = v;
    while (((p1 < v1) && (!sp((*p1)))))
        p1++;
    row_t *r = (&rows[nrows]);
    const unsigned kn = (unsigned)(k1 - k0), pn = (unsigned)(p1 - v);
    if (((((!kn) || (kn >= sizeof r->ext)) || (!pn)) || (pn >= sizeof r->prog)))
        return;
    for (unsigned i = 0; (i < kn); (i++))
        r->ext[i] = low(k0[i]);
    r->ext[kn] = 0;
    memcpy(r->prog, v, pn);
    r->prog[pn] = 0;
    while (((p1 < v1) && sp((*p1))))
        p1++;
    const unsigned an = (unsigned)(v1 - p1);
    if ((an >= sizeof r->args))
        return;
    memcpy(r->args, p1, an);
    r->args[an] = 0;
    nrows++;
}

void fassoc_work(void) {
    if ((!want))
        return;
    want = false;
    if (((!rows) && (!(rows = pmem_alloc((sizeof(row_t) * MAX_ROWS), 4,
                                         VMEM_HEAP_HIGH, "file types")))))
        return;
    nrows = 0;
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(
            false); // S: の読み書きの間は FB を隠す（settings.c と同じ）
    bool dir = false;
    uint32_t size = 0;
    char *buf = pmem_alloc(CFG_MAX, 4, VMEM_HEAP_HIGH, "file types read");
    if (buf) {
        if ((rbfs_stat(CFG_PATH, (&dir), (&size)) ==
             RBFS_ENOENT)) { // 無ければ見本を書く（そのまま使える）
            const rbfs_err_t e =
                rbfs_write(CFG_PATH, (const uint8_t *)DEFAULT_CFG,
                           (uint32_t)strlen(DEFAULT_CFG));
            printf("[assoc] wrote the default %s (%s)\n", CFG_PATH,
                   (e ? rbfs_strerror(e) : "ok"));
            memcpy(buf, DEFAULT_CFG, sizeof DEFAULT_CFG);
        } else {
            uint32_t got = 0;
            if (((dir || (size >= CFG_MAX)) ||
                 rbfs_read(CFG_PATH, (uint8_t *)buf, size, (&got))))
                got = 0;
            buf[got] = 0;
            // 2026-11-22: SID の曲（sidplay.sgx、SPEC_sidplay.md §9）の行が無い古い設定にも足す。
            // ほかの拡張子の割り当ての後ろに足す（同じ拡張子が先に無いので順番は問題ない）
            if (((!strstr(buf, "sidplay.sgx")) &&
                 (!strstr(buf, "# 2026-11-22 SID")))) {
                static const char __in_flash("fassoc") ADD[] =
                    "# 2026-11-22 SID（足した。要らなければ行の頭に # を付ける）\n"
                    "sid = S:/bin/sidplay.sgx %f\n";
                const size_t have = strlen(buf), add = ((sizeof ADD - 1u));
                if ((((have + add) + 2u) < CFG_MAX)) {
                    if ((have && (buf[(have - 1)] != '\n'))) {
                        buf[have] = '\n';
                        buf[(have + 1)] = 0;
                    }
                    strcat(buf, ADD);
                    const rbfs_err_t e = rbfs_write(
                        CFG_PATH, (const uint8_t *)buf, (uint32_t)strlen(buf));
                    printf("[assoc] added the SID line to %s (%s)\n", CFG_PATH,
                           (e ? rbfs_strerror(e) : "ok"));
                }
            }
            // 2026-12-06: .e98 の行が無い古い設定にも足す
            if (((!strstr(buf, "pc98emu.sgx")) &&
                 (!strstr(buf, "# 2026-12-06 E98")))) {
                static const char __in_flash("fassoc") ADD98[] =
                    "# 2026-12-06 E98（不要なら行頭に #）\n"
                    "e98 = A:/pc98emu/pc98emu.sgx %f\n";
                const size_t have = strlen(buf), add = ((sizeof ADD98 - 1u));
                if ((((have + add) + 2u) < CFG_MAX)) {
                    if ((have && (buf[(have - 1)] != '\n'))) {
                        buf[have] = '\n';
                        buf[(have + 1)] = 0;
                    }
                    strcat(buf, ADD98);
                    const rbfs_err_t e = rbfs_write(
                        CFG_PATH, (const uint8_t *)buf, (uint32_t)strlen(buf));
                    printf("[assoc] added the E98 line to %s (%s)\n", CFG_PATH,
                           (e ? rbfs_strerror(e) : "ok"));
                }
            }
        }
        for (const char *s = buf; (*s);) {
            const char *e = strchr(s, '\n');
            if ((!e))
                e = ((s + strlen(s)));
            parse_line(s, e);
            s = (((*e) ? (e + 1) : e));
        }
        pmem_free(buf);
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
    printf("[assoc] %u file types from %s\n", nrows, CFG_PATH);
}

// %f %d %n %% を置き換えて 1 語を out へ
static void subst(const char *w, unsigned wn, const char *file_abs, char *out,
                  unsigned n) {
    char dir[200];
    rb_path_parent(file_abs, dir, sizeof dir);
    const char *slash = strrchr(file_abs, '/');
    const char *base = ((slash ? (slash + 1) : file_abs));
    unsigned o = 0;
    for (unsigned i = 0; ((i < wn) && ((o + 1u) < n)); (i++)) {
        const char *add = NULL;
        if (((w[i] == '%') && ((i + 1u) < wn))) {
            const char c = w[(i + 1)];
            add = ((
                (c == 'f')
                    ? file_abs
                    : ((c == 'd')
                           ? dir
                           : ((c == 'n') ? base : ((c == '%') ? "%" : NULL)))));
            if (add)
                i++;
        }
        if ((!add)) {
            out[(o++)] = w[i];
            continue;
        }
        while (((*add) && ((o + 1u) < n)))
            out[(o++)] = (*(add++));
    }
    out[o] = 0;
}

static void expand(const char *rprog, const char *rargs, const char *file_abs,
                   char *prog, unsigned prog_n, char args[FASSOC_ARGS][200],
                   int *argc) {
    if ((rprog[0] && (rprog[1] == ':')))
        snprintf(prog, prog_n, "%s", rprog);
    else
        snprintf(prog, prog_n, "S:/bin/%s", rprog); // 名前だけなら S:/bin から
    *argc = 0;
    for (const char *s = rargs; ((*s) && ((*argc) < FASSOC_ARGS));) {
        while (sp((*s)))
            s++;
        const char *e = s;
        while (((*e) && (!sp((*e)))))
            e++;
        if ((e > s))
            subst(s, (unsigned)(e - s), file_abs, args[((*argc)++)], 200);
        s = e;
    }
}

bool fassoc_lookup(const char *ext, const char *file_abs, char *prog,
                   unsigned prog_n, char args[FASSOC_ARGS][200], int *argc) {
    if ((((!rows) || (!ext)) || (!(*ext))))
        return false;
    char k[12];
    unsigned kn = 0;
    while ((ext[kn] && ((kn + 1u) < sizeof k))) {
        k[kn] = low(ext[kn]);
        kn++;
    }
    k[kn] = 0;
    for (unsigned i = 0; (i < nrows); (i++)) {
        const row_t *r = (&rows[i]);
        if (strcmp(r->ext, k))
            continue;
        expand(r->prog, r->args, file_abs, prog, prog_n, args, argc);
        return true;
    }
    return false;
}

// "プログラム 引数..." の 1 行を展開する（コンテキストメニュー fmenu.c の操作。2026-11-14）
bool fassoc_expand(const char *cmd, const char *file_abs, char *prog,
                   unsigned prog_n, char args[FASSOC_ARGS][200], int *argc) {
    while (sp((*cmd)))
        cmd++;
    const char *e = cmd;
    while (((*e) && (!sp((*e)))))
        e++;
    char p[160];
    const unsigned pn = (unsigned)(e - cmd);
    if (((!pn) || (pn >= sizeof p)))
        return false;
    memcpy(p, cmd, pn);
    p[pn] = 0;
    expand(p, e, file_abs, prog, prog_n, args, argc);
    return true;
}
