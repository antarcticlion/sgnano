// ファイラーのコピー・移動の行き先を選ぶ窓（2026-10-18、ユーザー指示）。
//
// 一覧の場所（2〜26 行目）に重ねて、行き先にできるドライブの並びと、いまのドライブのフォルダの木を出す。
// 左右でドライブを替え、上下で行き先のフォルダを選び、Enter で決める（ESC でやめる）。**木ははじめから全部開いて出す**: ドライブを
// 替えるたびに、根から表示の順にフォルダの一覧を読み、中のフォルダを名前の順に並べて親のすぐ後ろへ差し込む（読み終えると、全部開いた
// 木の順になっている）。入りきらなければ上下にスクロールし、上端・下端でさらに上下を押すと続けてスクロールする。
// 【置き場】木（ノード TREE_MAX 個と名前の置き場）は PSRAM（アプリ時間にだけ書く）。一覧の受け場は SRAM（FAT の一覧は USB の完了の中で書く）。
// 完了の受け口（ftree_list_cb）だけ SRAM、ほかはフラッシュ（アプリ時間だけ）。
// 【読み方】FAT・フロッピーは usbfat_list、exFAT・NTFS は fs_list（ファイラーが開いている枠 0 のボリュームならそれを、ほかは枠 1 を開く。
// 窓を閉じるか別のドライブへ移るとき、枠 1 は閉じる）。
#include "filer/fstr.h"
#include "filer/ftree.h"
#include "filer/filer.h"
#include "filer/fcopy.h"
#include "fs/fs_int.h"
#include "input/keycode.h"
#include "input/usbfat.h"
#include "input/usbpart.h"
#include "input/isofs.h"
#include "mem/appmem.h"
#include "pico.h" // __not_in_flash_func
#include "video/text.h"

#include <stdio.h>
#include <string.h>

#define TREE_MAX 1024u           // ノードの数（ルートも含む）
#define POOL_BYTES (64u * 1024u) // 名前の置き場（UTF-8）
#define LIST_MAX 512u            // 1 つのフォルダから読む項目の数
#define LIST_POOL (12u * 1024u)
#define DEPTH_MAX                                                              \
    31u // 深さ（FAT のパスは 32 段まで。行き先のフォルダの下に 1 段足すので 31。2026-11-08）
#define PATH_BYTES 255u

#define ROW_TITLE 2u
#define ROW_DRIVES 3u
#define ROW_TREE 4u
#define TREE_ROWS 22u // 4〜25 行目
#define ROW_STATUS 26u
#define C_BOX TATTR(15, 1)
#define C_CUR TATTR(0, 13)
#define C_DRV TATTR(15, 1)
#define C_DRV_CUR TATTR(1, 14)
#define C_DIM TATTR(7, 1)

typedef struct {
    uint32_t name_off;
    uint8_t depth, listed;
    uint16_t lines;
} node_t; // lines: 木の線（bit L = 深さ L の段に、後ろの兄弟がある。set_lines）

typedef struct {
    ftree_drive_t drv[FTREE_DRIVES];
    unsigned n_drv, cur_drv;
    char title[24];
    node_t *nodes; // PSRAM
    char *pool;    // PSRAM
    unsigned n, pool_used;
    int want; // 次に開く（一覧を読む）ノード（-1 = なし。2026-10-24: はじめは根だけ、ほかは Space で）
    int reading;   // 一覧を読んでいるノード（-1 = なし。受け場を使っている）
    bool stop;     // ESC で展開を止めた: 読んでいる一覧が届いても使わない
    bool stop_dlg; // 「展開を止めました」の窓
    bool truncated, walking, failed;
    const char *why;
    usbfat_list_t lst; // 受け場（SRAM）
    fsvol_t *vol;
    bool vol_ours, vol_wait;
    uint16_t order
        [LIST_MAX]; // 並べ替えの作業（スタックに置かない。アプリのスタックは 4KB）
    int switch_to; // 一覧を読んでいる間に替えたドライブ（読み終えてから替える。-1 = なし）
    unsigned cursor, top;
    bool dirty, done;
    bool drawn; // 窓を一度描いた（描く前にフォルダを読み始めない。2026-10-29）
    bool lines_dirty; // 木が変わった: 線を数え直す（ftree_draw で）
    int result;       // 決めたドライブ（-1 = やめた）
    char rpath[PATH_BYTES + 1];
} tree_t;
static tree_t *T; // 開いている間だけ（app_alloc）

