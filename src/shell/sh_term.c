// sgsh の端末（2026-11-01）: VT220 の上位互換。画面の中身（セル）を PSRAM に持ち、変わったセルだけテキスト面へ置く。
// 上へ流れた行はバックログ（PSRAM の 256KB の環）へ。PgUp / PgDn で見返す（sh_edit.c）。
//
// 受けるもの:
//   C0: BEL BS HT LF VT FF CR SO SI CAN SUB ESC、C1（8 ビット、UTF-8 の U+0080〜U+009F として）: IND NEL HTS RI SS2 SS3 DCS CSI ST OSC
//   ESC: 7 8 D E H M c Z = > N O n o、( ) * + で G0〜G3（B = ASCII、0 = DEC の線の字、A = 英国、< = DEC 補助）、# 3 4 5 6 8
//   CSI: @ A B C D E F G H I J K L M P S T X Z ` a b c d e f g h l m n r s u、? の DEC の私用の形（?6 ?7 ?25 ?5 ?1 と ?J ?K）、
//        ! p（DECSTR）、" p（DECSCL）、" q（DECSCA）は受けて捨てる
//   SGR（文字の属性。テキスト面の属性をすべて使えるように）:
//        0 戻す、1 太字、2 かすれ（色を暗く）、3 斜体（印だけ）、4 下線、5 / 6 点滅、7 反転、8 見えない、9 取り消し線、21 二重下線（下線）、
//        22 23 24 25 27 28 29 で戻す、30〜37 / 90〜97 文字色、40〜47 / 100〜107 背景色、38 / 48（5;n の 256 色、2;r;g;b）はパレットの近い色、
//        39 / 49 既定の色、51 枠（上下左右の線）、53 上線、54 / 55 枠・上線を戻す、60 右線、62 左線（ISO 6429）、65 で戻す、
//        拡張: 66 背景を透過、67 文字を透過、68 透過を戻す
//   SCO（CSI n SP e）: 字の向き 0 / 2 / 4 / 6 = 0° / 90° / 180° / 270°（奇数は 1 つ下の向き）
//   GSM（CSI 高さ ; 幅 SP B、百分率）: 200 で縦倍角・横倍角（100 で戻す）。SGR 0 でも戻る
//   DECDHL（ESC # 3 / 4）・DECDWL（ESC # 6）・DECSWL（ESC # 5）: 行ごとの倍角（行の桁は 40 まで）
//   答え: DA（ESC [ c、? 62 = VT220）、2 次の DA（ESC [ > c）、DSR（5n・6n・?6n）。キーの先読みに積む
#include "sh.h"
#include <stdio.h>
#include <string.h>

unsigned text_cell_width(
    uint32_t
        cp); // src/video/text.c（フォント ROM の幅。画面は FB を出さないモード 1 なので、タスクから読んでよい）

#define TC 80u
#define CONT 0x110000u // 幅 2 以上の字の続きのセル

// セルの属性（a）: ファームのテキスト面の属性へ直すのは描くとき
#define A_FG(a) ((a) & 15u)
#define A_BG(a) (((a) >> 4) & 15u)
#define A_BOLD 0x00000100u
#define A_FAINT 0x00000200u
#define A_UNDER 0x00000400u
#define A_BLINK 0x00000800u
#define A_REV 0x00001000u
#define A_INVIS 0x00002000u
#define A_STRIKE 0x00004000u
#define A_OVER 0x00008000u
#define A_LEFT 0x00010000u
#define A_RIGHT 0x00020000u
#define A_ROT_SH 18 // 2 ビット: 0 / 90 / 180 / 270
#define A_ROT (3u << A_ROT_SH)
#define A_DH 0x00100000u
#define A_DW 0x00200000u
#define A_FGT 0x00400000u
#define A_BGT 0x00800000u
#define A_ITALIC 0x01000000u
#define A_COLORS 0x000000FFu

#define DEF_FG                                                                 \
    15u // 明るい白・背景は透過（下の FB の絵を見せる。2026-11-02 ユーザー指示）
#define DEF_BG 0u
#define DEF_ATTR (DEF_FG | (DEF_BG << 4) | A_BGT)

typedef struct {
    uint32_t cp, a;
} cell_t;

// 行の属性（DECDHL / DECDWL）
enum { LA_SINGLE = 0, LA_DH_TOP = 3, LA_DH_BOTTOM = 4, LA_DW = 6 };

static unsigned
    TR; // 端末の行（テキスト面の行 - 2。最下行は状態、その上は端末の印）
static cell_t *scr;        // TR x TC
static uint8_t *line_attr; // TR
static uint32_t *shadow_cp,
    *shadow_a; // テキスト面に置いたもの（同じなら置かない）。(TR + 1) x TC
static unsigned cx, cy;
static bool wrap_pending;
static uint32_t cur;      // いまの属性
static unsigned top, bot; // 送りの範囲
static bool origin, autowrap, cursor_on, insert_mode, newline_mode, screen_rev;
static uint8_t tabs[TC];
static char gset[4];     // G0〜G3 の字の集まり
static unsigned gl;      // GL に出している集まり（0 / 1 / 2 / 3）
static int single_shift; // SS2 / SS3（次の 1 字だけ）
static struct {
    unsigned x, y;
    uint32_t a;
    bool origin, wrap;
    char g[4];
    unsigned gl;
} saved;
static bool full_redraw;
// 画面を持たない一時的な文脈（Kernel#system）の出力先。NULL なら今までどおり画面へ（2026-11-03）
static void (*ext_out)(void *user, const char *s, uint32_t n, bool err);
static void *ext_user;
void term_set_ext_out(void (*fn)(void *user, const char *s, uint32_t n,
                                 bool err),
                      void *user) {
    ext_out = fn;
    ext_user = user;
}
void term_headless_init(void) {
    TR = 24;
}
static bool status_shown;
static cell_t *row_tmp; // バックログの 1 行を広げる所（PSRAM）

// 代替画面（less 等で元のシェル画面を退避・復元する、2026-12-14）
static bool alt_active;
static cell_t *alt_scr;
static uint8_t *alt_la;
static unsigned alt_cx, alt_cy, alt_top, alt_bot;
static uint32_t alt_cur;
static bool alt_wrap, alt_cursor_on;

// バックログ: 256KB の環。1 行 = [長さ 2 バイト][中身]。中身は UTF-8 の字と、属性が変わる所に 0xFF + 4 バイト、続きのセルは 0xFE
#define BL_BYTES (256u * 1024u)
#define BL_MAXL 8192u
static uint8_t *bl;
static uint32_t *bl_off;           // 行の頭の位置（BL_MAXL の環）
static unsigned bl_head, bl_count; // いちばん古い行・行の数
static uint32_t bl_w;              // 次に書く位置
static int view;                   // 見返している行の数（0 = いま）

// ---- 解釈の状態 ----
enum { ST_GROUND, ST_ESC, ST_ESC_INT, ST_CSI, ST_STR, ST_STR_ESC };
static int st;
static char esc_int; // ESC のあとの中間の字（( ) * + #）
static unsigned par[16], npar;
static bool par_have;
static char csi_priv, csi_int;
static uint32_t u8_cp;
static unsigned u8_need;

