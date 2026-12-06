// IME の候補の窓（2026-11-15、ユーザー指示）。仕組みは imecand.h。
// 候補の並びは、文節を選んでいてその文節の候補があれば文節の候補、無ければ文全体（予測・English などもここ）。
// 選ぶと IME の側の選択をその場で替える（インラインの文字がすぐ替わる）。
#include "filer/imecand.h"
#include "filer/filer.h"
#include "filer/fstr.h"
#include "filer/ime.h"
#include "input/keycode.h"
#include "video/text.h"

#include <stdio.h>
#include <string.h>

#define SMALL_N 5u // ふだんの窓の候補の数
#define BIG_COLS 2u
#define BIG_ROWS 8u
#define BIG_N (BIG_COLS * BIG_ROWS) // 大きな窓の 1 ページ
#define ITEM_MAXW 30u               // 1 つの候補に使う桁の上限

#define C_POP TATTR(15, 1) // 紺地に白
#define C_POP_SEL (TATTR(15, 1) | TATTR_REVERSE)
#define C_POP_MORE TATTR(14, 1) // 「→→→」は明るい黄
#define C_POP_HEAD TATTR(13, 1) // 大きな窓の見出し（明るい水）

// 描く先（2026-11-15）: ふだんはテキスト面。SGX のプログラム（SGCALC）が IME を使う間は、そのプログラムの端末の写し
// （sgx_ime.c が imecand_set_out で差し替える）。プログラムはアプリ時間の外で走るのでテキスト面に直接書けない
static const imecand_out_t *OUT;
void imecand_set_out(const imecand_out_t *o) {
    OUT = o;
}
static void o_put(unsigned c, unsigned r, uint32_t cp, uint32_t a) {
    if (OUT)
        OUT->put(c, r, cp, a);
    else
        text_put(c, r, cp, a);
}
static unsigned o_puts(unsigned c, unsigned r, const char *s, unsigned max,
                       uint32_t a) {
    return ((OUT ? OUT->puts_clip(c, r, s, max, a)
                 : text_puts_clip(c, r, s, max, a)));
}
static void o_frame(unsigned x, unsigned y, unsigned w, unsigned h) {
    if (OUT)
        OUT->frame(x, y, w, h);
    else
        filer_frame(x, y, w, h);
}
static unsigned o_rows(void) {
    const unsigned n = ((OUT ? OUT->rows() : text_rows()));
    return ((n ? n : TEXT_ROWS));
}

static struct {
    bool more; // ふだんの窓で「→→→」を選んでいる
    bool big;  // 大きな窓を開いている
} P;

// 文節の候補は、IME の中で最初に「次の候補」を呼んだときに作られる。窓を出す前に作っておく（ime_bunsetsu_prepare:
// 文には当てず、候補 0 = いまの文節）。作り直すのは選んでいる文節か文節の数が変わったときだけ
// （候補を選ぶと IME の中の文全体の候補が入れ替わるので、それでは作り直さない。作り直すと選んだ位置が 0 に戻る）
static int prep_sb = -1, prep_nb = -1;
static void prepare(void) {
    // 変換した直後は先頭の文節を選ぶ（2026-11-15、ユーザー指示: Space で文節に分け、各文節に初めの候補を当て、
    // 1 つ目の文節を反転して、その文節の候補の窓を出す）。文全体の候補（-1）は使わない
    if ((((ime_converting() && (!ime_predicting())) &&
          (ime_bunsetsu_selected() < 0)) &&
         (ime_bunsetsu_count() > 0)))
        (void)ime_bunsetsu_next();
    const int sb = ime_bunsetsu_selected();
    if (((sb < 0) || ime_predicting())) {
        prep_sb = -1;
        return;
    }
    const int nb = ime_bunsetsu_count();
    if ((((sb == prep_sb) && (nb == prep_nb)) &&
         (ime_bunsetsu_candidate_count() > 0)))
        return;
    (void)ime_bunsetsu_prepare();
    // 作り直した候補の並びで選ぶ位置は 0 になるが、インラインの字（いまの文節）が候補 0 とは限らない（文節を移った直後に
    // 窓の反転とインラインが食い違った。2026-11-15 ユーザー報告）。同じ字の候補を選び、無ければ候補 0 を当ててそろえる
    {
        const char *cur = ime_bunsetsu_text(sb);
        const int n = ime_bunsetsu_candidate_count();
        int hit = -1;
        for (int i = 0; ((cur && (i < n)) && (hit < 0)); (i++)) {
            const char *c = ime_bunsetsu_candidate(i);
            if ((c && (!strcmp(c, cur))))
                hit = i;
        }
        if ((n > 0))
            (void)ime_bunsetsu_candidate_select(((hit >= 0) ? hit : 0));
    }
    prep_sb = sb;
    prep_nb = ime_bunsetsu_count();
}