static volatile bool list_done, list_ok;
static void __not_in_flash_func(ftree_list_cb)(bool ok, const char *why) {
    (void)why;
    list_ok = ok;
    list_done = true;
} // USB の完了の中から（SRAM）

bool ftree_active(void) {
    return ((T != NULL));
}
bool ftree_take_dirty(void) {
    if (((!T) || (!T->dirty)))
        return false;
    T->dirty = false;
    return true;
}

static const char *node_name(unsigned i) {
    return ((T->pool + T->nodes[i].name_off));
}

// ノード i のパス（ドライブの中、"" = ルート）
static bool node_path(unsigned i, char *out, unsigned n) {
    const char *parts[DEPTH_MAX + 1];
    unsigned np = 0;
    unsigned want = T->nodes[i].depth;
    if (want)
        parts[(np++)] = node_name(i);
    for (int j = ((int)i - 1); ((j >= 0) && (want > 1u)); (j--))
        if ((T->nodes[j].depth == (want - 1u))) {
            parts[(np++)] = node_name((unsigned)j);
            want--;
        }
    unsigned len = 0;
    out[0] = 0;
    for (int k = ((int)np - 1); (k >= 0); (k--)) {
        const unsigned l = (unsigned)strlen(parts[k]);
        if ((((len + l) + 2u) > n))
            return false;
        if (len)
            out[(len++)] = '/';
        memcpy((out + len), parts[k], l);
        len += l;
        out[len] = 0;
    }
    return true;
}

static void close_vol(void) {
    if (((T->vol_ours && T->vol) && (!fs_busy(T->vol))))
        fs_close(T->vol);
    T->vol = NULL;
    T->vol_ours = false;
    T->vol_wait = false;
}

// いまのドライブの木を読み始める（根だけのノードから）
static void start_walk(void) {
    close_vol();
    T->n = 1;
    T->pool_used = 1;
    T->pool[0] = 0;
    T->nodes[0].name_off = 0;
    T->nodes[0].depth = 0;
    T->nodes[0].listed = 0;
    T->want = 0;
    T->reading = -1;
    T->stop = false;
    T->truncated = false;
    T->failed = false;
    T->why = NULL;
    T->walking = true; // 根だけを開く
    T->cursor = ((T->top = 0));
    list_done = false;
    const ftree_drive_t *d = (&T->drv[T->cur_drv]);
    if ((d->kind == FCOPY_DST_FS)) {
        fsvol_t *v0 = fs_vol(0);
        if (((v0 && (v0->msc == d->idx)) && (v0->part_lba == d->plba)))
            T->vol = v0;
        else {
            if (fs_vol(1)) {
                T->failed = true;
                T->walking = false;
                T->why = "another volume is open (busy)";
                return;
            }
            T->vol = fs_open(1, d->idx, d->plba, d->fstype);
            if ((!T->vol)) {
                T->failed = true;
                T->walking = false;
                T->why = "could not open the volume (no memory?)";
                return;
            }
            T->vol_ours = true;
        }
        T->vol_wait = true;
    }
    T->dirty = true;
}

