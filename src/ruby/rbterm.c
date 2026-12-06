// Ruby の出力の端末（2026-10-11、SPEC_mruby.md）。フラッシュ。モード1（FB を表示しない）なので、アプリ時間の外で PSRAM へ書いてよい
// 【2026-10-16】テキストの属性を扱えるよう、行の文字列でなく「テキスト面の上 28 行の写し」（1 セル = 字のコードと 32 ビットの属性）を持つ形にした。
// カーソル（cx, cy）といまの属性（attr）で書き、ANSI のエスケープ列（SGR の色・ボールドなど、カーソルの位置、消す）を解釈する。
// 縦倍角は 2 行を使う（その行の改行は 2 行進む）。描くのはアプリ時間に、変わった行のセルをそのまま置く（text_put_raw）
#include "rbterm.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "mem/vmem.h"
#include "video/text.h"
#include "rtos/m33beatos.h"

uint32_t video_app_us_left(
    void); // video/video.h（ホスト試験でも組めるよう、見出しは読まない）

#define COLS TEXT_COLS
#define RING RBTERM_RING // 行の環の大きさ（30。端末の既定は 28）
#define ROWS nrows // 端末の行数（ふつう 28、画面モード 7 は 25。2026-10-23）
#define DRAW_US_MIN                                                            \
    120u // 1 行を描くのに見込む時間（アプリ時間の残りがこれを切ったら次のフレームへ）
#define BLANK_ATTR TATTR_CLEAR // 空いたセル（背景も透過: FB が見える）
#define POS_BITS (TATTR_RIGHT | TATTR_DH_LOWER | TATTR_DW_RIGHT)
#define KEEP_BITS                                                              \
    (POS_BITS | TATTR_DH | TATTR_DW) // 属性だけ変えるときは倍角の形を残す

typedef struct {
    uint16_t ch[COLS];
    uint32_t at[COLS];
    uint8_t
        len; // 書いたいちばん右の桁 + 1（gets の行の入力で前の行へ戻るとき）
    uint8_t tall; // 縦倍角の字がある（改行で 2 行進む）
} row_t;

static row_t *S; // RING 行の環（PSRAM）
static unsigned nrows = RBTERM_ROWS;
static unsigned top; // 画面の 0 行目の環の番号
static unsigned cx, cy;
static uint32_t attr = RBTERM_DEFAULT_ATTR;
static uint32_t dirty; // 描き直す行（画面の行で）
static uint8_t pend[4], pend_n,
    pend_need; // 書きかけの UTF-8 の列（write の切れ目をまたぐ）
enum { E_NONE, E_ESC, E_CSI };
static uint8_t esc; // エスケープ列の読みかけ
static uint16_t par[8];
static uint8_t npar;
static bool par_digit;

// 出力・入力の行き先（2026-11-02、シェル sgsh から言語を走らせるとき）。NULL なら今までどおり画面と端末へ
static rbterm_out_fn sink_out;
static rbterm_in_fn sink_in;
static void *sink_user;

#define TASK_SINK_MAX 8u
typedef struct {
    const mb_task_t *task;
    rbterm_out_fn out;
    rbterm_in_fn in;
    void *user;
} task_sink_t;
static task_sink_t task_sinks[TASK_SINK_MAX];

