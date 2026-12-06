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

static void bl_push_row(unsigned row) {
    uint8_t tmp[TC * 9u + 8u];
    unsigned n = 0, end = TC;
    const cell_t *L = (&scr[(row * TC)]);
    while (((((end > 0) && (L[(end - 1u)].cp == ' ')) &&
             ((L[(end - 1u)].a & (~A_COLORS)) == 0)) &&
            (A_BG(L[(end - 1u)].a) == DEF_BG)))
        end--;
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
        uint32_t cp = L[c].cp;
        if ((cp == CONT)) {
            tmp[(n++)] = 0xFE;
            continue;
        }
        if ((cp < 0x80u))
            tmp[(n++)] = (uint8_t)cp;
        else if ((cp < 0x800u)) {
            tmp[(n++)] = (uint8_t)(0xC0u | (cp >> 6));
            tmp[(n++)] = (uint8_t)(0x80u | (cp & 63u));
        } else if ((cp < 0x10000u)) {
            tmp[(n++)] = (uint8_t)(0xE0u | (cp >> 12));
            tmp[(n++)] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
            tmp[(n++)] = (uint8_t)(0x80u | (cp & 63u));
        } else {
            tmp[(n++)] = (uint8_t)(0xF0u | (cp >> 18));
            tmp[(n++)] = (uint8_t)(0x80u | ((cp >> 12) & 63u));
            tmp[(n++)] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
            tmp[(n++)] = (uint8_t)(0x80u | (cp & 63u));
        }
    }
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