static void reset_state(void);

unsigned term_rows(void) {
    return TR;
}
unsigned term_cols(void) {
    return TC;
}

unsigned term_cell_width(uint32_t cp) {
    if (((cp < 0x20u) || ((cp >= 0x7Fu) && (cp < 0xA0u))))
        return 1;
    const unsigned w = text_cell_width(cp);
    return (((w >= 2u) ? 2u : 1u));
}

static unsigned margin(unsigned row) { // その行の桁の数
    return (((line_attr[row] == LA_SINGLE) ? TC : (TC / 2u)));
}

static cell_t blank_cell(void) {
    cell_t c = {' ', ((cur & ((A_COLORS | A_FGT) | A_BGT)))};
    return c;
}

// 中身が変わっただけなら置き直さない（描くときに前に置いたものと比べる）。全体を置き直すのは force_all だけ
static void mark_all(void) {
}
static void force_all(void) {
    full_redraw = true;
}

bool term_init(void) {
    TR = (((SA->text_rows() >= 4u) ? (SA->text_rows() - 2u) : 2u));
    scr = sh_alloc(((sizeof(cell_t) * TR) * TC));
    line_attr = sh_alloc(TR);
    shadow_cp = sh_alloc(((sizeof(uint32_t) * (TR + 1u)) * TC));
    shadow_a = sh_alloc(((sizeof(uint32_t) * (TR + 1u)) * TC));
    bl_off = sh_alloc((sizeof(uint32_t) * BL_MAXL));
    row_tmp = sh_alloc((sizeof(cell_t) * TC));
    bl = SA->psram_alloc(BL_BYTES, 8);
    alt_active = false;
    alt_scr = NULL;
    alt_la = NULL;
    if ((((((((!scr) || (!line_attr)) || (!shadow_cp)) || (!shadow_a)) ||
           (!bl_off)) ||
          (!bl)) ||
         (!row_tmp)))
        return false;
    memset(bl_off, 0, (sizeof(uint32_t) * BL_MAXL)); // 監査 H2-6
    bl_head = ((bl_count = 0));
    bl_w = 0;
    view = 0;
    reset_state();
    SA->text_clear((SGX_T_FG(DEF_FG) | SGX_T_BG_TRANS));
    return true;
}

static void clear_rows(unsigned r0, unsigned r1) { // [r0, r1]
    const cell_t b = blank_cell();
    for (unsigned r = r0; ((r <= r1) && (r < TR)); (r++)) {
        for (unsigned c = 0; (c < TC); (c++))
            scr[((r * TC) + c)] = b;
        line_attr[r] = LA_SINGLE;
    }
}

static void reset_state(void) {
    cur = DEF_ATTR;
    cx = ((cy = 0));
    wrap_pending = false;
    top = 0;
    bot = ((TR - 1u));
    origin = false;
    autowrap = true;
    cursor_on = true;
    insert_mode = false;
    newline_mode = false;
    screen_rev = false;
    for (unsigned i = 0; (i < TC); (i++))
        tabs[i] = (((i % 8u) == 0u));
    gset[0] = 'B';
    gset[1] = '0';
    gset[2] = 'B';
    gset[3] = 'B';
    gl = 0;
    single_shift = -1;
    saved.x = ((saved.y = 0));
    saved.a = DEF_ATTR;
    saved.origin = false;
    saved.wrap = false;
    memcpy(saved.g, gset, 4);
    saved.gl = 0;
    st = ST_GROUND;
    u8_need = 0;
    clear_rows(0, (TR - 1u));
    force_all();
}

// ---- バックログ ----
static void bl_drop_oldest(void) {
    bl_head = (((bl_head + 1u) % BL_MAXL));
    bl_count--;
}

static uint32_t bl_rec_len(unsigned idx) { // idx: 0 = いちばん古い
    const uint32_t o = bl_off[((bl_head + idx) % BL_MAXL)];
    return ((2u + (uint32_t)(bl[o] | (bl[(o + 1u)] << 8))));
}

// 字 1 つを UTF-8 で書いて長さを返す
static unsigned put_utf8(uint8_t *o, uint32_t cp) {
    if ((cp < 0x80u)) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        o[0] = (uint8_t)(0xC0u | (cp >> 6));
        o[1] = (uint8_t)(0x80u | (cp & 63u));
        return 2;
    }
    if ((cp < 0x10000u)) {
        o[0] = (uint8_t)(0xE0u | (cp >> 12));
        o[1] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
        o[2] = (uint8_t)(0x80u | (cp & 63u));
        return 3;
    }
    o[0] = (uint8_t)(0xF0u | (cp >> 18));
    o[1] = (uint8_t)(0x80u | ((cp >> 12) & 63u));
    o[2] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
    o[3] = (uint8_t)(0x80u | (cp & 63u));
    return 4;
}

// 行の終わりの、既定の色の空白を除いた長さ
static unsigned row_used(const cell_t *L) {
    unsigned end = TC;
    while (((((end > 0) && (L[(end - 1u)].cp == ' ')) &&
             ((L[(end - 1u)].a & (~A_COLORS)) == 0)) &&
            (A_BG(L[(end - 1u)].a) == DEF_BG)))
        end--;
    return end;
}

// 行をバックログの記録の形にする（属性が変われば 0xFF と 4 バイト、
// 全角の続きは 0xFE、字は UTF-8）。長さを返す
static unsigned bl_encode_row(const cell_t *L, uint8_t *tmp) {
    unsigned n = 0;
    const unsigned end = row_used(L);
    uint32_t a = DEF_ATTR;
    for (unsigned c = 0; (c < end); (c++)) {
        if ((L[c].a != a)) {
            a = L[c].a;
            tmp[(n++)] = 0xFF;
            tmp[(n++)] = (uint8_t)a;
            tmp[(n++)] = (uint8_t)(a >> 8);
            tmp[(n++)] = (uint8_t)(a >> 16);
            tmp[(n++)] = (uint8_t)(a >> 24);
        }
        if ((L[c].cp == CONT))
            tmp[(n++)] = 0xFE;
        else
            n += put_utf8((tmp + n), L[c].cp);
    }
    return n;
}

static void bl_push_row(unsigned row) {
    uint8_t tmp[TC * 9u + 8u];
    const unsigned n = bl_encode_row((&scr[(row * TC)]), tmp);
    const uint32_t need = ((2u + n));
    if (((bl_w + need) > BL_BYTES))
        bl_w = 0;
    // 書く所に重なる古い行を落とす（環の順に並んでいるので、古いほうから）
    while ((bl_count > 0)) {
        const uint32_t o = bl_off[bl_head];
        const uint32_t L2 = bl_rec_len(0);
        if (((o < (bl_w + need)) && ((o + L2) > bl_w)))
            bl_drop_oldest();
        else
            break;
    }
    if ((bl_count == BL_MAXL))
        bl_drop_oldest();
    bl[bl_w] = (uint8_t)n;
    bl[(bl_w + 1u)] = (uint8_t)(n >> 8);
    memcpy(((bl + bl_w) + 2u), tmp, n);
    bl_off[((bl_head + bl_count) % BL_MAXL)] = bl_w;
    bl_count++;
    bl_w += need;
    if ((view > 0))
        view++; // 見返している所を動かさない
    // 【2026-12-04、監査 H2-6】古い行を落としたとき view が bl_count を越え、
    // term_flush の (bl_count - view) が負へ回って受け場の外を読んでいた
    if ((view > (int)bl_count))
        view = (int)bl_count;
}

