// PC の道具（scripts/zm.sh）からの遠隔コマンド（2026-12-20）。本体と同じ形:
// 0x1E で始まり改行で終わる 1 行を受け、"@SG<TAB>..." の行で答える。シェルの
// 画面・カーソル・走っているコマンドに頼らない。シェルとは別のタスクで動く
#include "sgcore.h"
#include <m33beatos.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"

#define LINE 320u
static char line[LINE], a1[260], a2[260], out[640];
static volatile bool pending; // line はこのタスクのもの
static mb_sem_t wake;
static mb_task_t task;
static uint64_t stack[768];

static void __attribute__((format(printf, 1, 2))) reply(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(out, (sizeof out - 2u), f, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if (((unsigned)n > (sizeof out - 3u)))
        n = (int)(sizeof out - 3u);
    memcpy((out + n), "\r\n", 2);
    con_remote_write(out, ((uint32_t)n + 2u));
}
static void fail(rbfs_err_t e) {
    reply("@SG\tERR\t%d\t%s", (int)e, rbfs_strerror(e));
}
static void done(rbfs_err_t e, const char *what, const char *path) {
    if (e)
        fail(e);
    else
        reply("@SG\tOK\t%s\t%s", what, path);
}

static void list_one(const rbfs_entry_t *e, void *user) {
    (*(unsigned *)user)++;
    reply("@SG\tLIST\t%c\t%lu\t%lu\t%u\t%.*s", (e->is_dir ? 'D' : 'F'),
          (unsigned long)e->size, (unsigned long)e->mtime, (unsigned)e->attr,
          (int)e->name_len, e->name);
}
static void do_list(void) {
    unsigned n = 0;
    bool cut = false;
    rbfs_st_t st;
    rbfs_err_t e = rbfs_stat_ex(a1, (&st));
    if (((!e) && (!st.is_dir)))
        e = RBFS_ENOTDIR;
    if ((!e)) {
        reply("@SG\tLIST\tBEGIN\t%s", a1);
        e = rbfs_list_ex(a1, list_one, (&n), (&cut));
    }
    if (e)
        fail(e);
    else
        reply("@SG\tLIST\tEND\t%u\t%u", n, (cut ? 1u : 0u));
}
static void do_stat(void) {
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(a1, (&st));
    if (e) {
        fail(e);
        return;
    }
    const char *b = rb_path_base(a1);
    reply("@SG\tSTAT\t%c\t%lu\t%lu\t%u\t%s", (st.is_dir ? 'D' : 'F'),
          (unsigned long)st.size, (unsigned long)st.mtime, (unsigned)st.attr,
          ((*b) ? b : "/"));
}
// REN 元<TAB>新しい名前（名前だけなら同じフォルダの中）
static void do_rename(char *arg) {
    char *t = strchr(arg, '\t');
    if (((!t) || (!t[1]))) {
        fail(RBFS_EINVAL);
        return;
    }
    *(t++) = 0;
    bool ok = rb_path_resolve("S:/", arg, a1, sizeof a1);
    if ((ok && ((!strchr(t, '/')) && (!strchr(t, ':'))))) {
        const unsigned l = (unsigned)(rb_path_base(a1) - a1);
        ok = ((((l + strlen(t)) + 1u) <= sizeof a2));
        if (ok) {
            memcpy(a2, a1, l);
            strcpy((a2 + l), t);
        }
    } else if (ok)
        ok = rb_path_resolve("S:/", t, a2, sizeof a2);
    if ((!ok)) {
        fail(RBFS_EINVAL);
        return;
    }
    rbfs_st_t st;
    if ((strcasecmp(a1, a2) && (rbfs_stat_ex(a2, (&st)) == RBFS_OK)))
        fail(RBFS_EEXIST); // 前からあるものを置き換えない（本体と同じ）
    else
        done(rbfs_rename(a1, a2), "REN", a2);
}
static void transfer(bool put) {
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(a1, (&st));
    if ((e || (st.is_dir != put))) {
        fail((e ? e : (put ? RBFS_ENOTDIR : RBFS_EISDIR)));
        return;
    }
    static char msg[300];
    reply("@SG\tZMODEM\tREADY\t%s", (put ? "PUT" : "GET"));
    const bool ok = ((put ? xfer_receive(a1, msg, sizeof msg)
                         : xfer_send(a1, msg, sizeof msg)));
    // 終わりの形は本体のログに合わせる（zm.py が "[zmodem]" と "ms (" を待つ）
    reply("\r\n[zmodem] %s, %u ms (%s)", msg, (unsigned)con_raw_last_ms(),
          (ok ? "ok" : "failed"));
}

static void work(void) {
    char *p = line;
    char *arg = strpbrk(p, " \t");
    if (arg) {
        *(arg++) = 0;
        arg += strspn(arg, " \t");
    } else
        arg = ((p + strlen(p)));
    con_remote_write("\r\n", 2); // シェルのプロンプトの後ろに続かないように
    if ((!strcasecmp(p, "PING")))
        reply("@SG\tPONG\tSGCORE");
    else if ((!strcasecmp(p, "BOARD")))
        reply("@SG\tBOARD\tsgcore %s", SGCORE_VERSION);
    else if ((!strcasecmp(p, "CWD")))
        reply("@SG\tCWD\tS:/");
    else if ((!strcasecmp(p, "REN")))
        do_rename(arg);
    else {
        static const char *const cmds[] = {"LIST", "STAT",  "DEL",
                                           "MKDIR", "ZPUT", "ZGET"};
        unsigned i = 0;
        while (((i < 6u) && strcasecmp(p, cmds[i])))
            i++;
        if ((i == 6u))
            reply("@SG\tERR\t1\tunknown command");
        else if (((!(*arg)) && (i >= 2u)))
            fail(RBFS_EINVAL);
        else if ((!rb_path_resolve("S:/", ((*arg) ? arg : "S:/"), a1,
                                   sizeof a1)))
            fail(RBFS_EINVAL);
        else if ((i == 0u))
            do_list();
        else if ((i == 1u))
            do_stat();
        else if ((i == 2u))
            done(rbfs_delete(a1), "DEL", a1);
        else if ((i == 3u))
            done(rbfs_mkdir(a1), "MKDIR", a1);
        else
            transfer((i == 4u));
    }
}

static void remote_task(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take((&wake), -1);
        if ((!pending))
            continue;
        work();
        pending = false;
    }
}
void remote_start_task(void) {
    mb_sem_init((&wake), 0, 1);
    (void)mb_task_create((&task), "remote", remote_task, NULL, stack,
                         sizeof stack, PRIO_SHELL);
}

// ---- 行の組み立て（コンソールのタスクから）----
static bool in_line, too_long;
static unsigned len;
static uint64_t last_us;
// 遠隔コマンドの字なら取り込んで true
bool remote_feed(uint8_t c) {
    const uint64_t now = mb_now_us();
    if ((in_line && ((now - last_us) > 1000000u)))
        in_line = false; // 途中で切れた行（手で Ctrl-^ を打った場合も）は捨てる
    last_us = now;
    if ((c == REMOTE_MARK)) {
        in_line = true;
        too_long = pending; // 前の行を処理中なら読み捨てる
        len = 0;
        return true;
    }
    if ((!in_line))
        return false;
    if ((c == '\r'))
        return true;
    if ((c != '\n')) {
        if (((!too_long) && (len < (LINE - 1u))))
            line[(len++)] = (char)c;
        else
            too_long = true;
        return true;
    }
    in_line = false;
    if ((!too_long)) {
        line[len] = 0;
        pending = true;
        (void)mb_sem_give((&wake));
    }
    return true;
}
