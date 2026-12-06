// ブート自動起動。説明は fstartup.h。
#include "filer/fstartup.h"
#include "filer/filer.h"
#include "app/crash.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"
#include "hardware/watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STARTUP_CFG "S:/SystemSettings/Startup.cfg"
#define STARTUP_CFG_MAX 1024u
#define STARTUP_PATH_MAX 200u
#define STARTUP_ARGS 4
#define STARTUP_ARG_MAX 100u

typedef struct {
    char path[STARTUP_PATH_MAX];
    char args[STARTUP_ARGS][STARTUP_ARG_MAX];
    int argc;
    uint32_t size;
    bool enabled;
    bool pending;
    bool done;
} startup_t;

static bool want;
static bool skipped;
static startup_t *st;

static char *trim(char *s) {
    while ((((((*s) == ' ') || ((*s) == '\t')) || ((*s) == '\r')) ||
            ((*s) == '\n')))
        s++;
    char *e = ((s + strlen(s)));
    while (
        ((e > s) && ((((e[-1] == ' ') || (e[-1] == '\t')) || (e[-1] == '\r')) ||
                     (e[-1] == '\n'))))
        *--e = 0;
    return s;
}

// "..." または '...' を外す。閉じる引用符が無ければそのまま。
static char *unquote(char *s) {
    if ((((*s) != '"') && ((*s) != '\'')))
        return s;
    const char q = (*(s++));
    char *e = strrchr(s, q);
    if (e)
        *e = 0;
    return s;
}

// args = ... を空白区切りで最大 4 個に分ける。引用符の中の空白はそのまま。
static void parse_args(const char *s, startup_t *o) {
    o->argc = 0;
    while (((*s) && (o->argc < STARTUP_ARGS))) {
        while ((((*s) == ' ') || ((*s) == '\t')))
            s++;
        if ((!(*s)))
            break;
        char *dst = o->args[o->argc];
        unsigned n = 0;
        if ((((*s) == '"') || ((*s) == '\''))) {
            const char q = (*(s++));
            while ((((*s) && ((*s) != q)) && ((n + 1u) < STARTUP_ARG_MAX)))
                dst[(n++)] = (*(s++));
            if (((*s) == q))
                s++;
        } else {
            while (((((*s) && ((*s) != ' ')) && ((*s) != '\t')) &&
                    ((n + 1u) < STARTUP_ARG_MAX)))
                dst[(n++)] = (*(s++));
        }
        dst[n] = 0;
        if (n)
            o->argc++;
        while ((((*s) && ((*s) != ' ')) && ((*s) != '\t')))
            s++; // 長すぎた分は捨てる
    }
}

static void parse_line(char *line, startup_t *o) {
    char *s = trim(line);
    if (((!(*s)) || ((*s) == '#')))
        return;
    char *eq = strchr(s, '=');
    if ((!eq))
        return;
    *eq = 0;
    const char *key = trim(s);
    char *val = trim((eq + 1));
    if ((!strcmp(key, "path"))) {
        const char *p = unquote(val);
        snprintf(o->path, sizeof o->path, "%s", p);
    } else if ((!strcmp(key, "args"))) {
        parse_args(val, o);
    } else if ((!strcmp(key, "enabled"))) {
        o->enabled = ((atoi(val) != 0));
    }
}

void fstartup_start(void) {
    want = true;
    // 前回の起動がクラッシュ・ウォッチドッグだったときは、自動起動を繰り返さない
    // （アプリがファームごと止める場合の無限ループ防止。バナー中のキーでも止められる）。
    skipped = (((crash_last.kind != 0) ||
                ((watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS) != 0)));
    if (skipped)
        printf(
            "[startup] skipped after an abnormal boot (crash=%lu reason=%08lx)\n",
            (unsigned long)crash_last.kind, (unsigned long)watchdog_hw->reason);
}

bool fstartup_want(void) {
    return want;
}