// いまのタスクに結び付けた行き先（背景・パイプの段の子）。無ければ NULL（全体の行き先か画面を使う）
static task_sink_t *self_sink(void) {
    const mb_task_t *me = mb_self();
    if ((!me))
        return NULL;
    for (unsigned i = 0; (i < TASK_SINK_MAX); (i++)) {
        if ((task_sinks[i].task != me))
            continue;
        if ((me->state == MB_T_DEAD)) {
            task_sinks[i].task = NULL;
            return NULL;
        }
        return (&task_sinks[i]);
    }
    return NULL;
}
// タスク t の行き先の欄。無ければ空き欄か、終わったタスクの欄を使い回す
static task_sink_t *sink_slot(const mb_task_t *t) {
    task_sink_t *free_slot = NULL;
    for (unsigned i = 0; (i < TASK_SINK_MAX); (i++)) {
        if ((task_sinks[i].task == t))
            return (&task_sinks[i]);
        if ((!task_sinks[i].task)) {
            if ((!free_slot))
                free_slot = (&task_sinks[i]);
        } else if (((task_sinks[i].task->state == MB_T_DEAD) && (!free_slot)))
            free_slot = (&task_sinks[i]);
    }
    return free_slot;
}
// タスクに行き先を結び付ける（そのタスクの rbterm_write は sink へ流れる）
void rbterm_bind_task(const mb_task_t *task, rbterm_out_fn out, rbterm_in_fn in,
                      void *user) {
    if ((!task))
        return;
    task_sink_t *s = sink_slot(task);
    if ((!s)) {
        printf("[rbterm] no free task sink (%u in use)\n", TASK_SINK_MAX);
        return;
    } // 段 4 + 背景 4 で足りる
    s->task = task;
    s->out = out;
    s->in = in;
    s->user = user;
}
// タスクの行き先を外す（言語の子が終わるとき）
void rbterm_unbind_task(const mb_task_t *task) {
    if ((!task))
        return;
    for (unsigned i = 0; (i < TASK_SINK_MAX); (i++))
        if ((task_sinks[i].task == task))
            task_sinks[i].task = NULL;
}
// 全部のタスクの行き先を捨てる（セッションの始め・終わり）
void rbterm_clear_task_sinks(void) {
    memset(task_sinks, 0, sizeof task_sinks);
}
static rbterm_out_fn active_out(void **user) {
    task_sink_t *s = self_sink();
    if (s) {
        *user = s->user;
        return s->out;
    }
    *user = sink_user;
    return sink_out;
}
static rbterm_in_fn active_in(void **user) {
    task_sink_t *s = self_sink();
    if (s) {
        *user = s->user;
        return s->in;
    }
    *user = sink_user;
    return sink_in;
}
// 全体の行き先（前景の子 1 つ。タスクに結んだ行き先が無いタスクはここへ流す）
void rbterm_set_sink(rbterm_out_fn out, rbterm_in_fn in, void *user) {
    sink_out = out;
    sink_in = in;
    sink_user = user;
}
bool rbterm_sink_active(void) {
    void *u;
    return ((active_out((&u)) != NULL));
}
bool rbterm_sink_has_in(void) {
    void *u;
    return ((active_in((&u)) != NULL));
}
// 行き先の入力口から読む（gets など）。行き先が無ければ -1（呼び手は端末のキーを使う）
int rbterm_sink_read(unsigned char *buf, unsigned max) {
    void *u;
    rbterm_in_fn in = active_in((&u));
    if ((!in))
        return -1;
    return in(buf, max, u);
}

static row_t *row(unsigned y) {
    return (&S[((top + y) % RING)]);
}

static void clear_row(row_t *r, uint32_t a) {
    for (unsigned i = 0; (i < COLS); (i++)) {
        r->ch[i] = 0;
        r->at[i] = a;
    }
    r->len = 0;
    r->tall = 0;
}

bool rbterm_open(void) {
    if ((!S))
        S = pmem_alloc((sizeof(row_t) * RING), 4, VMEM_HEAP_HIGH,
                       "ruby terminal");
    if ((!S))
        return false;
    for (unsigned y = 0; (y < RING); (y++))
        clear_row((&S[y]), BLANK_ATTR);
    nrows = RBTERM_ROWS;
    top = 0;
    cx = ((cy = 0));
    attr = RBTERM_DEFAULT_ATTR;
    dirty = (~0u);
    pend_n = ((pend_need = 0));
    esc = E_NONE;
    return true;
}

void rbterm_close(void) {
    rbterm_unbind_task(mb_self());
    // ほかのタスクがまだこの端末を使っているなら、全体の sink と行の環は残す（複数の背景タスク。2026-11-03）
    const mb_task_t *me = mb_self();
    for (unsigned i = 0; (i < TASK_SINK_MAX); (i++))
        if (((task_sinks[i].task && (task_sinks[i].task != me)) &&
             (task_sinks[i].task->state != MB_T_DEAD)))
            return;
    sink_out = NULL;
    sink_in = NULL;
    sink_user = NULL;
    if (S) {
        pmem_free(S);
        S = NULL;
    }
}

static void scroll(void) {
    top = (((top + 1u) % RING));
    clear_row(row((ROWS - 1u)), BLANK_ATTR);
    dirty = (~0u);
}

static void new_line(void) {
    const unsigned adv = ((row(cy)->tall ? 2u : 1u));
    cx = 0;
    for (unsigned i = 0; (i < adv); (i++)) {
        if (((cy + 1u) >= ROWS))
            scroll();
        else
            cy++;
    }
}