static void bl_decode(unsigned idx, cell_t *out) {
    for (unsigned c = 0; (c < TC); (c++)) {
        out[c].cp = ' ';
        out[c].a = DEF_ATTR;
    }
    const uint32_t o = bl_off[((bl_head + idx) % BL_MAXL)];
    const unsigned n = ((bl[o] | (bl[(o + 1u)] << 8)));
    const uint8_t *p = (((bl + o) + 2u));
    uint32_t a = DEF_ATTR;
    unsigned c = 0, i = 0;
    while (((i < n) && (c < TC))) {
        uint8_t b = p[i];
        if ((b == 0xFF)) {
            a = ((((p[(i + 1u)] | (p[(i + 2u)] << 8)) |
                   ((uint32_t)p[(i + 3u)] << 16)) |
                  ((uint32_t)p[(i + 4u)] << 24)));
            i += 5u;
            continue;
        }
        if ((b == 0xFE)) {
            out[c].cp = CONT;
            out[c].a = a;
            c++;
            i++;
            continue;
        }
        uint32_t cp;
        unsigned k;
        if ((b < 0x80u)) {
            cp = b;
            k = 1;
        } else if ((b < 0xE0u)) {
            cp = ((b & 31u));
            k = 2;
        } else if ((b < 0xF0u)) {
            cp = ((b & 15u));
            k = 3;
        } else {
            cp = ((b & 7u));
            k = 4;
        }
        for (unsigned j = 1; ((j < k) && ((i + j) < n)); (j++))
            cp = (((cp << 6) | (p[(i + j)] & 63u)));
        i += k;
        out[c].cp = cp;
        out[c].a = a;
        c++;
    }
}

unsigned term_backlog_lines(void) {
    return bl_count;
}
bool term_view_active(void) {
    return ((view > 0));
}
void term_view_scroll(int lines) {
    int v = ((view + lines));
    if ((v < 0))
        v = 0;
    if ((v > (int)bl_count))
        v = (int)bl_count;
    if ((v != view)) {
        view = v;
        force_all();
    }
}
void term_view_reset(void) {
    if (view) {
        view = 0;
        force_all();
    }
}

// ---- 送り ----
static void scroll_up(unsigned n) {
    if ((n == 0))
        return;
    if ((n > ((bot - top) + 1u)))
        n = (((bot - top) + 1u));
    for (unsigned k = 0; (k < n); (k++)) {
        if (((top == 0) && (bot == (TR - 1u))))
            bl_push_row(0);
        memmove((&scr[(top * TC)]), (&scr[((top + 1u) * TC)]),
                ((sizeof(cell_t) * TC) * (bot - top)));
        memmove((&line_attr[top]), (&line_attr[(top + 1u)]), (bot - top));
        clear_rows(bot, bot);
    }
    mark_all();
}
static void scroll_down(unsigned n) {
    if ((n == 0))
        return;
    if ((n > ((bot - top) + 1u)))
        n = (((bot - top) + 1u));
    for (unsigned k = 0; (k < n); (k++)) {
        memmove((&scr[((top + 1u) * TC)]), (&scr[(top * TC)]),
                ((sizeof(cell_t) * TC) * (bot - top)));
        memmove((&line_attr[(top + 1u)]), (&line_attr[top]), (bot - top));
        clear_rows(top, top);
    }
    mark_all();
}
static void index_down(void) {
    if ((cy == bot))
        scroll_up(1);
    else if ((cy < (TR - 1u)))
        cy++;
}
static void reverse_index(void) {
    if ((cy == top))
        scroll_down(1);
    else if ((cy > 0))
        cy--;
}

void term_scroll_up_bottom(void) {
    cy = ((TR - 1u));
    cx = 0;
    wrap_pending = false;
    index_down();
}

void term_clear_to_backlog(void) {
    if ((!scr))
        return;
    unsigned last = 0; // 中身のある最後の行まで送る
    for (unsigned r = 0; (r < TR); (r++))
        for (unsigned c = 0; (c < TC); (c++))
            if ((scr[((r * TC) + c)].cp != ' '))
                last = ((r + 1u));
    for (unsigned r = 0; (r < last); (r++))
        bl_push_row(r);
    clear_rows(0, (TR - 1u));
    cx = ((cy = 0));
    wrap_pending = false;
    mark_all();
}

// ---- 字を置く ----
static void fix_wide_at(
    unsigned row,
    unsigned col) { // (row, col) を書き換える前に、そこに掛かる幅の広い字を消す
    cell_t *L = (&scr[(row * TC)]);
    if ((L[col].cp == CONT)) {
        unsigned c = col;
        while (((c > 0) && (L[c].cp == CONT)))
            c--;
        for (unsigned k = c; ((k < TC) && ((k == c) || (L[k].cp == CONT)));
             (k++))
            L[k] = blank_cell();
    }
    for (unsigned k = (col + 1u); ((k < TC) && (L[k].cp == CONT)); (k++))
        L[k] = blank_cell();
}

static uint32_t dec_graphics(uint32_t c) { // DEC の線の字（0x5F〜0x7E）
    static const uint16_t t[32] = {
        0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
        0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
        0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
        0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7};
    return ((((c >= 0x5Fu) && (c <= 0x7Eu)) ? t[(c - 0x5Fu)] : c));
}

static uint32_t map_charset(uint32_t c) {
    if (((c < 0x20u) || (c > 0x7Eu)))
        return c;
    const unsigned g = (((single_shift >= 0) ? (unsigned)single_shift : gl));
    single_shift = -1;
    switch (gset[g]) {
    case '0':
        return dec_graphics(c);
    case 'A':
        return (((c == '#') ? 0x00A3u : c)); // 英国
    default:
        return c;
    }
}

static void put_char(uint32_t cp) {
    cp = map_charset(cp);
    unsigned w = term_cell_width(cp);
    if ((cur & A_DW))
        w *= 2u;
    const unsigned m = margin(cy);
    if ((w > m))
        w = m;
    if ((wrap_pending || ((cx + w) > m))) {
        if (autowrap) {
            cx = 0;
            index_down();
        } else if (((cx + w) > m))
            cx = ((m - w));
        wrap_pending = false;
    }
    cell_t *L = (&scr[(cy * TC)]);
    if (insert_mode) {
        for (unsigned c = (TC - 1u); (c >= (cx + w)); (c--))
            L[c] = L[(c - w)];
    }
    fix_wide_at(cy, cx);
    if ((w > 1u))
        fix_wide_at(cy, ((cx + w) - 1u));
    L[cx].cp = cp;
    L[cx].a = cur;
    for (unsigned k = 1; (k < w); (k++)) {
        L[(cx + k)].cp = CONT;
        L[(cx + k)].a = cur;
    }
    if (((cx + w) >= m)) {
        cx = ((m - 1u));
        wrap_pending = true;
    } else
        cx += w;
}