static void sgr(void) {
    if ((npar == 0)) {
        par[0] = 0;
        npar = 1;
    }
    for (unsigned i = 0; (i < npar); (i++)) {
        const unsigned v = par[i];
        switch (v) {
        case 0:
            cur = DEF_ATTR;
            break;
        case 1:
            cur |= A_BOLD;
            break;
        case 2:
            cur |= A_FAINT;
            break;
        case 3:
            cur |= A_ITALIC;
            break;
        case 4:
        case 21:
            cur |= A_UNDER;
            break;
        case 5:
        case 6:
            cur |= A_BLINK;
            break;
        case 7:
            cur |= A_REV;
            break;
        case 8:
            cur |= A_INVIS;
            break;
        case 9:
            cur |= A_STRIKE;
            break;
        case 22:
            cur &= (~(A_BOLD | A_FAINT));
            break;
        case 23:
            cur &= (~A_ITALIC);
            break;
        case 24:
            cur &= (~A_UNDER);
            break;
        case 25:
            cur &= (~A_BLINK);
            break;
        case 27:
            cur &= (~A_REV);
            break;
        case 28:
            cur &= (~A_INVIS);
            break;
        case 29:
            cur &= (~A_STRIKE);
            break;
        case 39:
            set_fg(DEF_FG);
            break;
        case 49:
            set_bg(DEF_BG);
            cur |= A_BGT;
            break; // 既定の背景は透過
        case 51:
            cur |= ((((A_OVER | A_UNDER) | A_LEFT) | A_RIGHT));
            break; // 枠
        case 53:
            cur |= A_OVER;
            break;
        case 54:
            cur &= (~(((A_OVER | A_UNDER) | A_LEFT) | A_RIGHT));
            break;
        case 55:
            cur &= (~A_OVER);
            break;
        case 60:
            cur |= A_RIGHT;
            break; // ISO 6429: 右の線
        case 62:
            cur |= A_LEFT;
            break; // 左の線
        case 65:
            cur &= (~(A_LEFT | A_RIGHT));
            break;
        case 66:
            cur |= A_BGT;
            break; // 拡張: 背景を透過
        case 67:
            cur |= A_FGT;
            break; // 拡張: 文字を透過
        case 68:
            cur &= (~(A_FGT | A_BGT));
            break;
        case 38:
        case 48: {
            unsigned c = 0;
            if ((((i + 2u) < npar) && (par[(i + 1u)] == 5u))) {
                c = color256((par[(i + 2u)] & 255u));
                i += 2u;
            } else if ((((i + 4u) < npar) && (par[(i + 1u)] == 2u))) {
                c = nearest_color((par[(i + 2u)] & 255u),
                                  (par[(i + 3u)] & 255u),
                                  (par[(i + 4u)] & 255u));
                i += 4u;
            } else {
                i = npar;
                break;
            }
            if ((v == 38))
                set_fg(c);
            else
                set_bg(c);
            break;
        }
        default:
            if (((v >= 30) && (v <= 37)))
                set_fg(ansi_to_pc98[(v - 30)]);
            else if (((v >= 40) && (v <= 47)))
                set_bg(ansi_to_pc98[(v - 40)]);
            else if (((v >= 90) && (v <= 97)))
                set_fg(((v == 90) ? 7u : (ansi_to_pc98[(v - 90)] + 8u)));
            else if (((v >= 100) && (v <= 107)))
                set_bg(((v == 100) ? 7u : (ansi_to_pc98[(v - 100)] + 8u)));
            break;
        }
    }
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

static void csi_final(char f) {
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
        return;
    }
    if (((csi_int == ' ') && (f == 'e'))) { // SCO: 字の向き
        const unsigned v = ((npar ? par[0] : 0));
        cur = (((cur & (~A_ROT)) | (((v / 2u) & 3u) << A_ROT_SH)));
        return;
    }
    if (((csi_int == ' ') && (f == 'B'))) { // GSM: 字の大きさ（高さ%; 幅%）
        const unsigned h = P(0, 100), w = P(1, 100);
        cur &= (~(A_DH | A_DW));
        if ((h >= 150u))
            cur |= A_DH;
        if ((w >= 150u))
            cur |= A_DW;
        return;
    }
    if (csi_int)
        return; // " p・" q などは受けて捨てる
    switch (f) {
    case '@': {
        unsigned n = P(0, 1);
        cell_t *L = (&scr[(cy * TC)]);
        if ((n > (TC - cx)))
            n = ((TC - cx));
        memmove((&L[(cx + n)]), (&L[cx]), (sizeof(cell_t) * ((TC - cx) - n)));
        for (unsigned k = 0; (k < n); (k++))
            L[(cx + k)] = blank_cell();
        wrap_pending = false;
        break;
    }
    case 'A': {
        unsigned n = P(0, 1);
        unsigned lim = (((cy >= top) ? top : 0));
        cy = (((cy >= (lim + n)) ? (cy - n) : lim));
        wrap_pending = false;
        break;
    }
    case 'B':
    case 'e': {
        unsigned n = P(0, 1);
        unsigned lim = (((cy <= bot) ? bot : (TR - 1u)));
        cy = ((((cy + n) <= lim) ? (cy + n) : lim));
        wrap_pending = false;
        break;
    }
    case 'C':
    case 'a': {
        unsigned n = P(0, 1);
        unsigned m = margin(cy);
        cx = ((((cx + n) < m) ? (cx + n) : (m - 1u)));
        wrap_pending = false;
        break;
    }
    case 'D': {
        unsigned n = P(0, 1);
        cx = (((cx >= n) ? (cx - n) : 0));
        wrap_pending = false;
        break;
    }
    case 'E': {
        unsigned n = P(0, 1);
        cy = ((((cy + n) <= bot) ? (cy + n) : bot));
        cx = 0;
        wrap_pending = false;
        break;
    }
    case 'F': {
        unsigned n = P(0, 1);
        cy = (((cy >= (top + n)) ? (cy - n) : top));
        cx = 0;
        wrap_pending = false;
        break;
    }
    case 'G':
    case '`': {
        unsigned c = ((P(0, 1) - 1u));
        unsigned m = margin(cy);
        cx = (((c < m) ? c : (m - 1u)));
        wrap_pending = false;
        break;
    }
    case 'H':
    case 'f':
        cup(P(0, 1), P(1, 1));
        break;
    case 'I': // 回数は桁数までで十分（巨大な値で長く回っていた。監査・低）
        for (unsigned n = (((P(0, 1) < TC) ? P(0, 1) : TC)); n; (n--)) {
            do
                cx++;
            while (((cx < (TC - 1u)) && (!tabs[cx])));
            if ((cx >= TC))
                cx = ((TC - 1u));
        }
        break;
    case 'Z':
        for (unsigned n = (((P(0, 1) < TC) ? P(0, 1) : TC)); n; (n--)) {
            while ((cx > 0)) {
                cx--;
                if (tabs[cx])
                    break;
            }
        }
        break;
    case 'J': {
        const unsigned v = ((npar ? par[0] : 0));
        if ((v == 0))
            term_erase_below();
        else if ((v == 1)) {
            if (cy)
                clear_rows(0, (cy - 1u));
            erase_cells(cy, 0, (cx + 1u));
        } else if (((v == 2) || (v == 3)))
            clear_rows(0, (TR - 1u));
        break;
    }
    case 'K': {
        const unsigned v = ((npar ? par[0] : 0));
        if ((v == 0))
            erase_cells(cy, cx, TC);
        else if ((v == 1))
            erase_cells(cy, 0, (cx + 1u));
        else
            erase_cells(cy, 0, TC);
        wrap_pending = false;
        break;
    }
    case 'L':
    case 'M': { // IL / DL: 送りの範囲の中で
        if (((cy < top) || (cy > bot)))
            break;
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
                memmove((&line_attr[top]), (&line_attr[(top + 1u)]),
                        (bot - top));
                clear_rows(bot, bot);
            }
            mark_all();
        }
        top = t0;
        cx = 0;
        wrap_pending = false;
        break;
    }
    case 'P': {
        unsigned n = P(0, 1);
        cell_t *L = (&scr[(cy * TC)]);
        if ((n > (TC - cx)))
            n = ((TC - cx));
        fix_wide_at(cy, cx);
        memmove((&L[cx]), (&L[(cx + n)]), (sizeof(cell_t) * ((TC - cx) - n)));
        for (unsigned k = (TC - n); (k < TC); (k++))
            L[k] = blank_cell();
        wrap_pending = false;
        break;
    }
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
    case 'b':
        break; // REP（前の字をくり返す）: 前の字を持たないので何もしない
    case 'c':
        if ((csi_priv == '>'))
            term_reply("\x1b[>1;10;0c");
        else if (((!npar) || (par[0] == 0)))
            term_reply("\x1b[?62;1;2;6;7;8;9c"); // VT220
        break;
    case 'd': {
        unsigned r = ((P(0, 1) - 1u));
        if (origin)
            r += top;
        cy = (((r < TR) ? r : (TR - 1u)));
        wrap_pending = false;
        break;
    }
    case 'g': {
        const unsigned v = ((npar ? par[0] : 0));
        if ((v == 0))
            tabs[cx] = 0;
        else if ((v == 3))
            memset(tabs, 0, sizeof tabs);
        break;
    }
    case 'h':
        set_mode(true);
        break;
    case 'l':
        set_mode(false);
        break;
    case 'm':
        sgr();
        break;
    case 'n': {
        const unsigned v = ((npar ? par[0] : 0));
        if ((v == 5))
            term_reply("\x1b[0n");
        else if ((v == 6)) {
            const unsigned r = (((origin ? (cy - top) : cy) + 1u));
            char rep[48];
            snprintf(rep, sizeof rep,
                     ((csi_priv == '?') ? "\x1b[?%u;%uR" : "\x1b[%u;%uR"), r,
                     (cx + 1u));
            term_reply(rep);
        }
        break;
    }
    case 'r': {
        unsigned t = ((P(0, 1) - 1u)), b = ((P(1, TR) - 1u));
        if ((b >= TR))
            b = ((TR - 1u));
        if ((t < b)) {
            top = t;
            bot = b;
            cup(1, 1);
        }
        break;
    }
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
        break;
    }
}