// 1 文字を (x, y) へ置く（cells 桁ぶん。倍角は put_doubled と同じ並びで印を付ける）
static void place(unsigned x, unsigned y, uint32_t cp, unsigned w, uint32_t a) {
    const bool dw = (((a & TATTR_DW) != 0)),
               dh = ((((a & TATTR_DH) != 0) && ((y + 1u) < ROWS)));
    const unsigned cells = ((dw ? (2u * w) : w));
    uint32_t base = ((a & (~(uint32_t)POS_BITS)));
    if ((!dh))
        base &= (~(uint32_t)TATTR_DH);
    // 【2026-11-20】中身が変わったセルの行にだけ描き直しの印を付ける。毎フレーム同じ行を書き直すプログラム（pad.py）で、
    // 変わらない行まで印が付き、上の行を描くだけでアプリ時間が尽きて下の行（21〜25 行目）が描かれないままになった
    for (unsigned k = 0; ((k < cells) && ((x + k) < COLS)); (k++)) {
        const bool right = (((w == 2u) && (k & 1u)));
        const uint16_t code = (uint16_t)(right ? (cp >> 16) : (cp & 0xFFFFu));
        const uint32_t at = (((base | (right ? TATTR_RIGHT : 0u)) |
                              ((dw && (k >= w)) ? TATTR_DW_RIGHT : 0u)));
        for (unsigned v = 0; (v < (dh ? 2u : 1u)); (v++)) {
            row_t *r = row((y + v));
            const uint32_t at_v = ((at | (v ? TATTR_DH_LOWER : 0u)));
            if (((r->ch[(x + k)] != code) || (r->at[(x + k)] != at_v))) {
                r->ch[(x + k)] = code;
                r->at[(x + k)] = at_v;
                dirty |= ((1u << (y + v)));
            }
            if ((((x + k) + 1u) > r->len))
                r->len = (uint8_t)((x + k) + 1u);
        }
    }
}

static unsigned cells_of(uint32_t cp, uint32_t a) {
    const unsigned w = (((cp < 0x80u) ? 1u : text_cell_width(cp)));
    return (((a & TATTR_DW) ? (2u * w) : w));
}

static void put_cp(uint32_t cp) {
    if ((!S))
        return;
    const unsigned w = (((cp < 0x80u) ? 1u : text_cell_width(cp)));
    const unsigned cells = (((attr & TATTR_DW) ? (2u * w) : w));
    if (((cx + cells) > COLS))
        new_line();
    if (((attr & TATTR_DH) && ((cy + 1u) >= ROWS))) {
        scroll();
        cy--;
    } // 縦倍角は下の行も使う
    place(cx, cy, cp, w, attr);
    if ((attr & TATTR_DH))
        row(cy)->tall = 1;
    cx += cells;
}

// ---- ANSI のエスケープ列 ----
static unsigned p(unsigned i, unsigned def) {
    return ((((i < npar) && par[i]) ? par[i] : def));
}
static const uint8_t ansi_to_pc98[8] = {
    0, 2, 4, 6, 1, 3, 5, 7}; // 黒・赤・緑・黄・青・紫・水・白 -> PC-98 の並び

static void set_fg(unsigned c) {
    attr =
        (((attr & (~(uint32_t)(TATTR_FG_MASK | TATTR_FG_TRANS))) | (c & 15u)));
}
static void set_bg(unsigned c) {
    attr = (((attr & (~(uint32_t)(TATTR_BG_MASK | TATTR_BG_TRANS))) |
             ((c & 15u) << TATTR_BG_SHIFT)));
}