bool ftree_open(const ftree_drive_t *drv, unsigned n, unsigned first,
                const char *title) {
    if ((T || (!n)))
        return false;
    T = app_alloc(sizeof *T, 4, "copy tree");
    if ((!T))
        return false;
    memset(T, 0, sizeof *T);
    T->nodes =
        app_alloc_psram_high((TREE_MAX * sizeof(node_t)), 4, "copy tree nodes");
    T->pool = app_alloc_psram_high(POOL_BYTES, 4, "copy tree names");
    // 一覧の受け場は SRAM。exFAT・NTFS を開くと SRAM が細かくなるので、入る大きさまで段階的に落とす（2026-11-09。
    // 128/4KB でも足りないときは 64/2KB、32/1KB。読み切れないフォルダは「一部だけ」と出す）。
    // 行き先に exFAT・NTFS があれば、そのボリューム（1 つ約 6KB）を開く場所を残すため、はじめから 128/4KB まで落とす
    static const struct {
        uint16_t ents;
        uint16_t pool_kb;
    } sizes[] = {
        {LIST_MAX, 12}, {256, 8}, {128, 4}, {64, 2}, {32, 1},
    };
    bool fs_dst = false;
    for (unsigned i = 0; ((i < n) && (i < FTREE_DRIVES)); (i++))
        if ((drv[i].kind == FCOPY_DST_FS))
            fs_dst = true;
    bool list_alloc = false;
    for (unsigned i = (fs_dst ? 2u : 0u);
         (i < (sizeof sizes / sizeof sizes[0])); (i++)) {
        const unsigned ents = sizes[i].ents,
                       pool = (((unsigned)sizes[i].pool_kb * 1024u));
        T->lst.ents =
            app_alloc((ents * sizeof(usbfat_dirent_t)), 4, "copy tree list");
        T->lst.pool = app_alloc(pool, 4, "copy tree list names");
        if ((T->lst.ents && T->lst.pool)) {
            T->lst.max = ents;
            T->lst.pool_size = pool;
            list_alloc = true;
            break;
        }
        if (T->lst.ents) {
            app_free(T->lst.ents);
            T->lst.ents = NULL;
        }
        if (T->lst.pool) {
            app_free(T->lst.pool);
            T->lst.pool = NULL;
        }
    }
    if ((((!T->nodes) || (!T->pool)) || (!list_alloc))) {
        if (T->nodes)
            app_free_psram(T->nodes);
        if (T->pool)
            app_free_psram(T->pool);
        if (T->lst.ents)
            app_free(T->lst.ents);
        if (T->lst.pool)
            app_free(T->lst.pool);
        app_free(T);
        T = NULL;
        return false;
    }
    T->n_drv = (((n < FTREE_DRIVES) ? n : FTREE_DRIVES));
    memcpy(T->drv, drv, (T->n_drv * sizeof *drv));
    T->cur_drv = (((first < T->n_drv) ? first : 0));
    snprintf(T->title, sizeof T->title, "%s", title);
    T->result = -1;
    T->switch_to = -1;
    start_walk();
    return true;
}

static void free_all(void) {
    close_vol();
    app_free_psram(T->nodes);
    app_free_psram(T->pool);
    app_free(T->lst.ents);
    app_free(T->lst.pool);
    app_free(T);
    T = NULL;
}

static bool in_flight(void) {
    return (((T->reading >= 0) && (!list_done)));
} // 受け場を使っている

bool ftree_result(int *drive, char *path, unsigned n) {
    if (((!T) || (!T->done)))
        return false;
    if (in_flight())
        return false; // 読んでいる一覧が終わるまで（受け場を返せない）
    if ((T->vol && fs_busy(T->vol)))
        return false;
    *drive = T->result;
    snprintf(path, n, "%s", T->rpath);
    free_all();
    return true;
}

// 名前の大文字小文字を区別しない比べ（ASCII だけ。日本語などはバイトの順）
static int name_cmp(const char *a, const char *b) {
    for (;; (a++), (b++)) {
        int x = (unsigned char)(*a), y = (unsigned char)(*b);
        if (((x >= 'A') && (x <= 'Z')))
            x += 32;
        if (((y >= 'A') && (y <= 'Z')))
            y += 32;
        if (((x != y) || (!x)))
            return ((x - y));
    }
}