static bool bunsetsu_list(void) {
    return (((ime_bunsetsu_selected() >= 0) &&
             (ime_bunsetsu_candidate_count() > 0)));
}
static int count(void) {
    const int n = ((bunsetsu_list() ? ime_bunsetsu_candidate_count()
                                    : ime_candidate_count()));
    return (((n > 0) ? n : 0));
}
static const char *item(int i) {
    const char *s =
        ((bunsetsu_list() ? ime_bunsetsu_candidate(i) : ime_candidate(i)));
    return ((s ? s : ""));
}
static int selected(void) {
    const int n = count();
    int s = ((bunsetsu_list() ? ime_bunsetsu_candidate_selected()
                              : ime_selected_candidate()));
    if ((s < 0))
        s = 0;
    if ((s >= n))
        s = ((n ? (n - 1) : 0));
    return s;
}
static void select_at(int i) {
    const int n = count();
    if (((i < 0) || (i >= n)))
        return;
    if (bunsetsu_list()) {
        (void)ime_bunsetsu_candidate_select(i);
        prep_nb = ime_bunsetsu_count();
    } else
        (void)ime_select_candidate(i);
}

void imecand_sync(void) {
    if (imecand_wanted())
        prepare();
}
_Static_assert(((SMALL_N == (unsigned)IMECAND_SMALL_N) &&
                   (BIG_N == (unsigned)IMECAND_BIG_N)),
               "imecand window sizes");
int imecand_view_count(void) {
    if ((!imecand_wanted())) {
        imecand_reset(); // 変換が終わったら窓の状態を残さない（監査 M7）
        return 0;
    }
    prepare(); // 変換した直後は先頭の文節を選んで、その候補を作る
    return count();
}
const char *imecand_view_item(int i) {
    if (((i < 0) || (i >= imecand_view_count())))
        return NULL;
    return item(i);
}
int imecand_view_selected(void) {
    return (((imecand_view_count() > 0) ? selected() : -1));
}
int imecand_view_select(int i) {
    if (((i < 0) || (i >= imecand_view_count())))
        return -1;
    select_at(i);
    return selected();
}
int imecand_view_window(void) {
    if ((imecand_view_count() <= 0))
        return 0;
    return ((P.big ? 3 : (P.more ? 2 : 1)));
}
void imecand_reset(void) {
    P.more = false;
    P.big = false;
    prep_sb = -1;
}
bool imecand_wanted(void) {
    return ((ime_converting() && (count() > 0)));
}
bool imecand_big(void) {
    return ((P.big && imecand_wanted()));
}

static bool big_key(int key) {
    const int n = count(), s = selected();
    const int pages = ((((n + (int)BIG_N) - 1) / (int)BIG_N)),
              page = ((s / (int)BIG_N)), k = ((s % (int)BIG_N));
    const int first = ((page * (int)BIG_N)),
              last = (((((first + (int)BIG_N) - 1) < (n - 1))
                           ? ((first + (int)BIG_N) - 1)
                           : (n - 1)));
    switch (key) {
    case KEY_DOWN:
    case ' ':
    case KEY_TAB: // 次（ページの終わりは頭へ）
        select_at(((s < last) ? (s + 1) : first));
        return true;
    case KEY_UP:
    case ((KEY_MOD_SHIFT | KEY_TAB)):
        select_at(((s > first) ? (s - 1) : last));
        return true;
    case KEY_RIGHT:
    case KEY_LEFT: { // 列の中を左右へ、端の列から外へ出るとページを替える（2026-11-15、ユーザー指示）
        const int colm = ((k / (int)BIG_ROWS)), rowm = ((k % (int)BIG_ROWS));
        if (((key == KEY_RIGHT) &&
             (colm == 0))) { // 左の列 -> 右の列（同じ行。無ければその頁の最後）
            int t = (((first + (int)BIG_ROWS) + rowm));
            if ((t > last))
                t = last;
            if ((t > s)) {
                select_at(t);
                return true;
            }
        }
        if (((key == KEY_LEFT) && (colm == 1))) {
            select_at((first + rowm));
            return true;
        } // 右の列 -> 左の列
        // 左の列で ← は前の頁の右の列、右の列で → は次の頁の左の列（同じ行。足りなければその頁の最後）
        const bool fwd = ((key == KEY_RIGHT));
        const int np = (((page + (fwd ? 1 : (pages - 1))) % pages));
        int t = (((np * (int)BIG_N) + (fwd ? rowm : ((int)BIG_ROWS + rowm))));
        const int np_last = ((((((np * (int)BIG_N) + (int)BIG_N) - 1) < (n - 1))
                                  ? (((np * (int)BIG_N) + (int)BIG_N) - 1)
                                  : (n - 1)));
        if ((t > np_last))
            t = np_last;
        select_at(t);
        return true;
    }
    case KEY_PGDN:
    case KEY_PGUP: { // 16 個ずつ切り替える（同じ位置へ。足りなければその頁の最後）
        const bool fwd = ((key == KEY_PGDN));
        const int np = (((page + (fwd ? 1 : (pages - 1))) % pages));
        int t = (((np * (int)BIG_N) + k));
        if ((t > (n - 1)))
            t = ((n - 1));
        select_at(t);
        return true;
    }
    case KEY_ENTER: { // 決めて閉じ、次の文節へ移る（最後の文節なら閉じるだけ。2026-11-15、ユーザー指示）
        P.big = false;
        P.more = false;
        const int nb = ime_bunsetsu_count(), sb = ime_bunsetsu_selected();
        if (((((!ime_predicting()) && (nb > 1)) && (sb >= 0)) &&
             ((sb + 1) < nb))) {
            (void)ime_bunsetsu_next();
            prepare();
        }
        return true;
    }
    case KEY_ESC:
        P.big = false;
        P.more = false;
        return true;
    default: // ほかのキーは窓を閉じて IME へ
        P.big = false;
        P.more = false;
        return false;
    }
}