static void sgr(void) {
    if ((!npar)) {
        attr = RBTERM_DEFAULT_ATTR;
        return;
    }
    for (unsigned i = 0; (i < npar); (i++)) {
        const unsigned v = par[i];
        if ((v == 0))
            attr = RBTERM_DEFAULT_ATTR;
        else if ((v == 1))
            attr |= TATTR_BOLD;
        else if ((v == 22))
            attr &= (~(uint32_t)TATTR_BOLD);
        else if ((v == 4))
            attr |= TATTR_UNDER;
        else if ((v == 24))
            attr &= (~(uint32_t)TATTR_UNDER);
        else if (((v == 5) || (v == 6)))
            attr |= TATTR_BLINK;
        else if ((v == 25))
            attr &= (~(uint32_t)TATTR_BLINK);
        else if ((v == 7))
            attr |= TATTR_REVERSE;
        else if ((v == 27))
            attr &= (~(uint32_t)TATTR_REVERSE);
        else if ((v == 9))
            attr |= TATTR_STRIKE;
        else if ((v == 29))
            attr &= (~(uint32_t)TATTR_STRIKE);
        else if ((v == 53))
            attr |= TATTR_OVER;
        else if ((v == 55))
            attr &= (~(uint32_t)TATTR_OVER);
        else if (((v >= 30) && (v <= 37)))
            set_fg(ansi_to_pc98[(v - 30)]);
        else if ((v == 39))
            set_fg((RBTERM_DEFAULT_ATTR & TATTR_FG_MASK));
        else if (((v >= 40) && (v <= 47)))
            set_bg(ansi_to_pc98[(v - 40)]);
        else if ((v == 49))
            set_bg(((RBTERM_DEFAULT_ATTR & TATTR_BG_MASK) >> TATTR_BG_SHIFT));
        else if (((v >= 90) && (v <= 97)))
            set_fg(((v == 90)
                        ? 7u
                        : (ansi_to_pc98[(v - 90)] + 8u))); // 明るい黒 = 灰
        else if (((v >= 100) && (v <= 107)))
            set_bg(((v == 100) ? 7u : (ansi_to_pc98[(v - 100)] + 8u)));
    }
}

static void erase(unsigned y, unsigned x0,
                  unsigned x1) { // y 行の x0..x1-1 を空ける
    row_t *r = row(y);
    for (unsigned x = x0; ((x < x1) && (x < COLS)); (x++)) {
        r->ch[x] = 0;
        r->at[x] = BLANK_ATTR;
    }
    if ((x1 >= r->len))
        r->len = (uint8_t)((x0 < r->len) ? x0 : r->len);
    if (((x0 == 0) && (x1 >= COLS)))
        r->tall = 0;
    dirty |= ((1u << y));
}

static void csi(uint8_t f) {
    switch (f) {
    case 'm':
        sgr();
        break;
    case 'H':
    case 'f':
        rbterm_locate((p(1, 1) - 1u), (p(0, 1) - 1u));
        break;
    case 'A':
        cy = (((cy >= p(0, 1)) ? (cy - p(0, 1)) : 0u));
        break;
    case 'B':
        cy = ((((cy + p(0, 1)) < ROWS) ? (cy + p(0, 1)) : (ROWS - 1u)));
        break;
    case 'C':
        cx = ((((cx + p(0, 1)) < COLS) ? (cx + p(0, 1)) : (COLS - 1u)));
        break;
    case 'D':
        cx = (((cx >= p(0, 1)) ? (cx - p(0, 1)) : 0u));
        break;
    case 'G':
        rbterm_locate((p(0, 1) - 1u), cy);
        break;
    case 'J': {
        const unsigned m = ((npar ? par[0] : 0u));
        if (((m == 2) || (m == 3))) {
            for (unsigned y = 0; (y < ROWS); (y++))
                erase(y, 0, COLS);
        } else if ((m == 0)) {
            erase(cy, cx, COLS);
            for (unsigned y = (cy + 1u); (y < ROWS); (y++))
                erase(y, 0, COLS);
        } else if ((m == 1)) {
            for (unsigned y = 0; (y < cy); (y++))
                erase(y, 0, COLS);
            erase(cy, 0, (cx + 1u));
        }
        break;
    }
    case 'K': {
        const unsigned m = ((npar ? par[0] : 0u));
        if ((m == 0))
            erase(cy, cx, COLS);
        else if ((m == 1))
            erase(cy, 0, (cx + 1u));
        else
            erase(cy, 0, COLS);
        break;
    }
    default:
        break; // 知らない列は捨てる
    }
}

// エスケープ列の 1 バイト。列の中なら true（字として置かない）
static bool esc_byte(uint8_t c) {
    if ((esc == E_ESC)) {
        if ((c == '[')) {
            esc = E_CSI;
            npar = 0;
            par_digit = false;
            memset(par, 0, sizeof par);
            return true;
        }
        esc = E_NONE;
        return true; // ESC と次の 1 字（ESC 7 など）は捨てる
    }
    if ((esc == E_CSI)) {
        if (((c >= '0') && (c <= '9'))) {
            if ((!npar))
                npar = 1;
            if ((npar <= 8))
                par[(npar - 1)] =
                    (uint16_t)((par[(npar - 1)] * 10u) + (c - '0'));
            par_digit = true;
            return true;
        }
        if ((c == ';')) {
            if ((!npar))
                npar = 1;
            if ((npar < 8))
                npar++;
            par_digit = false;
            return true;
        }
        if ((((c == '?') || (c == '>')) || (c == '=')))
            return true; // 私用の印は読み飛ばす
        if (((c >= 0x40) && (c <= 0x7E))) {
            esc = E_NONE;
            csi(c);
            return true;
        }
        if ((c < 0x20)) {
            esc = E_NONE;
            return false;
        }
        return true;
    }
    return false;
}

