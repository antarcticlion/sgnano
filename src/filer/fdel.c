// ファイラーの削除（2026-11-09、ユーザー指示）。
//
// Del（Ctrl+F8）で、印（Space）を付けた項目・Shift で選んだ範囲・カーソルの項目をまとめて消す。
// フォルダは中身ごと消す: まず中のファイルを全部消し、そのあとフォルダを深い方から消す。
// 下回りの usbfat_delete / fs_delete は「空のフォルダだけ」なので、ここで中身を先に消してから呼ぶ。
//
// 【進め方】アプリ時間だけ。USB の一覧・削除は 1 つずつ始め、完了の受け口（fd_list_cb / fd_del_cb）が
// 印を付けるのを待つ。一覧の受け場は FAT の完了（USB の処理）から書かれるので SRAM に取る。削除の直前には
// 返す（usbfat の名前の作業場 2.3KB と FS の書き込みの作業場を空けるため）。名前と仕事の並びは PSRAM。
//
// 【並び】仕事は「山」（LIFO）。フォルダを読んだら、その中の項目を山に積む（後ろから積むので名前の順に進む）。
// フォルダ自身は「あとで消すフォルダ」の並びに足し、山が空になってから後ろ（深い方）から消す。
// 一覧が 1 回で読み切れなかった（truncated）ときは、フォルダ自身をもう一度山に積み、残りを次の一覧で読む。
#include "filer/fdel.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "pico.h"

#include <stdio.h>
#include <string.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define FDEL_PATH 255u           // FAT のパス・名前の上限（UTF-8 のバイト数）
#define FDEL_ENTS 4096u          // 山の大きさ
#define FDEL_DIRS 2048u          // あとで消すフォルダの数
#define FDEL_POOL (256u * 1024u) // 名前の置き場（PSRAM）
#define FDEL_LIST_ENTS                                                         \
    128u // 一覧の受け場（SRAM。小さい空きでも取れるように。読み切れない分はもう一度読む）
#define FDEL_LIST_POOL (4u * 1024u)
#define FDEL_RETRY_MAX 180u // 始められないまま待つフレーム数（約 3 秒）

enum { E_FILE = 0, E_DIR = 1 }; // 山の項目
enum { PH_NEXT = 0, PH_LIST, PH_DELETE, PH_DONE };

typedef struct {
    uint32_t off;
    uint16_t len;
    uint8_t kind;
} fdel_ent_t; // off は 32 ビット（置き場は 256KB。2026-11-13 精査: 16 ビットで 64KB を越えると別の名前を消した）
typedef struct {
    uint32_t off;
    uint16_t len;
} fdel_ref_t;

typedef struct {
    const fdel_ops_t *ops;
    uint8_t *pool;
    unsigned pool_used;
    fdel_ent_t *ent;
    unsigned n_ent; // 山（後ろから取り出す）
    fdel_ref_t *dirs;
    unsigned n_dirs; // 中身を消し終えたフォルダ（後ろから消す）
    uint8_t *list_ents;
    char *list_pool; // 一覧の受け場（SRAM。読むときだけ）
    usbfat_list_t lst;
    char path[FDEL_PATH + 1]; // いま読んでいる・消しているパス
    char dir[FDEL_PATH + 1];  // はじめのフォルダ
    uint32_t cur_off;
    uint16_t cur_len; // いま読んでいるフォルダの、置き場の中の場所
    uint8_t phase;
    bool current_dir; // いま消しているのはフォルダ
    bool ok, done, cancel;
    unsigned files, folders;
    unsigned retry;
    char msg[96];
} fdel_t;

static fdel_t *F;

// 完了の受け口（USB の処理の中から呼ばれるものがあるので SRAM に置く）
static volatile bool fd_list_done, fd_list_ok;
static volatile bool fd_del_done, fd_del_ok;
static const char *volatile fd_del_why;
static void __not_in_flash_func(fd_list_cb)(bool ok, const char *why) {
    (void)why;
    fd_list_ok = ok;
    fd_list_done = true;
}
static void __not_in_flash_func(fd_del_cb)(bool ok, const char *why) {
    fd_del_ok = ok;
    fd_del_why = why;
    fd_del_done = true;
}