static void esc_final(char f) {
    if ((esc_int == '#')) {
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
        } else if (((((f == '3') || (f == '4')) || (f == '5')) || (f == '6'))) {
            line_attr[cy] = (uint8_t)((f == '5') ? LA_SINGLE : (f - '0'));
            if ((cx >= margin(cy)))
                cx = ((margin(cy) - 1u));
            mark_all();
        }
        return;
    }
    if (((((esc_int == '(') || (esc_int == ')')) || (esc_int == '*')) ||
         (esc_int == '+'))) {
        gset[((esc_int == '(')
                  ? 0
                  : ((esc_int == ')') ? 1 : ((esc_int == '*') ? 2 : 3)))] = f;
        return;
    }
    switch (f) {
    case '7':
        saved.x = cx;
        saved.y = cy;
        saved.a = cur;
        saved.origin = origin;
        saved.wrap = wrap_pending;
        memcpy(saved.g, gset, 4);
        saved.gl = gl;
        break;
    case '8':
        cx = saved.x;
        cy = saved.y;
        cur = saved.a;
        origin = saved.origin;
        wrap_pending = saved.wrap;
        memcpy(gset, saved.g, 4);
        gl = saved.gl;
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
    case 'N':
        single_shift = 2;
        break;
    case 'O':
        single_shift = 3;
        break;
    case 'n':
        gl = 2;
        break;
    case 'o':
        gl = 3;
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

static void feed(uint32_t c) {
    if (((c == 0x18) || (c == 0x1A))) {
        st = ST_GROUND;
        return;
    } // CAN / SUB
    if ((st == ST_STR)) {
        if (((c == 0x07) || (c == 0x9C)))
            st = ST_GROUND;
        else if ((c == 0x1B))
            st = ST_STR_ESC;
        return;
    }
    if ((st == ST_STR_ESC)) {
        st = (((c == '\\') ? ST_GROUND : ST_STR));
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
    switch (st) {
    case ST_ESC:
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
        return;
    case ST_ESC_INT:
        st = ST_GROUND;
        esc_final((char)c);
        return;
    case ST_CSI:
        if (((c >= '0') && (c <= '9'))) {
            if ((npar == 0))
                npar = 1;
            if ((npar <= 16u))
                par[(npar - 1u)] = (((par[(npar - 1u)] * 10u) + (c - '0')));
            par_have = true;
            return;
        }
        if (((c == ';') || (c == ':'))) {
            if ((npar == 0))
                npar = 1;
            if ((npar < 16u))
                npar++;
            return;
        }
        if (((c >= 0x3Cu) && (c <= 0x3Fu))) {
            csi_priv = (char)c;
            return;
        }
        if (((c >= 0x20u) && (c <= 0x2Fu))) {
            csi_int = (char)c;
            return;
        }
        st = ST_GROUND;
        if (((c >= 0x40u) && (c <= 0x7Eu)))
            csi_final((char)c);
        return;
    default:
        break;
    }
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
static uint32_t to_sgx(uint32_t a, bool cursor) {
    unsigned fg = A_FG(a), bg = A_BG(a);
    if ((a & A_FAINT))
        fg = faint_color(fg);
    uint32_t t = ((SGX_T_FG(fg) | SGX_T_BG(bg)));
    if ((a & A_BOLD))
        t |= SGX_T_BOLD;
    if ((a & A_UNDER))
        t |= SGX_T_UNDER;
    if ((a & A_BLINK))
        t |= SGX_T_BLINK;
    if ((a & A_STRIKE))
        t |= SGX_T_STRIKE;
    if ((a & A_OVER))
        t |= SGX_T_OVER;
    if ((a & A_LEFT))
        t |= SGX_T_LEFT_LINE;
    if ((a & A_RIGHT))
        t |= SGX_T_RIGHT_LINE;
    switch (((a & A_ROT) >> A_ROT_SH)) {
    case 1:
        t |= SGX_T_ROT90;
        break;
    case 2:
        t |= SGX_T_ROT180;
        break;
    case 3:
        t |= SGX_T_ROT270;
        break;
    default:
        break;
    }
    if ((a & A_DH))
        t |= SGX_T_DH;
    if ((a & A_DW))
        t |= SGX_T_DW;
    if (((a & A_INVIS) || (a & A_FGT)))
        t |= SGX_T_FG_TRANS;
    if ((a & A_BGT))
        t |= SGX_T_BG_TRANS;
    bool rev = (((a & A_REV) != 0));
    if (screen_rev)
        rev = (!rev);
    if (cursor)
        rev = (!rev);
    if (rev)
        t |= SGX_T_REVERSE;
    return t;
}

static void put_row(unsigned row, const cell_t *L, uint8_t la, uint8_t la_above,
                    uint8_t *covered, bool cur_here, unsigned cur_col) {
    uint32_t *scp = (&shadow_cp[(row * TC)]), *sa = (&shadow_a[(row * TC)]);
    uint8_t below[TC];
    memset(below, 0, sizeof below);
    if (((la == LA_DH_BOTTOM) &&
         (la_above == LA_DH_TOP))) { // 上の行の倍角が覆っている
        for (unsigned c = 0; (c < TC); (c++)) {
            scp[c] = 0xFFFFFFFFu;
            sa[c] = 0;
        }
        memset(covered, 0, TC);
        return;
    }
    const bool dbl = ((la != LA_SINGLE));
    for (unsigned c = 0; (c < TC); (c++)) {
        unsigned col = ((dbl ? (c * 2u) : c));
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
        const bool is_cur = ((cur_here && (c == cur_col)));
        const uint32_t t = to_sgx(a, is_cur);
        if (covered[col]) {
            scp[col] = 0xFFFFFFFFu;
            continue;
        }
        if ((((scp[col] != cp) || (sa[col] != t)) || full_redraw)) {
            SA->text_put(col, row, ((cp < 0x20u) ? ' ' : cp), t);
            scp[col] = cp;
            sa[col] = t;
        }
        if ((a & A_DH)) { // 下の行を覆う
            unsigned w = ((term_cell_width(cp) * ((a & A_DW) ? 2u : 1u)));
            for (unsigned k = 0; ((k < w) && ((col + k) < TC)); (k++))
                below[(col + k)] = 1;
        }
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