// 控え（2026-11-16）: シェルの前景の SGX が端末に書いた字を控え、終わったらシェルが自分の端末に流し直す
// （シェルの画面の写しとバックログに残す。控えないと、シェルが描き直したとき子の出力が消えた）。あふれたら後ろを残す
static char *cap_buf;
static unsigned cap_size, cap_len;
static bool cap_over;
void rbterm_capture_begin(char *buf, unsigned size) {
    cap_buf = buf;
    cap_size = size;
    cap_len = 0;
    cap_over = false;
}
unsigned rbterm_capture_end(bool *overflow) {
    const unsigned n = cap_len;
    if (overflow)
        *overflow = cap_over;
    cap_buf = NULL;
    cap_size = ((cap_len = 0));
    return n;
}
static void cap_add(const char *s, unsigned n) {
    if (((!cap_buf) || (!cap_size)))
        return;
    if ((n >= cap_size)) {
        s += ((n - cap_size));
        n = cap_size;
        cap_len = 0;
        cap_over = true;
    }
    if (((cap_len + n) >
         cap_size)) { // 前を捨てて詰める（半端な UTF-8・エスケープ列は流し直しで読み飛ばされる）
        const unsigned drop = (((cap_len + n) - cap_size));
        memmove(cap_buf, (cap_buf + drop), (cap_len - drop));
        cap_len -= drop;
        cap_over = true;
    }
    memcpy((cap_buf + cap_len), s, n);
    cap_len += n;
}

static void term_write(const char *s, unsigned n, bool is_err) {
    if ((!n))
        return;
    void *su = NULL;
    rbterm_out_fn out = active_out((&su));
    if (out) { // シェルの端末・パイプ・リダイレクトへ（画面には描かない）
        out(s, n, is_err, su);
        return;
    }
    cap_add(s, n);
    printf(
        "%.*s", (int)n,
        s); // UART のログにも（画面を見られないとき。エスケープ列もそのまま: 端末では色が付く）
    rbterm_echo(s, n);
}

void rbterm_write(const char *s, unsigned n) {
    term_write(s, n, false);
}
void rbterm_write_err(const char *s, unsigned n) {
    term_write(s, n, true);
}

void rbterm_echo(const char *s, unsigned n) {
    if (((!S) || sink_out))
        return;
    for (unsigned i = 0; (i < n); (i++)) {
        const uint8_t c = (uint8_t)s[i];
        if (pend_need) { // UTF-8 の続き
            if (((c & 0xC0) != 0x80)) {
                pend_need = 0;
                pend_n = 0;
                // 壊れた列: 捨てて、この字から読み直す
            } else {
                pend[(pend_n++)] = c;
                if ((pend_n == pend_need)) {
                    uint32_t cp = ((
                        pend[0] & ((pend_need == 2)
                                       ? 0x1Fu
                                       : ((pend_need == 3) ? 0x0Fu : 0x07u))));
                    for (unsigned k = 1; (k < pend_need); (k++))
                        cp = (((cp << 6) | (pend[k] & 0x3Fu)));
                    put_cp(cp);
                    pend_need = 0;
                    pend_n = 0;
                }
                continue;
            }
        }
        if (((esc != E_NONE) && esc_byte(c)))
            continue;
        if ((c == 0x1B)) {
            esc = E_ESC;
            continue;
        }
        if ((c == '\n')) {
            new_line();
            continue;
        }
        if ((c == '\r')) {
            cx = 0;
            continue;
        }
        if ((c == '\b')) {
            if (cx)
                cx--;
            continue;
        }
        if ((c == '\t')) {
            do
                put_cp(' ');
            while (((cx % 8u) && (cx < COLS)));
            continue;
        }
        if (((c < 0x20) || (c == 0x7F)))
            continue; // ほかの制御文字は捨てる
        if ((c < 0x80)) {
            put_cp(c);
            continue;
        }
        pend[0] = c;
        pend_n = 1;
        pend_need = ((
            ((c & 0xE0) == 0xC0)
                ? 2
                : (((c & 0xF0) == 0xE0) ? 3 : (((c & 0xF8) == 0xF0) ? 4 : 0))));
        if ((!pend_need))
            pend_n = 0; // 続きのバイトから始まった: 捨てる
    }
}