bool fdel_active(void) {
    return ((F != NULL));
} // 終わっても、fdel_result が受け取るまでは塞がっていると見る

static void free_list_bufs(fdel_t *f) {
    if (f->list_ents) {
        app_free(f->list_ents);
        f->list_ents = NULL;
    }
    if (f->list_pool) {
        app_free(f->list_pool);
        f->list_pool = NULL;
    }
    f->lst.ents = NULL;
    f->lst.pool = NULL;
}

static void free_job(fdel_t *f) {
    if ((!f))
        return;
    free_list_bufs(f);
    if (f->pool)
        app_free_psram(f->pool);
    if (f->ent)
        app_free_psram(f->ent);
    if (f->dirs)
        app_free_psram(f->dirs);
    app_free(f);
}

// フォルダのパスと名前から、ドライブの中のパスを作る
static bool join_path(const char *dir, const char *name, char *out) {
    const size_t dl = strlen(dir), nl = strlen(name);
    if (((!nl) || (((dl + nl) + (dl ? 1u : 0u)) > FDEL_PATH)))
        return false;
    if (dl) {
        memcpy(out, dir, dl);
        out[dl] = '/';
        memcpy(((out + dl) + 1u), name, (nl + 1u));
    } else
        memcpy(out, name, (nl + 1u));
    return true;
}

// 名前を置き場へ写して、山に積む（kind = E_FILE / E_DIR）
static bool push(fdel_t *f, const char *path, uint8_t kind, const char **why) {
    const size_t l = strlen(path);
    if ((((l > FDEL_PATH) || (f->n_ent >= FDEL_ENTS)) ||
         (((f->pool_used + l) + 1u) > FDEL_POOL))) {
        *why = "too many items to delete";
        return false;
    }
    fdel_ent_t *e = (&f->ent[(f->n_ent++)]);
    e->off = (uint32_t)f->pool_used;
    e->len = (uint16_t)l;
    e->kind = kind;
    memcpy((f->pool + f->pool_used), path, (l + 1u));
    f->pool_used += (((unsigned)l + 1u));
    return true;
}

// 山のてっぺん（取り出さない）
static const char *peek(const fdel_t *f, uint8_t *kind) {
    if ((!f->n_ent))
        return NULL;
    const fdel_ent_t *e = (&f->ent[(f->n_ent - 1u)]);
    if (kind)
        *kind = e->kind;
    return (((const char *)f->pool + e->off));
}

static void fail(fdel_t *f, const char *why) {
    f->ok = false;
    snprintf_clip(f->msg, sizeof f->msg, "could not delete %.60s: %.30s",
                  f->path, (why ? why : "?"));
    f->phase = PH_DONE;
    f->done = true;
    free_list_bufs(f);
}

static void finish_ok(fdel_t *f) {
    f->ok = true;
    snprintf(f->msg, sizeof f->msg, "deleted %u file(s), %u folder(s)",
             f->files, f->folders);
    f->phase = PH_DONE;
    f->done = true;
    free_list_bufs(f);
}

// 一覧を読み終えた: 中の項目を山に積み、フォルダは「あとで消す」に足す（読み切れなければ、もう一度このフォルダを積む）
static void process_list(fdel_t *f) {
    const char *dirp = f->path;
    const bool trunc = f->lst.truncated;
    if ((!trunc)) { // 読み切れた: このフォルダは最後に消す
        if ((f->n_dirs >= FDEL_DIRS)) {
            fail(f, "too many folders");
            return;
        }
        fdel_ref_t *r = (&f->dirs[(f->n_dirs++)]);
        r->off = f->cur_off;
        r->len = f->cur_len; // 山から外れても名前は置き場に残る
    }
    // 読み切れなかったときは、フォルダ自身をもう一度積む（子を先に処理させるため、先に積んでから子を積む）
    const char *why = NULL;
    if ((trunc &&
         (!push(f, ((const char *)f->pool + f->cur_off), E_DIR, (&why))))) {
        fail(f, why);
        return;
    }
    // 子を積む（後ろから積むと、山のてっぺんが最初の項目になる）
    for (unsigned i = f->lst.n; ((i--) > 0);) {
        const usbfat_dirent_t *e = (&f->lst.ents[i]);
        const char *nm = ((f->lst.pool + e->name_off));
        if (((!strcmp(nm, ".")) || (!strcmp(nm, ".."))))
            continue;
        char p[FDEL_PATH + 1];
        if ((!join_path(dirp, nm, p))) {
            fail(f, "the path is too long");
            return;
        }
        if ((!push(f, p, ((e->attr & USBFAT_ATTR_DIR) ? E_DIR : E_FILE),
                   (&why)))) {
            fail(f, why);
            return;
        }
    }
}

