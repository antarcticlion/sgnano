// ファイラー: 書庫の中を見る・展開する・圧縮する（2026-11-17、farc.h）
#include "filer/farc.h"
#include "filer/filer.h"
#include "filer/fstr.h"
#include "input/keycode.h"
#include "archive/arcfw.h"
#include "mem/appmem.h"
#include "pico/stdlib.h"
#include "psram/psram.h"
#include "rtos/m33beatos.h"
#include "ruby/rbfs.h"
#include "video/text.h"
#include "video/vga.h"

#include <stdio.h>
#include <string.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define STACK_BYTES (32u * 1024u) // bzip2 の圧縮は局所の表に数 KB 使う
#define CHUNK 256u                // 一覧の項目を 256 個ずつ取る
#define CHUNKS 16u                // 4096 個まで
#define PATHS_MAX 32u

#define C_BOX TATTR(15, 1)
#define C_TITLE TATTR(0, 14)
#define C_SEL TATTR(1, 15)
#define C_DIR TATTR(14, 1)
#define C_DIM TATTR(7, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(15, 4)
#define L_X 2u
#define L_Y 2u
#define L_W 76u
#define L_H 25u
#define L_ROWS (L_H - 5u)
#define P_X 4u
#define P_Y 9u
#define P_W 72u
#define P_H 10u
// 進み具合の窓の中の文の位置: 枠（外周のセルの属性）を潰さないよう全角 1 字ぶん右へ、
// 右端も同じだけ空ける（2026-12-05 ユーザー指示）
#define P_TX (P_X + 2u)
#define P_TW (P_W - 4u)

typedef struct {
    char name[200];
    uint64_t size;
    uint32_t mtime;
    bool dir;
} fent_t;
enum { J_NONE = 0, J_LIST, J_EXTRACT, J_CREATE };

typedef struct {
    mb_task_t tcb;
    uint8_t *stack_nc;
    uint32_t *stack;
    int job;
    volatile bool running, done, canceled;
    bool finished, dirty, closed, fb_was;
    int rc;
    char why[100];
    uint64_t start_us, end_us;
    // 書庫と行き先
    char arc[260], dest[260], only[200];
    // 作成
    int kind;
    arc_fmt_t method;
    char (*paths)[260];
    unsigned npaths;
    // 一覧
    fent_t *ch[CHUNKS];
    unsigned n;
    bool more;
    unsigned sel, top;
    bool view; // view = 一覧の窓（展開のあとも戻る）
    uint64_t total_size;
    // 進み
    volatile uint64_t done_bytes, last_out, total_bytes;
    volatile unsigned items;
    char cur[120];
    unsigned last_pct, last_sec;
    unsigned files;
} farc_t;
static farc_t *A;
static bool closed_once;
static char summary[160];

static fent_t *ent(unsigned i) {
    return (&A->ch[(i / CHUNK)][(i % CHUNK)]);
}
static uint64_t elapsed_us(void) {
    const uint64_t e = (((A->done && A->end_us) ? A->end_us : time_us_64()));
    return (((e > A->start_us) ? (e - A->start_us) : 0));
}
static void fmt_t(char *o, unsigned n, uint64_t s) {
    const unsigned h = (unsigned)(s / 3600u), m = (unsigned)((s / 60u) % 60u),
                   x = (unsigned)(s % 60u);
    if (h)
        snprintf(o, n, "%u:%02u:%02u", h, m, x);
    else
        snprintf(o, n, "%u:%02u", m, x);
}
static void fmt_size(char *o, unsigned n, uint64_t v) {
    if ((v < 10000u))
        snprintf(o, n, "%u", (unsigned)v);
    else if ((v < (10000u * 1024u)))
        snprintf(o, n, "%uK", (unsigned)((v + 1023u) / 1024u));
    else
        snprintf(o, n, "%u.%uM", (unsigned)(v / (1024u * 1024u)),
                 (unsigned)(((v % (1024u * 1024u)) * 10u) / (1024u * 1024u)));
}