void rbterm_puts(const char *s) {
    rbterm_write(s, (unsigned)strlen(s));
}
void rbterm_puts_err(const char *s) {
    rbterm_write_err(s, (unsigned)strlen(s));
}

void rbterm_back(void) {
    if ((!S))
        return;
    if ((!cx)) { // 行の頭: 前の行へ（折り返した入力を消すとき）
        if ((!cy))
            return;
        cy--;
        cx = row(cy)->len;
        if ((!cx))
            return;
    }
    row_t *r = row(cy);
    unsigned n = 1; // 全角の右側・横倍角の右半分は、字の頭まで戻る
    while (((n < cx) && (r->at[(cx - n)] & (TATTR_RIGHT | TATTR_DW_RIGHT))))
        n++;
    const bool dh =
        ((((r->at[(cx - n)] & TATTR_DH) != 0) && ((cy + 1u) < ROWS)));
    erase(cy, (cx - n), cx);
    if (dh)
        erase((cy + 1u), (cx - n), cx);
    cx -= n;
}

// ---- 属性・位置（Machine から、2026-10-16）----
uint32_t rbterm_attr(void) {
    return attr;
}
void rbterm_set_attr(uint32_t a) {
    attr = ((a & (~(uint32_t)POS_BITS)));
}
void rbterm_locate(unsigned x, unsigned y) {
    cx = (((x < COLS) ? x : (COLS - 1u)));
    cy = (((y < ROWS) ? y : (ROWS - 1u)));
}
void rbterm_cursor(unsigned *x, unsigned *y) {
    *x = cx;
    *y = cy;
}

void rbterm_clear(uint32_t a) {
    if ((!S))
        return;
    for (unsigned y = 0; (y < ROWS); (y++))
        clear_row(row(y), (a & (~(uint32_t)POS_BITS)));
    cx = ((cy = 0));
    dirty = (~0u);
}

unsigned rbterm_put_at(unsigned x, unsigned y, const char *s, unsigned n,
                       uint32_t a) {
    if (((!S) || (y >= ROWS)))
        return 0;
    a &= (~(uint32_t)POS_BITS);
    unsigned used = 0;
    for (unsigned i = 0; ((i < n) && (x < COLS));) {
        uint32_t cp = (uint8_t)s[i];
        unsigned nb = 1;
        if ((cp >= 0x80)) {
            nb = ((((cp & 0xE0) == 0xC0)
                       ? 2u
                       : (((cp & 0xF0) == 0xE0)
                              ? 3u
                              : (((cp & 0xF8) == 0xF0) ? 4u : 1u))));
            if (((nb == 1u) || ((i + nb) > n))) {
                i++;
                continue;
            }
            cp &= (((nb == 2u) ? 0x1Fu : ((nb == 3u) ? 0x0Fu : 0x07u)));
            for (unsigned k = 1; (k < nb); (k++))
                cp = (((cp << 6) | ((uint8_t)s[(i + k)] & 0x3Fu)));
        } else if (((cp < 0x20) || (cp == 0x7F))) {
            i++;
            continue;
        } // 制御文字は置かない
        i += nb;
        const unsigned c = cells_of(cp, a);
        if (((x + c) > COLS))
            break; // 右端で切る（折り返さない）
        place(x, y, cp, (c / ((a & TATTR_DW) ? 2u : 1u)), a);
        x += c;
        used += c;
    }
    return used;
}

bool rbterm_cell(unsigned x, unsigned y, uint16_t *code, uint32_t *a) {
    if ((((!S) || (x >= COLS)) || (y >= ROWS)))
        return false;
    *code = row(y)->ch[x];
    *a = row(y)->at[x];
    return true;
}