// 読み終えた一覧から、ノード p の下のフォルダを名前の順に p のすぐ後ろへ差し込む
static void insert_children(unsigned p) {
    const unsigned depth = ((T->nodes[p].depth + 1u));
    uint16_t *idx = T->order;
    unsigned m = 0;
    for (unsigned k = 0; (k < T->lst.n); (k++)) {
        const usbfat_dirent_t *e = (&T->lst.ents[k]);
        const char *nm = ((T->lst.pool + e->name_off));
        if ((((!(e->attr & USBFAT_ATTR_DIR)) || (!strcmp(nm, "."))) ||
             (!strcmp(nm, ".."))))
            continue;
        unsigned j = (m++); // 挿入の並べ替え（512 個まで）
        while (
            (j && (name_cmp((T->lst.pool + T->lst.ents[idx[(j - 1u)]].name_off),
                            nm) > 0))) {
            idx[j] = idx[(j - 1u)];
            j--;
        }
        idx[j] = (uint16_t)k;
    }
    if (T->lst.truncated)
        T->truncated = true;
    if ((!m))
        return;
    if (((T->n + m) > TREE_MAX)) {
        m = ((TREE_MAX - T->n));
        T->truncated = true;
    }
    memmove((&T->nodes[((p + 1u) + m)]), (&T->nodes[(p + 1u)]),
            (((T->n - p) - 1u) * sizeof(node_t)));
    unsigned put = 0;
    for (unsigned j = 0; (j < m); (j++)) {
        const char *nm = ((T->lst.pool + T->lst.ents[idx[j]].name_off));
        const unsigned l = (unsigned)strlen(nm);
        if ((((T->pool_used + l) + 1u) > POOL_BYTES)) {
            T->truncated = true;
            break;
        }
        memcpy((T->pool + T->pool_used), nm, (l + 1u));
        node_t *q = (&T->nodes[((p + 1u) + put)]);
        q->name_off = T->pool_used;
        q->depth = (uint8_t)depth;
        q->listed =
            (((depth >= DEPTH_MAX) ? 2u : 0u)); // 深すぎるものは読まない
        T->pool_used += ((l + 1u));
        put++;
    }
    if ((put < m))
        memmove((&T->nodes[((p + 1u) + put)]), (&T->nodes[((p + 1u) + m)]),
                (((T->n - p) - 1u) * sizeof(node_t)));
    T->n += put;
    T->lines_dirty = true;
}

// 開くノード（want）の一覧を始める。始められなければ（塞がっている）次のフレームにやり直す
static void list_next(void) {
    if ((((T->want < 0) || ((unsigned)T->want >= T->n)) ||
         T->nodes[T->want].listed)) {
        T->want = -1;
        T->walking = false;
        T->dirty = true;
        return;
    }
    const unsigned w = (unsigned)T->want;
    char p[PATH_BYTES + 1];
    if ((!node_path(w, p, sizeof p))) {
        T->nodes[w].listed = 2u;
        T->truncated = true;
        T->want = -1;
        return;
    }
    const ftree_drive_t *d = (&T->drv[T->cur_drv]);
    list_done = false;
    bool started;
    if ((d->kind == FCOPY_DST_FS))
        started = fs_list(T->vol, p, (&T->lst), ftree_list_cb);
    else {
        if (((usbfat_busy() || usbpart_busy()) || isofs_busy()))
            return; // USB ホストは 1 本（2026-10-29。区画の走査と取り合わない）
        if ((d->kind == FCOPY_DST_FDD))
            usbfat_use_floppy(true);
        else {
            usbfat_use_floppy(false);
            usbfat_use_msc(d->idx);
            usbfat_use_part_lba(d->plba);
        }
        started = usbfat_list(p, (&T->lst), ftree_list_cb);
    }
    if (started) {
        T->nodes[w].listed = 1u;
        T->reading = (int)w;
        T->want = -1;
    } // 読んでいる
}

// Space（2026-10-24 ユーザー指示）: 閉じているフォルダを開く（一覧を読む）、開いているフォルダを閉じる（下を木から外す。開き直すと読み直す）
static void toggle_node(unsigned i) {
    if (((T->walking || (T->reading >= 0)) || (i >= T->n)))
        return; // 読んでいる間は替えない（番号がずれる）
    node_t *nd = (&T->nodes[i]);
    if ((nd->listed == 2u)) {
        unsigned j = ((i + 1u));
        while (((j < T->n) && (T->nodes[j].depth > nd->depth)))
            j++;
        const unsigned m = (((j - i) - 1u));
        if (((!m) && (nd->depth >= DEPTH_MAX)))
            return; // 深すぎて開けないもの
        memmove((&T->nodes[(i + 1u)]), (&T->nodes[j]),
                ((T->n - j) * sizeof(node_t)));
        T->n -= m;
        nd->listed =
            0; // 名前の置き場は返さない（開き直すと足す。足りなくなれば「一部だけ」）
        if ((T->cursor > i))
            T->cursor = (((T->cursor >= j) ? (T->cursor - m) : i));
        T->lines_dirty = true;
    } else if (((nd->listed == 0) && (nd->depth < DEPTH_MAX))) {
        T->want = (int)i;
        T->walking = true;
        T->stop = false;
    }
    T->dirty = true;
}