// ---- タスク ----
static bool tick(void *u, uint64_t in, uint64_t out, const char *name) {
    (void)u;
    const uint64_t v = ((
        (A->job == J_CREATE)
            ? in
            : out)); // 作るときは読んだ量、展開は書いた量で数える（流しごとに 0 から）
    if ((v >= A->last_out))
        A->done_bytes += ((v - A->last_out));
    else
        A->done_bytes += v;
    A->last_out = v;
    if ((name && strcmp(name, A->cur))) {
        snprintf(A->cur, sizeof A->cur, "%s", name);
        A->items++;
        A->last_out = 0;
    }
    return (!A->canceled);
}
static int list_cb(void *u, const arcfw_entry_t *e) {
    (void)u;
    if ((A->n >= (CHUNK * CHUNKS))) {
        A->more = true;
        return 0;
    }
    const unsigned c = ((A->n / CHUNK));
    if (((!A->ch[c]) &&
         (!(A->ch[c] = (fent_t *)app_alloc_psram_high((CHUNK * sizeof(fent_t)),
                                                      4, "archive list"))))) {
        A->more = true;
        return 0;
    }
    fent_t *f = ent((A->n++));
    snprintf_clip(f->name, sizeof f->name, "%s", e->name);
    f->size = e->size;
    f->mtime = e->mtime;
    f->dir = e->is_dir;
    if ((!e->is_dir))
        A->total_size += e->size;
    return ((A->canceled ? ARC_ECANCEL : 0));
}
static void job_task(void *arg) {
    (void)arg;
    int r;
    if ((A->job == J_LIST))
        r = arcfw_list(A->arc, list_cb, NULL);
    else if ((A->job == J_EXTRACT))
        r = arcfw_extract(A->arc, A->dest, (A->only[0] ? A->only : NULL), 0,
                          tick, NULL, (&A->files));
    else {
        const char *pp[PATHS_MAX] = {0};
        // 進み具合の見込み（ファイルの大きさの合計。フォルダは数えない）。ファイラーのタスクで調べるとアプリのループが止まるので、ここで
        uint64_t tot = 0;
        for (unsigned i = 0; (i < A->npaths); (i++)) {
            pp[i] = A->paths[i];
            rbfs_st_t st;
            if (((!rbfs_stat_ex(pp[i], (&st))) && (!st.is_dir)))
                tot += st.size;
        }
        A->total_bytes = tot;
        r = arcfw_create(A->arc, A->kind, A->method, 6, pp, A->npaths, tick,
                         NULL, (&A->files));
    }
    const char *w = arcfw_last_why();
    snprintf(A->why, sizeof A->why, "%s", (w ? w : arc_strerror(r)));
    A->rc = r;
    A->end_us = time_us_64();
    A->done = true;
}
static bool start_job(int job, const char **why) {
    A->job = job;
    A->running = true;
    A->done = false;
    A->finished = false;
    A->canceled = false;
    A->rc = 0;
    A->why[0] = 0;
    A->done_bytes = ((A->last_out = 0));
    A->items = 0;
    A->cur[0] = 0;
    A->files = 0;
    A->last_pct = 999;
    A->last_sec = 999;
    A->start_us = time_us_64();
    A->end_us = 0;
    if ((!A->stack_nc)) {
        A->stack_nc = app_alloc_psram_high(STACK_BYTES, 8, "archive stack");
        if ((!A->stack_nc)) {
            *why = "no PSRAM for the archive task";
            A->running = false;
            return false;
        }
        A->stack = (uint32_t *)(((uintptr_t)A->stack_nc - PSRAM_NOCACHE_BASE) +
                                PSRAM_CACHED_BASE);
    }
    if ((mb_task_create((&A->tcb), "archive", job_task, NULL, A->stack,
                        STACK_BYTES, 20) != MB_OK)) {
        *why = "could not start the archive task";
        A->running = false;
        return false;
    }
    A->dirty = true;
    return true;
}
static void free_all(void) {
    if ((!A))
        return;
    if ((A->running && (A->tcb.state != MB_T_DEAD)))
        (void)mb_task_delete((&A->tcb));
    if (A->stack_nc)
        app_free_psram(A->stack_nc);
    for (unsigned i = 0; (i < CHUNKS); (i++))
        if (A->ch[i])
            app_free_psram(A->ch[i]);
    if (A->paths)
        app_free_psram(A->paths);
    if (A->fb_was)
        vga_set_fb_visible(true);
    app_free(A);
    A = NULL;
}
static bool begin(const char *abs, const char *dest, const char **why) {
    *why = NULL;
    if (A) {
        *why = "an archive job is already running";
        return false;
    }
    A = (farc_t *)app_alloc_high(sizeof *A, 4, "archive job");
    if ((!A)) {
        *why = "no memory";
        return false;
    }
    memset(A, 0, sizeof *A);
    snprintf(A->arc, sizeof A->arc, "%s", abs);
    snprintf(A->dest, sizeof A->dest, "%s", (dest ? dest : ""));
    summary[0] = 0;
    A->fb_was = vga_fb_visible();
    vga_set_fb_visible(false); // タスクがアプリ時間の外で PSRAM に書く
    return true;
}