// 一覧を始める。始められなければ false（次のフレームにやり直す）
static bool start_list(fdel_t *f) {
    if ((!f->list_ents)) {
        static const struct {
            uint16_t ents, pool;
        } sizes[] = {
            {FDEL_LIST_ENTS, FDEL_LIST_POOL},
            {64, 2048},
            {32, 1024},
        };
        bool reclaimed = false;
        unsigned i = 0;
        while ((i < (sizeof sizes / sizeof sizes[0]))) {
            f->list_ents = app_alloc((sizes[i].ents * sizeof(usbfat_dirent_t)),
                                     4, "delete list entries");
            f->list_pool = app_alloc(sizes[i].pool, 4, "delete list names");
            if ((f->list_ents && f->list_pool)) {
                f->lst.ents = (usbfat_dirent_t *)f->list_ents;
                f->lst.pool = f->list_pool;
                f->lst.max = sizes[i].ents;
                f->lst.pool_size = sizes[i].pool;
                break;
            }
            free_list_bufs(f);
            if (((!reclaimed) && app_sram_reclaim()))
                reclaimed =
                    true; // 一覧・下書きを返してもらって、同じ大きさでやり直す
            else
                i++; // だめなら一回り小さい受け場へ
        }
        if ((!f->list_ents)) {
            fail(f, "no memory to read the folder");
            return true;
        }
    }
    fd_list_done = false;
    fd_list_ok = false;
    if ((!f->ops->list(f->path, (&f->lst), fd_list_cb))) {
        if (usbfat_refused) {
            const char *w = usbfat_refused;
            usbfat_refused = NULL;
            fail(f, w);
            return true;
        }
        return false;
    }
    f->retry = 0;
    f->phase = PH_LIST;
    return true;
}

static bool start_delete(fdel_t *f) {
    fd_del_done = false;
    fd_del_ok = false;
    fd_del_why = NULL;
    if ((!f->ops->del(f->path, fd_del_cb))) {
        if (usbfat_refused) {
            const char *w = usbfat_refused;
            usbfat_refused = NULL;
            fail(f, w);
            return true;
        }
        return false;
    }
    f->retry = 0;
    f->phase = PH_DELETE;
    return true;
}

// 山が空なら、あとで消すフォルダを深い方から消す
static void next_step(fdel_t *f) {
    uint8_t kind = E_FILE;
    const char *p = peek(f, (&kind));
    if (p) {
        const fdel_ent_t *e = (&f->ent[(f->n_ent - 1u)]);
        f->cur_off = e->off;
        f->cur_len = e->len;
        snprintf(f->path, sizeof f->path, "%s", p);
        f->current_dir = ((kind == E_DIR));
        const bool started =
            ((f->current_dir ? start_list(f) : start_delete(f)));
        if (started) {
            f->n_ent--;
            return;
        } // 始めたら山から外す（フォルダは process_list で積み直す）
        if (((++f->retry) > FDEL_RETRY_MAX)) {
            fail(f, "the drive is busy");
            return;
        }
        return;
    }
    if (f->n_dirs) {
        const fdel_ref_t *r = (&f->dirs[(f->n_dirs - 1u)]);
        snprintf(f->path, sizeof f->path, "%s",
                 ((const char *)f->pool + r->off));
        f->current_dir = true;
        const bool started = start_delete(f);
        if (started)
            return;
        if (((++f->retry) > FDEL_RETRY_MAX)) {
            fail(f, "the drive is busy");
            return;
        }
        return;
    }
    finish_ok(f);
}