void ftree_app_time(void) {
    if ((!T))
        return;
    if ((!T->drawn))
        return; // まず窓を描く（2026-10-29。描く前に読むとアプリ時間が埋まり、窓が出ない）
    if (((T->reading < 0) && (!T->walking)))
        return;
    if (T->vol_wait) { // exFAT・NTFS のボリュームを開き終えるのを待つ
        if ((!fs_ready(
                T->vol))) { // 開いている途中（fs_error は最後の誤りなので、開くまでだけ見る）
            if (fs_error(T->vol)) {
                T->failed = true;
                T->walking = false;
                T->why = fs_error(T->vol);
                T->dirty = true;
            }
            return;
        }
        if (fs_busy(T->vol))
            return;
        T->vol_wait = false;
    }
    if ((T->reading >= 0)) { // 読んでいる一覧が届いたか
        if ((!list_done))
            return;
        list_done = false;
        const unsigned r = (unsigned)T->reading;
        T->reading = -1;
        if (T->stop)
            T->nodes[r].listed =
                0; // ESC で止めた: 使わない（Space で開き直せる）
        else if (list_ok) {
            insert_children(r);
            T->nodes[r].listed = 2u;
        } else if ((r == 0)) {
            T->failed = true;
            T->walking = false;
            T->why = "could not read the root folder";
            T->dirty = true;
            return;
        } else
            T->nodes[r].listed =
                2u; // 読めなかったフォルダは開いたことにする（下は出さない）
        T->stop = false;
        T->walking = ((T->want >= 0));
        T->dirty = true;
        if (T->done) {
            T->walking = false;
            return;
        } // 決めた・やめた: 読み進めない
        if ((T->switch_to >= 0)) {
            T->cur_drv = (unsigned)T->switch_to;
            T->switch_to = -1;
            start_walk();
            return;
        }
    }
    if ((T->done || (!T->walking))) {
        T->walking = false;
        return;
    }
    list_next();
}

static void clamp_scroll(void) {
    if ((T->cursor >= T->n))
        T->cursor = ((T->n ? (T->n - 1u) : 0u));
    if ((T->cursor < T->top))
        T->top = T->cursor;
    if ((T->cursor >= (T->top + TREE_ROWS)))
        T->top = (((T->cursor - TREE_ROWS) + 1u));
}