bool farc_open(const char *abs, const char *dest, const char **why) {
    if ((!begin(abs, dest, why)))
        return false;
    A->view = true;
    if ((!start_job(J_LIST, why))) {
        free_all();
        return false;
    }
    printf("[filer] archive: list %s\n", abs);
    return true;
}
bool farc_extract(const char *abs, const char *dest, const char *only,
                  const char **why) {
    if ((!begin(abs, dest, why)))
        return false;
    snprintf(A->only, sizeof A->only, "%s", (only ? only : ""));
    if ((!start_job(J_EXTRACT, why))) {
        free_all();
        return false;
    }
    printf("[filer] archive: extract %s -> %s\n", abs, dest);
    return true;
}
bool farc_create(const char *out_abs, int kind, arc_fmt_t method,
                 const char *const *paths, unsigned n, const char **why) {
    if (((!n) || (n > PATHS_MAX))) {
        *why = ((n ? "too many items (32 at most)" : "nothing to compress"));
        return false;
    }
    if ((!begin(out_abs, NULL, why)))
        return false;
    A->paths =
        (char (*)[260])app_alloc_psram_high((n * 260u), 4, "archive paths");
    if ((!A->paths)) {
        free_all();
        *why = "no memory";
        return false;
    }
    for (unsigned i = 0; (i < n); (i++))
        snprintf(A->paths[i], 260, "%s", paths[i]);
    A->npaths = n;
    A->kind = kind;
    A->method = method;
    if ((!start_job(J_CREATE, why))) {
        free_all();
        return false;
    }
    printf("[filer] archive: create %s (%u items)\n", out_abs, n);
    return true;
}
bool farc_active(void) {
    return ((A != NULL));
}
bool farc_busy(void) {
    return (((A && A->running) && (!A->done)));
}
bool farc_take_dirty(void) {
    if (((!A) || (!A->dirty)))
        return false;
    A->dirty = false;
    return true;
}
bool farc_closed(void) {
    const bool r = closed_once;
    closed_once = false;
    return r;
}
bool farc_result(char *out, unsigned n) {
    if ((!summary[0]))
        return false;
    snprintf(out, n, "%s", summary);
    summary[0] = 0;
    return true;
}
bool farc_is_archive(const char *name) {
    bool tar = false;
    const int k = arc_detect_name(name, (&tar));
    return ((k >= 0));
}

void farc_app_time(void) {
    if ((!A))
        return;
    if ((A->running && A->done)) {
        A->running = false;
        printf("[filer] archive job %d: %d %s\n", A->job, A->rc,
               (A->rc ? A->why : "ok"));
        if ((A->job == J_LIST)) {
            if ((A->rc && (A->rc != ARC_ECANCEL))) {
                A->finished = true;
                // 一覧が読めなかった: 理由を出して何かキーで閉じる
            } else if ((A->rc == ARC_ECANCEL)) {
                closed_once = true;
                free_all();
                return;
            }
        } else
            A->finished = true;
        A->dirty = true;
        return;
    }
    if ((!A->running))
        return;
    const uint64_t tot =
        (((A->job == J_EXTRACT) ? (A->only[0] ? 0 : A->total_size)
                                : A->total_bytes));
    const unsigned pct =
        ((tot ? (unsigned)((A->done_bytes * 100u) / tot) : 0u));
    if ((pct != A->last_pct)) {
        A->last_pct = pct;
        A->dirty = true;
    }
    const unsigned sec = (unsigned)(elapsed_us() / 1000000u);
    if ((sec != A->last_sec)) {
        A->last_sec = sec;
        A->dirty = true;
    }
}