// ---- 消す ----
static void erase_cells(unsigned row, unsigned c0, unsigned c1) { // [c0, c1)
    if ((c1 > TC))
        c1 = TC;
    if ((c0 < c1)) {
        fix_wide_at(row, c0);
        if ((c1 > 0))
            fix_wide_at(row, (c1 - 1u));
    }
    for (unsigned c = c0; (c < c1); (c++))
        scr[((row * TC) + c)] = blank_cell();
}

void term_erase_below(void) {
    erase_cells(cy, cx, TC);
    if (((cy + 1u) < TR))
        clear_rows((cy + 1u), (TR - 1u));
    wrap_pending = false;
}

void term_cursor_pos(unsigned *row, unsigned *col) {
    *row = cy;
    *col = ((cx + (wrap_pending ? 1u : 0u)));
}
void term_goto(unsigned row, unsigned col) {
    cy = (((row < TR) ? row : (TR - 1u)));
    cx = (((col < TC) ? col : (TC - 1u)));
    wrap_pending = false;
}

// ---- 色 ----
static unsigned
nearest_color(unsigned r, unsigned g,
              unsigned b) { // 0..255 からテキスト面のパレットのいちばん近い色
    unsigned best = 0, bd = (~0u);
    for (unsigned i = 0; (i < 16u); (i++)) {
        const uint16_t v = SA->text_palette_get(i); // RGB555（R が下位）
        const int pr = (int)(((v & 31u) * 255u) / 31u),
                  pg = (int)((((v >> 5) & 31u) * 255u) / 31u),
                  pb = (int)((((v >> 10) & 31u) * 255u) / 31u);
        const unsigned d = (unsigned)((((pr - (int)r) * (pr - (int)r)) +
                                       ((pg - (int)g) * (pg - (int)g))) +
                                      ((pb - (int)b) * (pb - (int)b)));
        if ((d < bd)) {
            bd = d;
            best = i;
        }
    }
    return best;
}
static const uint8_t ansi_to_pc98[8] = {
    0, 2, 4, 6, 1,
    3, 5, 7}; // 黒・赤・緑・黄・青・紫・水・白 -> PC-98 の並び（rbterm.c と同じ）
static unsigned color256(unsigned n) {
    if ((n < 8u))
        return ansi_to_pc98[n];
    if ((n < 16u))
        return (((n == 8u) ? 7u : (ansi_to_pc98[(n - 8u)] + 8u)));
    if ((n < 232u)) {
        static const uint8_t lv[6] = {0, 95, 135, 175, 215, 255};
        n -= 16u;
        return nearest_color(lv[(n / 36u)], lv[((n / 6u) % 6u)], lv[(n % 6u)]);
    }
    const unsigned g = ((8u + ((n - 232u) * 10u)));
    return nearest_color(g, g, g);
}
static unsigned faint_color(unsigned c) {
    const uint16_t v = SA->text_palette_get(c);
    return nearest_color((((v & 31u) * 255u) / 62u),
                         ((((v >> 5) & 31u) * 255u) / 62u),
                         ((((v >> 10) & 31u) * 255u) / 62u));
}
static void set_fg(unsigned c) {
    cur = (((cur & (~(15u | A_FGT))) | (c & 15u)));
}
static void set_bg(unsigned c) {
    cur = (((cur & (~(0xF0u | A_BGT))) | ((c & 15u) << 4)));
}

// SGR のうち、属性の印を立てる・下ろすだけのもの（下ろしてから立てる）
static const struct {
    uint8_t code;
    uint32_t set, clr;
} sgr_bits[] = {
    {1, A_BOLD, 0},
    {2, A_FAINT, 0},
    {3, A_ITALIC, 0},
    {4, A_UNDER, 0},
    {21, A_UNDER, 0},
    {5, A_BLINK, 0},
    {6, A_BLINK, 0},
    {7, A_REV, 0},
    {8, A_INVIS, 0},
    {9, A_STRIKE, 0},
    {22, 0, ((A_BOLD | A_FAINT))},
    {23, 0, A_ITALIC},
    {24, 0, A_UNDER},
    {25, 0, A_BLINK},
    {27, 0, A_REV},
    {28, 0, A_INVIS},
    {29, 0, A_STRIKE},
    {51, ((((A_OVER | A_UNDER) | A_LEFT) | A_RIGHT)), 0}, // 枠
    {53, A_OVER, 0},
    {54, 0, ((((A_OVER | A_UNDER) | A_LEFT) | A_RIGHT))},
    {55, 0, A_OVER},
    {60, A_RIGHT, 0}, // ISO 6429: 右の線
    {62, A_LEFT, 0},  // 左の線
    {65, 0, ((A_LEFT | A_RIGHT))},
    {66, A_BGT, 0}, // 拡張: 背景を透過
    {67, A_FGT, 0}, // 拡張: 文字を透過
    {68, 0, ((A_FGT | A_BGT))},
};

// 38 / 48 の続き（5;n = 256 色、2;r;g;b = RGB）。
// 使った引数の数だけ i を進める。
// 形が合わなければ残りの引数を全部捨てる（i = npar）
static void sgr_ext_color(unsigned v, unsigned *i) {
    unsigned c;
    if (((((*i) + 2u) < npar) && (par[((*i) + 1u)] == 5u))) {
        c = color256((par[((*i) + 2u)] & 255u));
        (*i) += 2u;
    } else if (((((*i) + 4u) < npar) && (par[((*i) + 1u)] == 2u))) {
        c = nearest_color((par[((*i) + 2u)] & 255u),
                          (par[((*i) + 3u)] & 255u), (par[((*i) + 4u)] & 255u));
        (*i) += 4u;
    } else {
        (*i) = npar;
        return;
    }
    if ((v == 38))
        set_fg(c);
    else
        set_bg(c);
}

// 30〜37・40〜47・90〜97・100〜107 の色。当たらなければ何もしない
static void sgr_basic_color(unsigned v) {
    if (((v >= 30) && (v <= 37)))
        set_fg(ansi_to_pc98[(v - 30)]);
    else if (((v >= 40) && (v <= 47)))
        set_bg(ansi_to_pc98[(v - 40)]);
    else if (((v >= 90) && (v <= 97)))
        set_fg(((v == 90) ? 7u : (ansi_to_pc98[(v - 90)] + 8u)));
    else if (((v >= 100) && (v <= 107)))
        set_bg(((v == 100) ? 7u : (ansi_to_pc98[(v - 100)] + 8u)));
}

// 1 つの SGR の番号（38 / 48 は続きの引数も読むので i を進めうる）
static void sgr_one(unsigned *i) {
    const unsigned v = par[(*i)];
    for (unsigned k = 0; (k < (sizeof sgr_bits / sizeof sgr_bits[0])); (k++))
        if ((sgr_bits[k].code == v)) {
            cur = (((cur & (~sgr_bits[k].clr)) | sgr_bits[k].set));
            return;
        }
    if ((v == 0))
        cur = DEF_ATTR;
    else if ((v == 39))
        set_fg(DEF_FG);
    else if ((v == 49)) {
        set_bg(DEF_BG);
        cur |= A_BGT; // 既定の背景は透過
    } else if (((v == 38) || (v == 48)))
        sgr_ext_color(v, i);
    else
        sgr_basic_color(v);
}