// セルの字はそのまま、属性だけ書き換える（2026-10-29）。倍角の印（DH / DW）と位置の印
// （全角の右側・右半分・下半分）は残す。呼び手は色と線などの印だけを渡せばよい。
bool rbterm_set_cell_attr(unsigned x, unsigned y, uint32_t a) {
    if ((((!S) || (x >= COLS)) || (y >= ROWS)))
        return false;
    row_t *r = row(y);
    const uint32_t at =
        (((a & (~(uint32_t)KEEP_BITS)) | (r->at[x] & (uint32_t)KEEP_BITS)));
    if ((r->at[x] == at))
        return true;
    r->at[x] = at;
    dirty |= ((1u << y));
    return true;
}

void rbterm_redraw_all(void) {
    dirty = (~0u);
}

// いまのテキスト面を写しへ取り込む（2026-11-16、ファイラーの上の窓で走らせるとき）。描き直さない（画面はもうその形）
void rbterm_capture(void) {
    if ((!S))
        return;
    for (unsigned y = 0; (y < ROWS); (y++)) {
        row_t *r = row(y);
        for (unsigned x = 0; (x < COLS); (x++)) {
            uint16_t c = ' ';
            uint32_t a = BLANK_ATTR;
            if ((!text_get_raw(x, y, (&c), (&a)))) {
                c = ' ';
                a = BLANK_ATTR;
            }
            r->ch[x] = c;
            r->at[x] = a;
        }
        r->len = COLS;
        r->tall = 0;
    }
    cx = ((cy = 0));
    dirty = 0;
}

// 字と属性をそのまま書く（IME の窓の下を戻す。sgx_ime_undraw、2026-11-15）
bool rbterm_set_cell_raw(unsigned x, unsigned y, uint16_t code, uint32_t a) {
    if ((((!S) || (x >= COLS)) || (y >= ROWS)))
        return false;
    row_t *r = row(y);
    if (((r->ch[x] == code) && (r->at[x] == a)))
        return true;
    r->ch[x] = code;
    r->at[x] = a;
    if (((x + 1u) > r->len))
        r->len = (uint8_t)(x + 1u);
    dirty |= ((1u << y));
    return true;
}
// IME の未確定の字を置く位置（2026-11-15）。シェルは自分の端末のカーソルを知らせる（子の Python が打つ行もシェルの端末に出る）
static int hint_x = -1, hint_y;
void rbterm_set_cursor_hint(int x, int y) {
    hint_x = x;
    hint_y = y;
}
void rbterm_ime_cursor(unsigned *x, unsigned *y) {
    if ((hint_x >= 0)) {
        *x = (unsigned)hint_x;
        *y = (unsigned)hint_y;
        return;
    }
    *x = cx;
    *y = cy;
}

// 行数を替える（2026-10-23、画面モード 7 は 25 行）。減らすときはカーソルが入るよう上へ送り、増やすときは増えた行を空にする
void rbterm_set_rows(unsigned n) {
    if (((!n) || (n > RING)))
        n = RING;
    if (((!S) || (n == nrows))) {
        nrows = n;
        return;
    }
    if (((n < nrows) && (cy >= n))) {
        const unsigned k = (((cy - n) + 1u));
        top = (((top + k) % RING));
        cy -= k;
    }
    const unsigned old = nrows;
    nrows = n;
    for (unsigned y = old; (y < n); (y++))
        clear_row(row(y), BLANK_ATTR);
    dirty = (~0u);
}
unsigned rbterm_rows(void) {
    return nrows;
}

bool rbterm_is_open(void) {
    return ((S != NULL));
}

void rbterm_draw(void) {
    // 【2026-11-15】sink の間も描く。シェルの子（mirb・micropython・sgbasic）の出力はシェルの端末へ流れ、シェルはこの写しへ書く
    // （SA->text_put）。以前は sink の間は描かず、子を開いている間シェルの画面が出なかった（青い背景だけ）
    // 【2026-11-20】前のフレームで止めた行の次から描く。いつも 0 行目から描くと、毎フレーム変わる行が多いとき
    // 下の行に順番が回らなかった
    static unsigned next_y;
    if ((!S))
        return;
    for (unsigned i = 0; ((i < ROWS) && dirty); (i++)) {
        const unsigned y = (((next_y + i) % ROWS));
        if ((!(dirty & (1u << y))))
            continue;
        if ((video_app_us_left() < DRAW_US_MIN)) {
            next_y = y;
            return;
        } // 残りは次のフレームで
        dirty &= (~(1u << y));
        const row_t *r = row(y);
        for (unsigned x = 0; (x < COLS); (x++))
            text_put_raw(x, y, r->ch[x], r->at[x]);
    }
    next_y = 0;
    dirty = 0;
}