static void box(unsigned x, unsigned y, unsigned w, unsigned h,
                const char *title) {
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    for (unsigned k = 0; (k < w); (k++))
        text_put((x + k), y, ' ', C_TITLE);
    text_puts_clip((x + 2u), y, title, (w - 4u), C_TITLE);
    filer_frame(x, y, w, h);
}
static const char *base_of(const char *p) {
    const char *b = strrchr(p, '/');
    return ((b ? (b + 1) : p));
}
static void draw_list(void) {
    char l[TEXT_COLS * 3], s[24], t[24];
    snprintf(l, sizeof l, L("書庫: %s"), base_of(A->arc));
    box(L_X, L_Y, L_W, L_H, l);
    if (A->running) {
        text_puts_clip((L_X + 2u), (L_Y + 2u), L("読み込み中…（ESC でやめる）"),
                       (L_W - 4u), C_BOX);
        return;
    }
    fmt_size(s, sizeof s, A->total_size);
    snprintf(l, sizeof l, L(" %u 項目%s  合計 %s バイト  展開先: %s"), A->n,
             (A->more ? "+" : ""), s, A->dest);
    text_puts_clip((L_X + 1u), (L_Y + 1u), l, (L_W - 2u), C_DIM);
    if ((A->sel >= A->n))
        A->sel = ((A->n ? (A->n - 1u) : 0u));
    if ((A->sel < A->top))
        A->top = A->sel;
    if ((A->sel >= (A->top + L_ROWS)))
        A->top = (((A->sel - L_ROWS) + 1u));
    for (unsigned r = 0; (r < L_ROWS); (r++)) {
        const unsigned i = ((A->top + r));
        if ((i >= A->n))
            break;
        const fent_t *f = ent(i);
        const uint32_t a = (((i == A->sel) ? C_SEL : (f->dir ? C_DIR : C_BOX)));
        for (unsigned k = 1; (k < (L_W - 1u)); (k++))
            text_put((L_X + k), ((L_Y + 2u) + r), ' ', a);
        snprintf(l, sizeof l, "%s%s", f->name, (f->dir ? "/" : ""));
        text_puts_clip((L_X + 2u), ((L_Y + 2u) + r), l, 46u, a);
        if ((!f->dir)) {
            fmt_size(s, sizeof s, f->size);
            text_puts_clip(((L_X + 49u) + (8u - (unsigned)strlen(s))),
                           ((L_Y + 2u) + r), s, 8u, a);
        }
        if (f->mtime) {
            const uint32_t v = ((f->mtime + (9u * 3600u)));
            const int64_t z = (((int64_t)(v / 86400u) + 719468)),
                          era = ((z / 146097)), doe = ((z - (era * 146097)));
            const int64_t yoe = (((((doe - (doe / 1460)) + (doe / 36524)) -
                                   (doe / 146096)) /
                                  365)),
                          doy = ((doe -
                                  (((365 * yoe) + (yoe / 4)) - (yoe / 100)))),
                          mp = ((((5 * doy) + 2) / 153));
            const int d = (int)((doy - (((153 * mp) + 2) / 5)) + 1),
                      m = (int)((mp < 10) ? (mp + 3) : (mp - 9)),
                      y = (int)((yoe + (era * 400)) + (m <= 2));
            snprintf_clip(t, sizeof t, "%04d-%02d-%02d %02u:%02u", y, m, d,
                          (unsigned)((v / 3600u) % 24u),
                          (unsigned)((v / 60u) % 60u));
            text_puts_clip((L_X + 58u), ((L_Y + 2u) + r), t, 16u, a);
        }
    }
    text_puts_clip((L_X + 1u), ((L_Y + L_H) - 2u),
                   L(" Enter 項目を展開  X 全部を展開  ↑↓ 動かす  ESC 閉じる"),
                   (L_W - 2u), C_DIM);
}
static void draw_progress(void) {
    char l[TEXT_COLS * 3], et[24];
    const char *what =
        (((A->job == J_CREATE) ? L("圧縮")
                               : ((A->job == J_LIST) ? L("一覧") : L("展開"))));
    snprintf_clip(l, sizeof l, " %s: %s", what, base_of(A->arc));
    box(P_X, P_Y, P_W, P_H, l);
    snprintf_clip(l, sizeof l, " %s",
                  ((A->job == J_CREATE) ? A->arc : A->dest));
    text_puts_clip(P_TX, (P_Y + 1u), l, P_TW, C_BOX);
    const uint64_t tot =
        (((A->job == J_EXTRACT) ? (A->only[0] ? 0 : A->total_size)
                                : A->total_bytes));
    unsigned pct = ((tot ? (unsigned)((A->done_bytes * 100u) / tot) : 0u));
    if (((pct > 99u) && (!A->done)))
        pct = 99u;
    if ((A->done && (!A->rc)))
        pct = 100u;
    const unsigned bx = ((P_X + 2u)), bw = ((P_W - 4u));
    for (unsigned k = 0; (k < bw); (k++))
        text_put((bx + k), (P_Y + 3u), ' ',
                 (((tot || A->done) && (((k * 100u) / bw) < pct)) ? C_BAR_ON
                                                                  : C_BAR_OFF));
    fmt_t(et, sizeof et, elapsed_us() / 1000000u);
    if (A->done) {
        const char *t = ((A->rc ? ((A->rc == ARC_ECANCEL) ? L("中止しました")
                                                          : L("失敗しました"))
                                : L("終了しました")));
        unsigned tw = 0;
        for (const char *q = t; (*q); (q++))
            if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u));
        text_puts((bx + ((bw > tw) ? ((bw - tw) / 2u) : 0u)), (P_Y + 3u), t,
                  ((A->rc && (A->rc != ARC_ECANCEL)) ? C_WARN : C_BAR_ON));
        if ((!A->rc))
            snprintf(l, sizeof l,
                     ((A->job == J_CREATE) ? L(" 合計 %s   %u 項目")
                                           : L(" 合計 %s   %u ファイル")),
                     et, A->files);
        else if ((A->rc == ARC_ECANCEL))
            snprintf(l, sizeof l,
                     L(" 中止しました（%s。書きかけのファイルは消しました）"),
                     et);
        else
            snprintf(l, sizeof l, L(" できませんでした（%s）: %s"), et, A->why);
        text_puts_clip(P_TX, (P_Y + 4u), l, P_TW,
                       ((A->rc && (A->rc != ARC_ECANCEL)) ? C_WARN : C_BOX));
        text_puts_clip(P_TX, (P_Y + 8u), L(" 何かキーを押すと閉じます"), P_TW,
                       C_BOX);
    } else {
        char s[24];
        fmt_size(s, sizeof s, A->done_bytes);
        if (tot)
            snprintf(l, sizeof l, L(" %u%%   経過 %s   %s バイト%s"), pct, et,
                     s, (A->canceled ? L("（止めています）") : ""));
        else
            snprintf(l, sizeof l, L(" 経過 %s   %s バイト%s"), et, s,
                     (A->canceled ? L("（止めています）") : ""));
        text_puts_clip(P_TX, (P_Y + 4u), l, P_TW, C_BOX);
        snprintf(l, sizeof l, " %s", A->cur);
        text_puts_clip(P_TX, (P_Y + 5u), l, P_TW, C_DIM);
        text_puts_clip(P_TX, (P_Y + 8u),
                       L(" ESC: 止める（書きかけのファイルは消します）"), P_TW,
                       C_BOX);
    }
}
void farc_draw(void) {
    if ((!A))
        return;
    if (((A->job == J_LIST) && (!(A->finished && A->rc))))
        draw_list(); // 一覧（読み込み中も）
    else
        draw_progress(); // 展開・圧縮の進みと結果、一覧が読めなかったとき
}
bool farc_key(int key) {
    if ((!A))
        return false;
    if (A->running) {
        if ((key == KEY_ESC)) {
            A->canceled = true;
            A->dirty = true;
        }
        return true;
    }
    if ((A->finished &&
         ((A->job != J_LIST) ||
          A->rc))) { // 終わりの窓: 何かキーで閉じる（一覧から始めたときは一覧へ戻る）
        if (A->rc)
            snprintf(summary, sizeof summary, L("書庫: %s 失敗（%s）"),
                     base_of(A->arc), A->why);
        else
            snprintf(summary, sizeof summary,
                     ((A->job == J_CREATE) ? L("圧縮: %s（%u 項目）")
                                           : L("展開: %s（%u ファイル）")),
                     base_of(A->arc), A->files);
        if ((A->view && (A->job != J_LIST))) {
            A->job = J_LIST;
            A->finished = false;
            A->rc = 0;
            A->dirty = true;
            closed_once = true;
            return true;
        }
        closed_once = true;
        free_all();
        return true;
    }
    // 一覧の窓
    switch (key) {
    case KEY_UP:
        A->sel = ((A->sel ? (A->sel - 1u) : (A->n ? (A->n - 1u) : 0u)));
        break; // 上下は端で回る（一覧と同じ）
    case KEY_DOWN:
        A->sel = ((((A->sel + 1u) < A->n) ? (A->sel + 1u) : 0u));
        break;
    case KEY_PGUP:
        A->sel = (((A->sel > L_ROWS) ? (A->sel - L_ROWS) : 0u));
        break;
    case KEY_PGDN:
        A->sel = ((((A->sel + L_ROWS) < A->n) ? (A->sel + L_ROWS)
                                              : (A->n ? (A->n - 1u) : 0u)));
        break;
    case KEY_HOME:
        A->sel = 0;
        break;
    case KEY_END:
        A->sel = ((A->n ? (A->n - 1u) : 0u));
        break;
    case KEY_ENTER:
    case 'x':
    case 'X': {
        const char *why = NULL;
        if (((key == KEY_ENTER) && A->n))
            snprintf(A->only, sizeof A->only, "%s", ent(A->sel)->name);
        else
            A->only[0] = 0;
        if ((!start_job(J_EXTRACT, (&why)))) {
            snprintf(summary, sizeof summary, "archive: %s", why);
        }
        break;
    }
    case KEY_ESC:
    case 'q':
    case 'Q':
        closed_once = true;
        free_all();
        return true;
    default:
        break;
    }
    if (A)
        A->dirty = true;
    return true;
}