static void sgr(void) {
    if ((npar == 0)) {
        par[0] = 0;
        npar = 1;
    }
    for (unsigned i = 0; (i < npar); (i++))
        sgr_one((&i));
}

// ---- 答え ----
void term_reply(const char *s) {
    sh_unget_keys(s);
}

static unsigned P(unsigned i, unsigned def) {
    return ((((i < npar) && par[i]) ? par[i] : def));
}

static void cup(unsigned row1, unsigned col1) { // 1 から
    unsigned r = ((row1 - 1u)), c = ((col1 - 1u));
    if (origin) {
        r += top;
        if ((r > bot))
            r = bot;
    }
    if ((r >= TR))
        r = ((TR - 1u));
    const unsigned m = margin(r);
    if ((c >= m))
        c = ((m - 1u));
    cy = r;
    cx = c;
    wrap_pending = false;
}

static void set_mode(bool on) {
    for (unsigned i = 0; (i < npar); (i++)) {
        const unsigned v = par[i];
        if ((csi_priv == '?')) {
            switch (v) {
            case 5:
                screen_rev = on;
                force_all();
                break;
            case 6:
                origin = on;
                cup(1, 1);
                break;
            case 7:
                autowrap = on;
                break;
            case 25:
                cursor_on = on;
                break;
            default:
                break; // ?1（カーソルキー）など: このシェルの中では意味が無い
            }
        } else {
            if ((v == 4))
                insert_mode = on;
            else if ((v == 20))
                newline_mode = on;
        }
    }
}

// 中間の字（' '・'!' など）の付いた CSI。DECSTR・SCO の字の向き・
// GSM の字の大きさのほかは受けて捨てる（" p・" q など）
static void csi_intermediate(char f) {
    if (((csi_int == '!') && (f == 'p'))) { // DECSTR（やわらかいリセット）
        cur = DEF_ATTR;
        insert_mode = false;
        origin = false;
        autowrap = true;
        cursor_on = true;
        top = 0;
        bot = ((TR - 1u));
        gset[0] = 'B';
        gset[1] = '0';
        gl = 0;
    } else if (((csi_int == ' ') && (f == 'e'))) { // SCO: 字の向き
        const unsigned v = ((npar ? par[0] : 0));
        cur = (((cur & (~A_ROT)) | (((v / 2u) & 3u) << A_ROT_SH)));
    } else if (((csi_int == ' ') && (f == 'B'))) {
        // GSM: 字の大きさ（高さ%; 幅%）
        const unsigned h = P(0, 100), w = P(1, 100);
        cur &= (~(A_DH | A_DW));
        if ((h >= 150u))
            cur |= A_DH;
        if ((w >= 150u))
            cur |= A_DW;
    }
}

// タブ: CHT（I、前へ）と CBT（Z、後ろへ）。回数は桁数までで十分（巨大な値で長く
// 回っていた。監査・低）
static void csi_tabs(char f) {
    for (unsigned n = ((P(0, 1) < TC) ? P(0, 1) : TC); n; (n--)) {
        if ((f == 'I')) {
            do
                cx++;
            while (((cx < (TC - 1u)) && (!tabs[cx])));
            if ((cx >= TC))
                cx = ((TC - 1u));
        } else {
            while ((cx > 0)) {
                cx--;
                if (tabs[cx])
                    break;
            }
        }
    }
}

// カーソルの移動（CUU・CUD・CUF・CUB・CNL・CPL・CHA・CUP・VPA・CHT・CBT）。
// 受けた字なら true
// 上下の動き（A B e E F d）。受けたら true
static bool csi_move_v(char f, unsigned n) {
    switch (f) {
    case 'A': {
        const unsigned lim = (((cy >= top) ? top : 0));
        cy = (((cy >= (lim + n)) ? (cy - n) : lim));
        return true;
    }
    case 'B':
    case 'e': {
        const unsigned lim = (((cy <= bot) ? bot : (TR - 1u)));
        cy = ((((cy + n) <= lim) ? (cy + n) : lim));
        return true;
    }
    case 'E':
        cy = ((((cy + n) <= bot) ? (cy + n) : bot));
        cx = 0;
        return true;
    case 'F':
        cy = (((cy >= (top + n)) ? (cy - n) : top));
        cx = 0;
        return true;
    case 'd': {
        unsigned r = ((n - 1u));
        if (origin)
            r += top;
        cy = (((r < TR) ? r : (TR - 1u)));
        return true;
    }
    default:
        return false;
    }
}

// 左右の動き（C a D G `）。受けたら true
static bool csi_move_h(char f, unsigned n) {
    switch (f) {
    case 'C':
    case 'a': {
        const unsigned m = margin(cy);
        cx = ((((cx + n) < m) ? (cx + n) : (m - 1u)));
        return true;
    }
    case 'D':
        cx = (((cx >= n) ? (cx - n) : 0));
        return true;
    case 'G':
    case '`': {
        const unsigned m = margin(cy);
        cx = ((((n - 1u) < m) ? (n - 1u) : (m - 1u)));
        return true;
    }
    default:
        return false;
    }
}

static bool csi_move(char f) {
    const unsigned n = P(0, 1);
    if ((csi_move_v(f, n) || csi_move_h(f, n))) {
        wrap_pending = false;
        return true;
    }
    if (((f == 'H') || (f == 'f'))) {
        cup(n, P(1, 1));
        return true; // cup が wrap_pending を下ろす
    }
    if (((f == 'I') || (f == 'Z'))) {
        csi_tabs(f);
        return true; // タブは折り返しの待ちを変えない
    }
    return false;
}

// ICH（@）と DCH（P）: 行の中で字を挿す・消す
static void csi_ins_del_chars(char f) {
    unsigned n = P(0, 1);
    cell_t *L = (&scr[(cy * TC)]);
    if ((n > (TC - cx)))
        n = ((TC - cx));
    if ((f == '@')) {
        memmove((&L[(cx + n)]), (&L[cx]), (sizeof(cell_t) * ((TC - cx) - n)));
        for (unsigned k = 0; (k < n); (k++))
            L[(cx + k)] = blank_cell();
    } else {
        fix_wide_at(cy, cx);
        memmove((&L[cx]), (&L[(cx + n)]), (sizeof(cell_t) * ((TC - cx) - n)));
        for (unsigned k = (TC - n); (k < TC); (k++))
            L[k] = blank_cell();
    }
    wrap_pending = false;
}

// IL（L）と DL（M）: 送りの範囲の中で行を挿す・消す
static void csi_ins_del_lines(char f) {
    if (((cy < top) || (cy > bot)))
        return;
    const unsigned t0 = top;
    top = cy;
    if ((f == 'L'))
        scroll_down(P(0, 1));
    else {
        unsigned n = P(0, 1);
        if ((n > ((bot - top) + 1u)))
            n = (((bot - top) + 1u));
        for (unsigned k = 0; (k < n); (k++)) {
            memmove((&scr[(top * TC)]), (&scr[((top + 1u) * TC)]),
                    ((sizeof(cell_t) * TC) * (bot - top)));
            memmove((&line_attr[top]), (&line_attr[(top + 1u)]), (bot - top));
            clear_rows(bot, bot);
        }
        mark_all();
    }
    top = t0;
    cx = 0;
    wrap_pending = false;
}