bool ftree_key(int key) {
    if (((!T) || T->done))
        return ((T != NULL));
    if (T->stop_dlg) {
        T->stop_dlg = false;
        T->dirty = true;
        return true;
    } // 「展開を止めました」の窓: 何かキーで閉じる
    switch (key) {
    case ' ':
        toggle_node(T->cursor);
        break; // 開く・閉じる（2026-10-24）
    case KEY_LEFT:
    case KEY_RIGHT: // ドライブを替える（読んでいる途中なら、終わってから読み直す）
        if ((T->n_drv < 2u))
            break;
        {
            const unsigned base =
                (((T->switch_to >= 0) ? (unsigned)T->switch_to : T->cur_drv));
            const unsigned to =
                (((base + ((key == KEY_RIGHT) ? 1u : (T->n_drv - 1u))) %
                  T->n_drv));
            if ((in_flight() || (T->vol && fs_busy(T->vol))))
                T->switch_to =
                    (int)to; // 一覧を読んでいる: 読み終えてから替える
            else {
                T->cur_drv = to;
                T->switch_to = -1;
                start_walk();
            }
        }
        break;
    case KEY_UP:
        if (T->cursor)
            T->cursor--;
        break; // 上端でさらに上: スクロール（clamp_scroll）
    case KEY_DOWN:
        if (((T->cursor + 1u) < T->n))
            T->cursor++;
        break;
    case KEY_PGUP:
        T->cursor = (((T->cursor > TREE_ROWS) ? (T->cursor - TREE_ROWS) : 0u));
        break;
    case KEY_PGDN:
        T->cursor =
            ((((T->cursor + TREE_ROWS) < T->n) ? (T->cursor + TREE_ROWS)
                                               : (T->n ? (T->n - 1u) : 0u)));
        break;
    case KEY_HOME:
        T->cursor = 0;
        break;
    case KEY_END:
        T->cursor = ((T->n ? (T->n - 1u) : 0u));
        break;
    case KEY_ENTER:
        if ((T->failed || (!T->n)))
            break;
        if ((!node_path(T->cursor, T->rpath, sizeof T->rpath)))
            break;
        T->result = (int)T->cur_drv;
        T->done = true;
        break;
    case KEY_ESC: // 開いている途中なら止めて窓を出す。止まっていればやめる（2026-10-24 ユーザー指示）
        if ((T->walking || (T->reading >= 0))) {
            T->stop = ((T->reading >= 0));
            T->want = -1;
            T->walking = false;
            T->stop_dlg = true;
            if (T->vol_wait)
                T->walking =
                    false; // ボリュームを開いている途中: 開くのは続け、読み始めない
            break;
        }
        T->result = -1;
        T->rpath[0] = 0;
        T->done = true;
        break;
    default:
        break;
    }
    clamp_scroll();
    T->dirty = true;
    return true;
}

// 木の線（全角の罫線、2026-10-24 ユーザー指示）: ノードは表示の順（親のすぐ後ろに子）。
// 後ろから見て、各ノードに「同じ親の後ろの兄弟があるか」を、前から見て、祖先の段ごとの「その段の線が続くか」を lines に入れる
static void set_lines(void) {
    bool cont[DEPTH_MAX + 2u] = {false};
    for (
        unsigned i = T->n;
        ((i--) >
         1u);) { // 後ろから: cont[d] = いま見ている所より後ろ（同じ親の下）に深さ d の兄弟がある
        const unsigned d = T->nodes[i].depth;
        T->nodes[i].lines =
            ((cont[d] ? 1u : 0u)); // 仮に bit0 = 後ろの兄弟がある
        cont[d] = true;
        for (unsigned k = (d + 1u); (k < (DEPTH_MAX + 2u)); (k++))
            cont[k] = false;
    }
    uint16_t anc = 0; // 前から: 祖先の段の線
    for (unsigned i = 1; (i < T->n); (i++)) {
        const unsigned d = T->nodes[i].depth;
        const uint16_t mine = ((T->nodes[i].lines & 1u));
        anc =
            (uint16_t)(anc &
                       ((1u << d) -
                        1u)); // 深さ d より下の段は、この節の祖先のものだけ残す
        if (mine)
            anc |= (uint16_t)(1u << d);
        T->nodes[i].lines = anc;
    }
    T->lines_dirty = false;
}