void fstartup_work(void) {
    want = false;
    if (skipped)
        return;
    if ((!st)) {
        st = pmem_alloc(sizeof *st, 4, VMEM_HEAP_HIGH, "startup config");
        if ((!st)) {
            printf("[startup] no PSRAM for the config\n");
            return;
        }
        memset(st, 0, sizeof *st);
        st->enabled = true;
    }
    if (st->done)
        return;

    // ファイラーの一覧を読んでいる最中に S: を触ると、まだ 0 件に見えることがある
    // （2026-11-07 の実機: 起動直後に S:/ が 0 件になり、対象を見つけられなかった）。
    for (int i = 0; ((i < 100) && filer_list_busy()); (i++))
        app_yield();

    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(false);

    bool dir = false;
    uint32_t size = 0;
    bool launch = false;
    uint32_t launch_size = 0;
    rbfs_err_t e = rbfs_stat(STARTUP_CFG, (&dir), (&size));
    if ((e == RBFS_ENOENT)) {
        printf("[startup] no %s\n", STARTUP_CFG);
    } else if (e) {
        printf("[startup] %s: %s\n", STARTUP_CFG, rbfs_strerror(e));
    } else if (((dir || (size == 0)) || (size >= STARTUP_CFG_MAX))) {
        printf("[startup] %s: bad size (%lu)\n", STARTUP_CFG,
               (unsigned long)size);
    } else {
        char *buf =
            pmem_alloc(STARTUP_CFG_MAX, 4, VMEM_HEAP_HIGH, "startup read");
        if ((!buf)) {
            printf("[startup] no PSRAM for the config text\n");
        } else {
            uint32_t got = 0;
            e = rbfs_read(STARTUP_CFG, (uint8_t *)buf, size, (&got));
            if ((e || (got != size))) {
                printf("[startup] read %s: %s\n", STARTUP_CFG,
                       (e ? rbfs_strerror(e) : "short read"));
            } else {
                buf[got] = 0;
                char *line = buf;
                if (((((got >= 3) && ((unsigned char)line[0] == 0xef)) &&
                      ((unsigned char)line[1] == 0xbb)) &&
                     ((unsigned char)line[2] == 0xbf)))
                    line += 3;
                while ((*line)) {
                    char *nl = strchr(line, '\n');
                    char *next = ((nl ? (nl + 1) : (line + strlen(line))));
                    if (nl)
                        *nl = 0;
                    parse_line(line, st);
                    line = next;
                }
                if ((st->enabled && st->path[0])) {
                    // S: の準備が遅れて対象が一時的に見えないことがあるので、少しだけ待つ。
                    for (int i = 0; ((i < 50) && (!skipped)); (i++)) {
                        bool pdir = false;
                        uint32_t psize = 0;
                        const rbfs_err_t pe =
                            rbfs_stat(st->path, (&pdir), (&psize));
                        if ((((!pe) && (!pdir)) && (psize > 0))) {
                            launch = true;
                            launch_size = psize;
                            break;
                        }
                        if ((i == 49)) {
                            printf("[startup] target not found: %s (%s)\n",
                                   st->path,
                                   (pe ? rbfs_strerror(pe)
                                       : (pdir ? "directory" : "empty")));
                            break;
                        }
                        if ((((pe != RBFS_ENOENT) && (pe != RBFS_ENODEV)) &&
                             (pe != RBFS_EIO)))
                            break;
                        app_yield();
                    }
                }
            }
            pmem_free(buf);
        }
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
    st->done = true;
    // rbfs の待ちの間にバナー中のキーでキャンセルされたかもしれない。
    // pending は最後に、しかもキャンセルされていなければ立てる。
    if ((launch && (!skipped))) {
        st->size = launch_size;
        st->pending = true;
        printf("[startup] configured: %s", st->path);
        for (int i = 0; (i < st->argc); (i++))
            printf(" %s", st->args[i]);
        printf("\n");
    }
}

bool fstartup_try(void) {
    if (((!st) || (!st->pending)))
        return false;
    st->pending = false;
    if ((!st->path[0]))
        return false;
    const char *slash = strrchr(st->path, '/');
    const char *name = (((slash && slash[1]) ? (slash + 1) : st->path));
    const char *av[STARTUP_ARGS] = {0};
    for (int i = 0; (i < st->argc); (i++))
        av[i] = st->args[i];
    printf("[startup] run %s", st->path);
    for (int i = 0; (i < st->argc); (i++))
        printf(" %s", st->args[i]);
    printf("\n");
    if ((!filer_run_ruby_args(st->path, name, st->size, st->argc, av))) {
        printf("[startup] could not start %s\n", st->path);
    }
    return true;
}

void fstartup_skip(void) {
    skipped = true;
    want = false;
    if (st) {
        st->pending = false;
        st->done = true;
    }
}