// ED（J）と EL（K）
static void csi_erase(char f) {
    const unsigned v = ((npar ? par[0] : 0));
    if ((f == 'J')) {
        if ((v == 0))
            term_erase_below();
        else if ((v == 1)) {
            if (cy)
                clear_rows(0, (cy - 1u));
            erase_cells(cy, 0, (cx + 1u));
        } else if (((v == 2) || (v == 3)))
            clear_rows(0, (TR - 1u));
        return;
    }
    if ((v == 0))
        erase_cells(cy, cx, TC);
    else if ((v == 1))
        erase_cells(cy, 0, (cx + 1u));
    else
        erase_cells(cy, 0, TC);
    wrap_pending = false;
}

// 画面の中身を変えるもの（ICH・DCH・IL・DL・ED・EL・SU・SD・ECH）。
// 受けた字なら true
static bool csi_edit(char f) {
    switch (f) {
    case '@':
    case 'P':
        csi_ins_del_chars(f);
        break;
    case 'L':
    case 'M':
        csi_ins_del_lines(f);
        break;
    case 'J':
    case 'K':
        csi_erase(f);
        break;
    case 'S':
        scroll_up(P(0, 1));
        break;
    case 'T':
        scroll_down(P(0, 1));
        break;
    case 'X':
        erase_cells(cy, cx, (cx + P(0, 1)));
        wrap_pending = false;
        break;
    default:
        return false;
    }
    return true;
}

// 問い合わせへの答え: DA（c）と DSR（n）
static void csi_report(char f) {
    const unsigned v = ((npar ? par[0] : 0));
    if ((f == 'c')) {
        if ((csi_priv == '>'))
            term_reply("\x1b[>1;10;0c");
        else if ((v == 0))
            term_reply("\x1b[?62;1;2;6;7;8;9c"); // VT220
    } else if ((v == 5)) {
        term_reply("\x1b[0n");
    } else if ((v == 6)) {
        const unsigned r = (((origin ? (cy - top) : cy) + 1u));
        char rep[48];
        snprintf(rep, sizeof rep,
                 ((csi_priv == '?') ? "\x1b[?%u;%uR" : "\x1b[%u;%uR"), r,
                 (cx + 1u));
        term_reply(rep);
    }
}

// DECSTBM（r）: 送りの範囲
static void csi_margins(void) {
    const unsigned t = ((P(0, 1) - 1u));
    unsigned b = ((P(1, TR) - 1u));
    if ((b >= TR))
        b = ((TR - 1u));
    if ((t < b)) {
        top = t;
        bot = b;
        cup(1, 1);
    }
}

// 状態を変えるもの（TBC・SM・RM・SGR・DECSTBM・SCOSC・SCORC）と答え
static void csi_state(char f) {
    switch (f) {
    case 'c':
    case 'n':
        csi_report(f);
        break;
    case 'g':
        if (((npar ? par[0] : 0) == 0))
            tabs[cx] = 0;
        else if ((par[0] == 3))
            memset(tabs, 0, sizeof tabs);
        break;
    case 'h':
    case 'l':
        set_mode((f == 'h'));
        break;
    case 'm':
        sgr();
        break;
    case 'r':
        csi_margins();
        break;
    case 's':
        saved.x = cx;
        saved.y = cy;
        saved.a = cur;
        break;
    case 'u':
        cx = saved.x;
        cy = saved.y;
        cur = saved.a;
        wrap_pending = false;
        break;
    default:
        break; // REP（b）など: 前の字を持たないので何もしない
    }
}

static void csi_final(char f) {
    if (csi_int) {
        csi_intermediate(f);
        return;
    }
    if (csi_move(f))
        return;
    if (csi_edit(f))
        return;
    csi_state(f);
}

// ESC # の続き: DECALN（8）と行の大きさ
// （3・4 = 倍角の上下、5 = ふつう、6 = 倍幅）
static void esc_line(char f) {
    if ((f == '8')) { // DECALN
        for (unsigned i = 0; (i < (TR * TC)); (i++)) {
            scr[i].cp = 'E';
            scr[i].a = DEF_ATTR;
        }
        memset(line_attr, 0, TR);
        top = 0;
        bot = ((TR - 1u));
        cx = ((cy = 0));
        mark_all();
    } else if (((f >= '3') && (f <= '6'))) {
        line_attr[cy] = (uint8_t)((f == '5') ? LA_SINGLE : (f - '0'));
        if ((cx >= margin(cy)))
            cx = ((margin(cy) - 1u));
        mark_all();
    }
}

// ESC 7 / ESC 8（DECSC / DECRC）: 位置・属性・原点・折り返しの待ち・字の集まり
static void esc_save(bool save) {
    if (save) {
        saved.x = cx;
        saved.y = cy;
        saved.a = cur;
        saved.origin = origin;
        saved.wrap = wrap_pending;
        memcpy(saved.g, gset, 4);
        saved.gl = gl;
    } else {
        cx = saved.x;
        cy = saved.y;
        cur = saved.a;
        origin = saved.origin;
        wrap_pending = saved.wrap;
        memcpy(gset, saved.g, 4);
        gl = saved.gl;
    }
}

// ESC N O（1 字だけ G2 / G3）と ESC n o（GL を G2 / G3 に）。受けたら true
static bool esc_shift(char f) {
    switch (f) {
    case 'N':
        single_shift = 2;
        return true;
    case 'O':
        single_shift = 3;
        return true;
    case 'n':
        gl = 2;
        return true;
    case 'o':
        gl = 3;
        return true;
    default:
        return false;
    }
}

static void esc_final(char f) {
    if ((esc_int == '#')) {
        esc_line(f);
        return;
    }
    if (((esc_int >= '(') && (esc_int <= '+'))) { // ( ) * + = G0〜G3
        gset[(esc_int - '(')] = f;
        return;
    }
    if (esc_shift(f))
        return;
    switch (f) {
    case '7':
    case '8':
        esc_save((f == '7'));
        break;
    case 'D':
        index_down();
        break;
    case 'E':
        cx = 0;
        index_down();
        wrap_pending = false;
        break;
    case 'H':
        tabs[cx] = 1;
        break;
    case 'M':
        reverse_index();
        wrap_pending = false;
        break;
    case 'c':
        reset_state();
        break;
    case 'Z':
        term_reply("\x1b[?62;1;2;6;7;8;9c");
        break;
    default:
        break; // = > ~ } | など
    }
}

static void c0(uint32_t c) {
    switch (c) {
    case 0x08:
        if ((cx > 0))
            cx--;
        wrap_pending = false;
        break;
    case 0x09: {
        const unsigned m = margin(cy);
        do
            cx++;
        while (((cx < (m - 1u)) && (!tabs[cx])));
        if ((cx >= m))
            cx = ((m - 1u));
        break;
    }
    case 0x0A:
    case 0x0B:
    case 0x0C:
        index_down();
        if (newline_mode)
            cx = 0;
        wrap_pending = false;
        break;
    case 0x0D:
        cx = 0;
        wrap_pending = false;
        break;
    case 0x0E:
        gl = 1;
        break;
    case 0x0F:
        gl = 0;
        break;
    default:
        break; // BEL など
    }
}