// Shift+← / → : 文節の右端をかな 1 字ずつ動かして（小さい「ゃ」などは前の字と一緒に）、候補を作り直す（2026-11-15、ユーザー指示）。文全体を変換している（文節を選んでいない）
// ときは、先頭の文節を選んでから動かす。区切りが動くと文節の数が同じでも中身が変わるので、候補はいつも作り直す
static bool resize(int key) {
    if ((ime_predicting() || (ime_bunsetsu_count() <= 0)))
        return false;
    if ((ime_bunsetsu_selected() < 0))
        (void)ime_bunsetsu_next(); // -1（文全体）-> 先頭の文節
    if ((ime_bunsetsu_selected() < 0))
        return false;
    (void)ime_bunsetsu_resize(
        ((key == (KEY_MOD_SHIFT | KEY_LEFT))
             ? -1
             : 1)); // かな 1 字ずつ（「がき」のような 1 語の文節も縮める）
    P.more = false;
    P.big = false;
    prep_sb = -1; // 作り直させる
    prepare();
    if (bunsetsu_list())
        select_at(
            0); // 新しい区切りのいちばんの候補を当てる（窓の選択とインラインをそろえる）
    return true;
}

bool imecand_key(int key) {
    if ((!imecand_wanted())) {
        imecand_reset();
        return false;
    }
    if (((key == (KEY_MOD_SHIFT | KEY_LEFT)) ||
         (key == (KEY_MOD_SHIFT | KEY_RIGHT))))
        return resize(key);
    prepare();
    if (P.big)
        return big_key(key);
    const int n = count(), s = selected();
    const int base = (((s / (int)SMALL_N) * (int)SMALL_N));
    const int end =
        (((((base + (int)SMALL_N) - 1) < (n - 1)) ? ((base + (int)SMALL_N) - 1)
                                                  : (n - 1))); // 窓の最後の候補
    const bool has_more = ((n > (int)SMALL_N));
    if (P.more) {
        switch (key) {
        case KEY_ENTER:
        case ' ':
        case KEY_RIGHT: // 大きな窓へ
            P.more = false;
            P.big = true;
            return true;
        case KEY_UP:
        case KEY_LEFT: // 窓の最後の候補へ戻る
            P.more = false;
            return true;
        case KEY_DOWN: // 次の 5 個の頭へ（最後なら最初へ）
            P.more = false;
            select_at((((end + 1) < n) ? (end + 1) : 0));
            return true;
        default:
            P.more = false;
            return false;
        }
    }
    switch (key) {
    case KEY_ENTER: { // 途中の文節では次の文節へ移るだけ。最後の文節で全体を確定（2026-11-15、ユーザー指示）
        if (ime_predicting())
            return false;
        const int nb = ime_bunsetsu_count(), sb = ime_bunsetsu_selected();
        if ((((nb > 1) && (sb >= 0)) && ((sb + 1) < nb))) {
            (void)ime_bunsetsu_next();
            prepare();
            return true;
        }
        return false;
    }
    case KEY_DOWN:
        if ((s < end))
            select_at((s + 1));
        else if (has_more)
            P.more = true;
        else
            select_at(0);
        return true;
    case KEY_UP:
        select_at(((s > 0) ? (s - 1) : (n - 1))); // 頭から上は最後の候補へ
        return true;
    default:
        return false;
    }
}