bool fdel_start(const fdel_ops_t *ops, const char *dir,
                const fdel_item_t *items, unsigned n, const char **why) {
    if ((((F || (!ops)) || (!items)) || (!n))) {
        if (why)
            *why = "nothing to delete";
        return false;
    }
    fdel_t *f = app_alloc(sizeof *f, 4, "delete job");
    if ((!f)) {
        if (why)
            *why = "no memory";
        return false;
    }
    memset(f, 0, sizeof *f);
    f->ent = app_alloc_psram((FDEL_ENTS * sizeof *f->ent), 4, "delete stack");
    f->dirs =
        app_alloc_psram((FDEL_DIRS * sizeof *f->dirs), 4, "delete folders");
    f->pool = app_alloc_psram(FDEL_POOL, 4, "delete names");
    if ((((!f->ent) || (!f->dirs)) || (!f->pool))) {
        free_job(f);
        if (why)
            *why = "no memory";
        return false;
    }
    f->ops = ops;
    f->phase = PH_NEXT;
    f->ok = true;
    snprintf(f->dir, sizeof f->dir, "%s", (dir ? dir : ""));
    /* 後ろから積むと、先頭の項目から処理する（山は後ろから取り出す） */
    for (unsigned i = n; ((i--) > 0);) {
        const char *nm = items[i].name;
        if (((!nm) || (!(*nm))))
            continue;
        char p[FDEL_PATH + 1];
        if ((!join_path(f->dir, nm, p))) {
            free_job(f);
            if (why)
                *why = "the path is too long";
            return false;
        }
        if ((!push(f, p, (items[i].is_dir ? E_DIR : E_FILE), why))) {
            free_job(f);
            return false;
        }
    }
    ops->select();
    F = f;
    return true;
}

void fdel_cancel(void) {
    if ((F && (!F->done)))
        F->cancel = true;
}

void fdel_status(char *buf, unsigned n) {
    if ((((!F) || (!buf)) || (!n))) {
        if ((buf && n))
            buf[0] = 0;
        return;
    }
    snprintf(buf, n, "deleting %.52s (%u files, %u folders)", F->path, F->files,
             F->folders);
}

void fdel_app_time(void) {
    fdel_t *f = F;
    if (((!f) || f->done))
        return;
    if ((f->phase == PH_LIST)) {
        if ((!fd_list_done))
            return;
        fd_list_done = false;
        if (f->cancel) {
            f->ok = false;
            snprintf(f->msg, sizeof f->msg,
                     "delete stopped after %u file(s), %u folder(s)", f->files,
                     f->folders);
            f->phase = PH_DONE;
            f->done = true;
            free_list_bufs(f);
            return;
        }
        if ((!fd_list_ok)) {
            fail(f, "could not read the folder");
            return;
        }
        process_list(f);
        free_list_bufs(f); // 削除の前に SRAM を空ける
        if (f->done)
            return;
        f->phase = PH_NEXT;
    } else if ((f->phase == PH_DELETE)) {
        if ((!fd_del_done))
            return;
        fd_del_done = false;
        if (f->cancel) {
            f->ok = false;
            snprintf(f->msg, sizeof f->msg,
                     "delete stopped after %u file(s), %u folder(s)", f->files,
                     f->folders);
            f->phase = PH_DONE;
            f->done = true;
            return;
        }
        if ((!fd_del_ok)) {
            fail(f, (fd_del_why ? fd_del_why : "the drive refused"));
            return;
        }
        if (f->current_dir) {
            f->folders++;
            if (f->n_dirs)
                f->n_dirs--;
        } else
            f->files++;
        f->phase = PH_NEXT;
    }
    if ((f->phase == PH_NEXT))
        next_step(f);
}

bool fdel_result(bool *ok, char *text, unsigned n) {
    if (((!F) || (!F->done)))
        return false;
    if (ok)
        *ok = F->ok;
    if ((text && n))
        snprintf(text, n, "%s", F->msg);
    free_job(F);
    F = NULL;
    return true;
}