static void begin_csi(void) {
    st = ST_CSI;
    npar = 0;
    par_have = false;
    csi_priv = 0;
    csi_int = 0;
    memset(par, 0, sizeof par);
}

static void c1(uint32_t c) { // 8 ビットの制御
    switch (c) {
    case 0x84:
        index_down();
        break;
    case 0x85:
        cx = 0;
        index_down();
        break;
    case 0x88:
        tabs[cx] = 1;
        break;
    case 0x8D:
        reverse_index();
        break;
    case 0x8E:
        single_shift = 2;
        break;
    case 0x8F:
        single_shift = 3;
        break;
    case 0x9B:
        begin_csi();
        break;
    case 0x90:
    case 0x9D:
    case 0x9E:
    case 0x9F:
    case 0x98:
        st = ST_STR;
        break;
    default:
        break;
    }
}

// 文字列の中（OSC・DCS・APC・PM・SOS）: BEL か ST（ESC \ か 0x9C）まで捨てる
static void feed_str(uint32_t c) {
    if ((st == ST_STR_ESC)) {
        st = (((c == '\\') ? ST_GROUND : ST_STR));
        return;
    }
    if (((c == 0x07) || (c == 0x9C)))
        st = ST_GROUND;
    else if ((c == 0x1B))
        st = ST_STR_ESC;
}

// ESC の次の字
static void feed_esc(uint32_t c) {
    if ((c == '[')) {
        begin_csi();
        return;
    }
    if ((((((c == ']') || (c == 'P')) || (c == '_')) || (c == '^')) ||
         (c == 'X'))) {
        st = ST_STR;
        return;
    }
    if ((c == '\\')) {
        st = ST_GROUND;
        return;
    }
    if (((c >= 0x20u) && (c <= 0x2Fu))) {
        esc_int = (char)c;
        st = ST_ESC_INT;
        return;
    }
    st = ST_GROUND;
    esc_final((char)c);
}

// CSI の中の数字。65535 で頭打ち（xterm と同じ）。頭打ちにしないと
// ESC[4r ESC[49E ESC[4294967295F で top + n があふれ、カーソルの行が画面の外へ
// 出て行の表の外を読んだ（test_sh_term の乱数の比べで見つけた、2026-12-13）
static void csi_digit(uint32_t c) {
    if ((npar == 0))
        npar = 1;
    if ((npar <= 16u)) {
        const unsigned v = (((par[(npar - 1u)] * 10u) + (unsigned)(c - '0')));
        par[(npar - 1u)] = (((v > 65535u) ? 65535u : v));
    }
    par_have = true;
}

// CSI の中の字（引数・区切り・私用の印・中間の字・終わりの字）
static void feed_csi(uint32_t c) {
    if (((c >= '0') && (c <= '9'))) {
        csi_digit(c);
    } else if (((c == ';') || (c == ':'))) {
        if ((npar == 0))
            npar = 1;
        if ((npar < 16u))
            npar++;
    } else if (((c >= 0x3Cu) && (c <= 0x3Fu))) {
        csi_priv = (char)c;
    } else if (((c >= 0x20u) && (c <= 0x2Fu))) {
        csi_int = (char)c;
    } else {
        st = ST_GROUND;
        if (((c >= 0x40u) && (c <= 0x7Eu)))
            csi_final((char)c);
    }
}

static void feed(uint32_t c) {
    if (((c == 0x18) || (c == 0x1A))) { // CAN / SUB
        st = ST_GROUND;
        return;
    }
    if (((st == ST_STR) || (st == ST_STR_ESC))) {
        feed_str(c);
        return;
    }
    if ((c == 0x1B)) {
        st = ST_ESC;
        esc_int = 0;
        return;
    }
    if ((c < 0x20u)) {
        c0(c);
        return;
    }
    if (((c >= 0x80u) && (c < 0xA0u))) {
        c1(c);
        return;
    }
    if ((st == ST_ESC))
        feed_esc(c);
    else if ((st == ST_ESC_INT)) {
        st = ST_GROUND;
        esc_final((char)c);
    } else if ((st == ST_CSI))
        feed_csi(c);
    else
        put_char(c);
}

void term_out_nolog(const char *s, uint32_t n) {
    if (ext_out) {
        ext_out(ext_user, s, n, false);
        return;
    }
    if ((!scr))
        return;
    for (uint32_t i = 0; (i < n); (i++)) {
        const uint8_t b = (uint8_t)s[i];
        if (u8_need) {
            if (((b & 0xC0u) == 0x80u)) {
                u8_cp = (((u8_cp << 6) | (b & 63u)));
                if (((--u8_need) == 0))
                    feed(((u8_cp > 0x10FFFFu) ? 0xFFFDu : u8_cp));
                continue;
            }
            u8_need = 0;
            feed(0xFFFDu);
        }
        if ((b < 0x80u))
            feed(b);
        else if (((b & 0xE0u) == 0xC0u)) {
            u8_cp = ((b & 31u));
            u8_need = 1;
        } else if (((b & 0xF0u) == 0xE0u)) {
            u8_cp = ((b & 15u));
            u8_need = 2;
        } else if (((b & 0xF8u) == 0xF0u)) {
            u8_cp = ((b & 7u));
            u8_need = 3;
        } else
            feed(0xFFFDu);
    }
}
void term_out(const char *s, uint32_t n) {
    term_out_nolog(s, n);
    if ((!ext_out))
        SA->log(
            s,
            n); // UART にも写す（遠隔で様子を見るため。行の編集の描き直しは写さない）
}
void term_outs(const char *s) {
    term_out(s, (uint32_t)strlen(s));
}
void term_outs_nolog(const char *s) {
    term_out_nolog(s, (uint32_t)strlen(s));
}

// ---- 描く ----
// 端末の属性の印と、それに当たるテキスト面の属性
static const struct {
    uint32_t a, t;
} attr_map[] = {
    {A_BOLD, SGX_T_BOLD},         {A_UNDER, SGX_T_UNDER},
    {A_BLINK, SGX_T_BLINK},       {A_STRIKE, SGX_T_STRIKE},
    {A_OVER, SGX_T_OVER},         {A_LEFT, SGX_T_LEFT_LINE},
    {A_RIGHT, SGX_T_RIGHT_LINE},  {A_DH, SGX_T_DH},
    {A_DW, SGX_T_DW},             {A_INVIS, SGX_T_FG_TRANS},
    {A_FGT, SGX_T_FG_TRANS},      {A_BGT, SGX_T_BG_TRANS},
};