// UTF-8 の幅（桁）
static unsigned width_of(const char *s) {
    unsigned w = 0;
    while ((*s)) {
        const uint8_t b = (uint8_t)(*(s++));
        const unsigned l =
            (((b < 0x80)
                  ? 1u
                  : (((b & 0xE0) == 0xC0) ? 2u
                                          : (((b & 0xF0) == 0xE0) ? 3u : 4u))));
        uint32_t cp = ((
            (l == 1u) ? b
                      : ((l == 2u) ? (b & 0x1Fu)
                                   : ((l == 3u) ? (b & 0x0Fu) : (b & 0x07u)))));
        for (unsigned i = 1; ((i < l) && (((uint8_t)(*s) & 0xC0u) == 0x80u));
             (i++))
            cp = (((cp << 6) | ((uint8_t)(*(s++)) &
                                0x3Fu))); // 途中で切れた列でも終わりを越えない
        w += text_cell_width(cp);
    }
    return w;
}

unsigned imecand_inline(unsigned col, unsigned row, const char *pre,
                        unsigned max, uint32_t attr, unsigned *anchor) {
    *anchor = col;
    if (((!pre) || (!(*pre))))
        return 0;
    const int nb = (((ime_converting() && (!ime_predicting()))
                         ? ime_bunsetsu_count()
                         : 0)),
              sb = ime_bunsetsu_selected();
    if ((nb <=
         0)) { // 変換の前: 入力中の区切りの文節の終わりの字に右の枠線（最後の文節を除く。2026-11-15）
        int ends[32];
        int ne = 0;
        {
            const int c = ime_preview_count();
            for (int k = 0; (((k + 1) < c) && (ne < 32)); (k++))
                ends[(ne++)] = ime_preview_end(k);
        }
        unsigned used = 0;
        for (const char *q = pre; ((*q) && (used < max));) {
            const uint8_t b8 = (uint8_t)(*(q++));
            const unsigned l =
                (((b8 < 0x80) ? 1u
                              : (((b8 & 0xE0) == 0xC0)
                                     ? 2u
                                     : (((b8 & 0xF0) == 0xE0) ? 3u : 4u))));
            uint32_t cp =
                (((l == 1u) ? b8
                            : ((l == 2u) ? (b8 & 0x1Fu)
                                         : ((l == 3u) ? (b8 & 0x0Fu)
                                                      : (b8 & 0x07u)))));
            for (unsigned i = 1;
                 ((i < l) && (((uint8_t)(*q) & 0xC0u) == 0x80u)); (i++))
                cp = (((cp << 6) | ((uint8_t)(*(q++)) & 0x3Fu)));
            const unsigned w = text_cell_width(cp);
            if (((used + w) > max))
                break;
            uint32_t a = attr;
            for (int k = 0; (k < ne); (k++))
                if ((ends[k] == (int)(q - pre)))
                    a |= TATTR_RIGHT_LINE;
            o_put((col + used), row, cp, a);
            used += w;
        }
        return used;
    }
    unsigned used = 0;
    for (int b = 0; ((b < nb) && (used < max)); (b++)) {
        const char *seg = ime_bunsetsu_text(b);
        if ((!seg))
            continue;
        if ((b == sb))
            *anchor = ((col + used));
        used += o_puts((col + used), row, seg, (max - used),
                       ((b == sb) ? (attr | TATTR_REVERSE) : attr));
    }
    return used;
}

static void fill(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t a) {
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            o_put((x + k), (y + r), ' ', a);
}

// 窓を置く場所: インラインの行の下（画面の下 1/3 なら上）、横は頭の桁から（はみ出せば左へ寄せる）
static void place(unsigned col, unsigned row, unsigned w, unsigned h,
                  unsigned *x, unsigned *y) {
    const unsigned rows = o_rows();
    int yy =
        (((row >= ((rows * 2u) / 3u)) ? ((int)row - (int)h) : ((int)row + 1)));
    if (((yy + (int)h) > (int)rows))
        yy = (((int)rows - (int)h));
    if ((yy < 0))
        yy = 0;
    unsigned xx = col;
    if (((xx + w) > TEXT_COLS))
        xx = (((w < TEXT_COLS) ? (TEXT_COLS - w) : 0u));
    *x = xx;
    *y = (unsigned)yy;
}