void ftree_draw(void) {
    if ((!T))
        return;
    if (T->lines_dirty)
        set_lines();
    for (unsigned r = ROW_TITLE; (r <= ROW_STATUS); (r++))
        for (unsigned k = 0; (k < TEXT_COLS); (k++))
            text_put(k, r, ' ', C_BOX);
    char l[TEXT_COLS * 3];
    snprintf(
        l, sizeof l,
        L(" %s: ←→ ドライブ  ↑↓ フォルダ  Space 開く・閉じる  Enter 決める  ESC やめる"),
        L(T->title));
    text_puts_clip(0, ROW_TITLE, l, (TEXT_COLS - 1u), C_BOX);
    unsigned dx = 1; // ドライブの並び（いまのドライブは黄地）
    for (unsigned i = 0; ((i < T->n_drv) && ((dx + 5u) < TEXT_COLS)); (i++)) {
        char d[8];
        snprintf(d, sizeof d, " %c: ", T->drv[i].letter);
        text_puts(dx, ROW_DRIVES, d, ((i == T->cur_drv) ? C_DRV_CUR : C_DRV));
        dx += 5u;
    }
    for (unsigned r = 0; ((r < TREE_ROWS) && ((T->top + r) < T->n)); (r++)) {
        const unsigned i = ((T->top + r));
        const uint32_t a = (((i == T->cursor) ? C_CUR : C_BOX));
        const unsigned y = ((ROW_TREE + r));
        if ((i == T->cursor))
            for (unsigned k = 0; (k < TEXT_COLS); (k++))
                text_put(k, y, ' ', a);
        const unsigned ind = ((2u + (2u * T->nodes[i].depth)));
        if ((i == 0)) {
            char root[8];
            snprintf(root, sizeof root, "%c:\\", T->drv[T->cur_drv].letter);
            text_puts(2, y, root, a);
        } else {
            const unsigned d = T->nodes[i].depth, ln = T->nodes[i].lines;
            for (unsigned lv = 1; (lv < d);
                 (lv++)) // 祖先の段: 続いていれば「│」
                if ((ln & (1u << lv)))
                    text_put_w((2u * lv), y, 0x2502, a, 2);
            text_put_w((ind - 2u), y, ((ln & (1u << d)) ? 0x251C : 0x2514), a,
                       2); // 自分: 後ろに兄弟があれば「├」、最後なら「└」
            const node_t *nd =
                (&T->nodes
                      [i]); // 開ける（まだ読んでいない）「+」、開いている「-」（読んで下が無ければ何も）
            const bool has =
                ((((i + 1u) < T->n) && (T->nodes[(i + 1u)].depth > nd->depth)));
            text_put(ind, y,
                     ((nd->listed == 1u)
                          ? '*'
                          : (((nd->listed == 0) && (nd->depth < DEPTH_MAX))
                                 ? '+'
                                 : (has ? '-' : ' '))),
                     a);
            text_puts_clip((ind + 2u), y, node_name(i),
                           ((TEXT_COLS - ind) - 3u), a);
        }
    }
    if (T->failed)
        snprintf(l, sizeof l, L(" 読めません: %s"), (T->why ? T->why : "?"));
    else if ((T->walking || (T->reading >= 0)))
        snprintf(l, sizeof l,
                 L(" フォルダを読んでいます...（ESC で止める）  %u 個"),
                 (T->n - 1u));
    else
        snprintf(
            l, sizeof l, L(" フォルダ %u 個%s"), (T->n - 1u),
            (T->truncated ? L("（多すぎるか深すぎるので、一部だけ）") : ""));
    text_puts_clip(0, ROW_STATUS, l, (TEXT_COLS - 1u),
                   (T->failed ? TATTR(14, 1) : C_DIM));
    if ((T->n > TREE_ROWS)) { // スクロールの位置
        char p[24];
        snprintf(p, sizeof p, "%u/%u ", (T->cursor + 1u), T->n);
        text_puts((TEXT_COLS - (unsigned)strlen(p)), ROW_STATUS, p, C_DIM);
    }
    if (T->stop_dlg) { // 展開を止めた知らせ（2026-10-24）
        const unsigned w = 50, x = (((TEXT_COLS - w) / 2u)), y = 12;
        for (unsigned r = 0; (r < 5u); (r++))
            for (unsigned k = 0; (k < w); (k++))
                text_put((x + k), (y + r), ' ', TATTR(15, 4));
        text_puts((x + 2u), (y + 1u), L("フォルダの展開を止めました"),
                  (TATTR(15, 4) | TATTR_BOLD));
        text_puts((x + 2u), (y + 2u),
                  L("Space で開き直せます。もう一度 ESC でやめます"),
                  TATTR(15, 4));
        text_puts(((x + w) - 20u), (y + 4u), L("何かキーで閉じる"),
                  TATTR(7, 4));
        filer_frame(x, y, w, 5u);
    }
    filer_frame(0, ROW_TITLE, TEXT_COLS, ((ROW_STATUS - ROW_TITLE) + 1u));
    T->drawn =
        true; // 窓を描いた: 次のアプリ時間からフォルダを読む（2026-10-29）
}