static uint32_t to_sgx(uint32_t a, bool cursor) {
    unsigned fg = A_FG(a), bg = A_BG(a);
    if ((a & A_FAINT))
        fg = faint_color(fg);
    uint32_t t = ((SGX_T_FG(fg) | SGX_T_BG(bg)));
    for (unsigned i = 0; (i < (sizeof attr_map / sizeof attr_map[0])); (i++))
        if ((a & attr_map[i].a))
            t |= attr_map[i].t;
    static const uint32_t rot[4] = {0, SGX_T_ROT90, SGX_T_ROT180,
                                    SGX_T_ROT270};
    t |= rot[(((a & A_ROT) >> A_ROT_SH) & 3u)];
    // 反転は 3 つの重ね（印・画面全体の反転・カーソル）の偶奇
    const bool rev = (((((a & A_REV) != 0) != screen_rev) != cursor));
    if (rev)
        t |= SGX_T_REVERSE;
    return t;
}

// 上の行の倍角が覆っている行: 写しを「描いていない」にする
static void put_row_covered(uint32_t *scp, uint32_t *sa, uint8_t *covered) {
    for (unsigned c = 0; (c < TC); (c++)) {
        scp[c] = 0xFFFFFFFFu;
        sa[c] = 0;
    }
    memset(covered, 0, TC);
}

// 1 字を置く（変わったときだけ）。縦倍角なら下の行の覆いを below に
static void put_cell(unsigned row, unsigned col, uint32_t cp, uint32_t a,
                     bool is_cur, uint32_t *scp, uint32_t *sa,
                     const uint8_t *covered, uint8_t *below) {
    const uint32_t t = to_sgx(a, is_cur);
    if (covered[col]) {
        scp[col] = 0xFFFFFFFFu;
        return;
    }
    if ((((scp[col] != cp) || (sa[col] != t)) || full_redraw)) {
        SA->text_put(col, row, ((cp < 0x20u) ? ' ' : cp), t);
        scp[col] = cp;
        sa[col] = t;
    }
    if ((a & A_DH)) { // 下の行を覆う
        const unsigned w = ((term_cell_width(cp) * ((a & A_DW) ? 2u : 1u)));
        for (unsigned k = 0; ((k < w) && ((col + k) < TC)); (k++))
            below[(col + k)] = 1;
    }
}

static void put_row(unsigned row, const cell_t *L, uint8_t la, uint8_t la_above,
                    uint8_t *covered, bool cur_here, unsigned cur_col) {
    uint32_t *scp = (&shadow_cp[(row * TC)]), *sa = (&shadow_a[(row * TC)]);
    if (((la == LA_DH_BOTTOM) && (la_above == LA_DH_TOP))) {
        put_row_covered(scp, sa, covered);
        return;
    }
    uint8_t below[TC];
    memset(below, 0, sizeof below);
    const bool dbl = ((la != LA_SINGLE));
    for (unsigned c = 0; (c < TC); (c++)) {
        const unsigned col = ((dbl ? (c * 2u) : c));
        if ((col >= TC))
            break;
        uint32_t cp = L[c].cp, a = L[c].a;
        if ((cp == CONT)) {
            if ((!dbl)) {
                scp[col] = CONT;
                sa[col] = a;
            }
            continue;
        }
        if (dbl)
            a |= A_DW;
        if ((la == LA_DH_TOP))
            a |= A_DH;
        put_cell(row, col, cp, a, (cur_here && (c == cur_col)), scp, sa,
                 covered, below);
    }
    memcpy(covered, below, TC);
}

static void draw_status(void) {
    const unsigned row = TR; // 端末のすぐ下の行
    if ((view > 0)) {
        char s[96];
        snprintf(
            s, sizeof s,
            " backlog %u / %u lines  (PgUp / PgDn, Shift+Up / Down; other keys: back) ",
            (unsigned)view, bl_count);
        unsigned n = (unsigned)strlen(s);
        for (unsigned c = 0; (c < TC); (c++))
            SA->text_put(c, row, ((c < n) ? (uint8_t)s[c] : ' '),
                         (SGX_T_FG(0) | SGX_T_BG(6)));
        status_shown = true;
    } else if ((status_shown || full_redraw)) {
        for (unsigned c = 0; (c < TC); (c++))
            SA->text_put(c, row, ' ', (SGX_T_FG(DEF_FG) | SGX_T_BG_TRANS));
        status_shown = false;
    }
}

void term_force_redraw(void) {
    if (scr)
        full_redraw = true;
}

bool term_alt_enter(void) {
    if (((!scr) || alt_active))
        return false;
    const size_t nbytes = (((sizeof(cell_t) * TR) * TC));
    alt_scr = sh_alloc(nbytes);
    alt_la = sh_alloc(TR);
    if (((!alt_scr) || (!alt_la))) {
        sh_free(alt_scr);
        sh_free(alt_la);
        alt_scr = NULL;
        alt_la = NULL;
        return false;
    }
    memcpy(alt_scr, scr, nbytes);
    memcpy(alt_la, line_attr, TR);
    alt_cx = cx;
    alt_cy = cy;
    alt_cur = cur;
    alt_top = top;
    alt_bot = bot;
    alt_wrap = wrap_pending;
    alt_cursor_on = cursor_on;
    alt_active = true;
    view = 0;
    cur = DEF_ATTR;
    top = 0;
    bot = ((TR - 1u));
    cx = 0;
    cy = 0;
    wrap_pending = false;
    const cell_t b = blank_cell();
    for (unsigned i = 0; (i < (TR * TC)); (i++))
        scr[i] = b;
    memset(line_attr, LA_SINGLE, TR);
    full_redraw = true;
    return true;
}

void term_alt_leave(void) {
    if (((!scr) || (!alt_active)))
        return;
    const size_t nbytes = (((sizeof(cell_t) * TR) * TC));
    memcpy(scr, alt_scr, nbytes);
    memcpy(line_attr, alt_la, TR);
    sh_free(alt_scr);
    sh_free(alt_la);
    alt_scr = NULL;
    alt_la = NULL;
    cx = alt_cx;
    cy = alt_cy;
    cur = alt_cur;
    top = alt_top;
    bot = alt_bot;
    wrap_pending = alt_wrap;
    cursor_on = alt_cursor_on;
    alt_active = false;
    view = 0;
    full_redraw = true;
    term_flush();
}

void rbterm_set_cursor_hint(
    int x,
    int y); // src/ruby/rbterm.c: IME を置く位置（子の Python の行もこの端末に出る。2026-11-15）
void term_flush(void) {
    rbterm_set_cursor_hint((int)((cx < TC) ? cx : (TC - 1u)), (int)cy);
    if ((!scr))
        return;
    cell_t *tmp = row_tmp;
    uint8_t covered[TC];
    memset(covered, 0, sizeof covered);
    uint8_t la_above = LA_SINGLE;
    for (unsigned r = 0; (r < TR); (r++)) {
        const cell_t *L;
        uint8_t la;
        if (((view > 0) &&
             ((int)r < view))) { // バックログの行（倍角の行の属性は持たない）
            const unsigned idx = (((bl_count - (unsigned)view) + r));
            bl_decode(idx, tmp);
            L = tmp;
            la = LA_SINGLE;
        } else {
            const unsigned sr = (((view > 0) ? (r - (unsigned)view) : r));
            L = (&scr[(sr * TC)]);
            la = line_attr[sr];
        }
        const bool cur_here = ((((view == 0) && cursor_on) && (r == cy)));
        put_row(r, L, la, la_above, covered, cur_here, cx);
        la_above = la;
    }
    draw_status();
    full_redraw = false;
}