// 窓の場所と大きさを決め、draw なら描く（2026-11-15: 上下で選ぶたびに窓の下の行まで描き直さないよう、描かずに範囲だけも求める）
static void pop(unsigned col, unsigned row, bool draw, unsigned *ox,
                unsigned *oy, unsigned *ow, unsigned *oh) {
    *ox = (((*oy) = (((*ow) = (((*oh) = 0))))));
    if ((!imecand_wanted())) {
        imecand_reset();
        return;
    }
    prepare();
    const int n = count(), s = selected();
    if (P.big) {
        const int page = ((s / (int)BIG_N)),
                  pages = ((((n + (int)BIG_N) - 1) / (int)BIG_N)),
                  first = ((page * (int)BIG_N));
        unsigned cw = 6;
        for (int i = first; ((i < n) && (i < (first + (int)BIG_N))); (i++)) {
            const unsigned w = width_of(item(i));
            if ((w > cw))
                cw = w;
        }
        if ((cw > ITEM_MAXW))
            cw = ITEM_MAXW;
        const unsigned w = (((1u + (BIG_COLS * (cw + 2u))) + 1u)),
                       h = ((1u + BIG_ROWS));
        unsigned x, y;
        place(col, row, w, h, (&x), (&y));
        *ox = x;
        *oy = y;
        *ow = w;
        *oh = h;
        if ((!draw))
            return;
        fill(x, y, w, h, C_POP);
        char head[48];
        snprintf(head, sizeof head, "%s %d/%d", L("候補"), (page + 1), pages);
        o_puts((x + 1u), y, head, (w - 2u), C_POP_HEAD);
        if ((pages > 1))
            o_puts(((x + w) - 6u), y, "\xE2\x86\x90 \xE2\x86\x92", 5u,
                   C_POP_HEAD); // ← →
        for (int i = first; ((i < n) && (i < (first + (int)BIG_N))); (i++)) {
            const unsigned k = (unsigned)(i - first), c = ((k / BIG_ROWS)),
                           r = ((k % BIG_ROWS));
            const unsigned cx = (((x + 1u) + (c * (cw + 2u))));
            const uint32_t a = (((i == s) ? C_POP_SEL : C_POP));
            if ((i == s))
                for (unsigned q = 0; (q < (cw + 2u)); (q++))
                    o_put((cx + q), ((y + 1u) + r), ' ', a);
            o_puts((cx + 1u), ((y + 1u) + r), item(i), cw, a);
        }
        o_frame(x, y, w, h);
        return;
    }
    const int base = (((s / (int)SMALL_N) * (int)SMALL_N));
    const int end = ((((base + (int)SMALL_N) < n) ? (base + (int)SMALL_N) : n));
    const bool has_more = ((n > (int)SMALL_N));
    unsigned cw = 6; // 「→→→」の 6 桁は入るように
    for (int i = base; (i < end); (i++)) {
        const unsigned w = width_of(item(i));
        if ((w > cw))
            cw = w;
    }
    if ((cw > ITEM_MAXW))
        cw = ITEM_MAXW;
    const unsigned w = ((cw + 2u)),
                   h = (((unsigned)(end - base) + (has_more ? 1u : 0u)));
    unsigned x, y;
    place(col, row, w, h, (&x), (&y));
    *ox = x;
    *oy = y;
    *ow = w;
    *oh = h;
    if ((!draw))
        return;
    fill(x, y, w, h, C_POP);
    for (int i = base; (i < end); (i++)) {
        const unsigned r = (unsigned)(i - base);
        const bool on = (((i == s) && (!P.more)));
        if (on)
            for (unsigned q = 0; (q < w); (q++))
                o_put((x + q), (y + r), ' ', C_POP_SEL);
        o_puts((x + 1u), (y + r), item(i), cw, (on ? C_POP_SEL : C_POP));
    }
    if (has_more) {
        const unsigned r = ((h - 1u));
        const uint32_t a =
            ((P.more ? (C_POP_MORE | TATTR_REVERSE) : C_POP_MORE));
        if (P.more)
            for (unsigned q = 0; (q < w); (q++))
                o_put((x + q), (y + r), ' ', a);
        o_puts((x + 1u), (y + r), "\xE2\x86\x92\xE2\x86\x92\xE2\x86\x92", cw,
               a); // →→→
    }
    o_frame(x, y, w, h);
}

void imecand_draw(unsigned col, unsigned row, unsigned *x, unsigned *y,
                  unsigned *w, unsigned *h) {
    pop(col, row, true, x, y, w, h);
}
void imecand_rect(unsigned col, unsigned row, unsigned *x, unsigned *y,
                  unsigned *w, unsigned *h) {
    pop(col, row, false, x, y, w, h);
}
