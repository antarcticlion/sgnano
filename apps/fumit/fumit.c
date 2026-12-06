// Fumit（2026-12-03、α3）。日本語のワープロ。Scrivener の日本版を目指す。
// プロジェクトは A:/Fumit/ のフォルダで、scene は <番号>.md（例 001.md）。
// ビューは 3 つ:
//   - エディット（モード 4・16x16 固定幅）: scene を書く。
//   - レイアウト（モード 2・TrueType・Markdown の簡易レイアウト）: 読み取り専用。
//   - binder（モード 4）: scene の一覧。選んで開く・新しい scene・消す。
// 文書は PSRAM の作業場に写して編集する（いまは文書全体。将来はテンポラリの一部の窓）。
// IME はファームのものを使い、候補は FB に自分で描く（ABI 5.30）。
#include "sgx_api.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define FB SGX_GFX_FB

#include "gj9420.h"

#define DOC_MAX (128u * 1024u)
#define PROJ_DIR "A:/Fumit"
#define SCENE_MAX 64u
#define COLS 40u
#define ROWS 30u
#define TEXT_ROWS 28u
#define CELL 16
#define STATUS_Y 448
#define PDF_W 595u    // A4 の幅（72dpi で 1px = 1pt）
#define PDF_H 842u    // A4 の高さ
#define PDF_STRIP 448u // FB の見える高さ（1 回に写せる行数。A4 は 2 回に分ける）
#define GRAY_BYTES (PDF_W * PDF_H)       // 501,190
#define CMP_CAP (64u * 1024u)            // 圧縮の出力
#define CMP_OFF GRAY_BYTES               // 圧縮の出力はグレーの直後
#define WORK_BYTES (GRAY_BYTES + CMP_CAP)

enum {
    P_BLACK = 0,
    P_WHITE,
    P_GRAY,
    P_DGRAY,
    P_RED,
    P_GREEN,
    P_BLUE,
    P_YELLOW,
    P_CYAN,
    P_MAGENTA,
    P_NAVY,
    P_LGRAY,
    P_ORANGE,
    P_BROWN,
    P_PINK,
    P_TEAL
};

// ビュー
enum { V_EDIT = 0, V_LAYOUT, V_BINDER, V_CHARLIST };

static char *doc;
static uint32_t doc_len;
static uint32_t cursor;
static uint32_t top_line;
static uint32_t hscroll;
static bool dirty;
static int view;
static int layout_w = 640; // レイアウトの幅（画面 640、PDF は A4 の 595 に組み直す）
static uint32_t layout_scroll;
// PDF の頁ごとの描画のために、原稿を一度だけ測って行の位置を覚える（2026-12-04）。
// これが無いと、頁を描くたびに原稿全体を先頭から測り直すことになる。
typedef struct {
    uint32_t off; // 原稿の中の行の頭
    int32_t y;    // レイアウトの y（1 行目が 8）
    int32_t h;    // その行の高さ（行間を含む）
    uint16_t len;
    uint8_t in_code;
} layout_ent_t;
static layout_ent_t *layout_map;
static unsigned layout_nmap, layout_map_cap;
static bool layout_map_rec, layout_map_full;
static char msg[80];
static void plogf(const char *fmt, ...);

// PDF のテキスト（選べる文字）の記録（2026-12-04）。ページごとの字の位置。
typedef struct {
    uint32_t cp;
    int16_t x, y;
    uint16_t size;
    uint16_t page;
    uint8_t font;  // 0=ipa_mj, 1=ipa_gothic, 2=NotoSansMono
    uint8_t style; // S_TEXT..S_CODE
    uint8_t rot;   // 1 = 縦書きで 90 度回した字（x = 字の箱の左、y = 字の上。2026-12-05）
} pdf_ch_t;
#define PDF_CH_MAX 16384u
static pdf_ch_t *pdf_ch;
static unsigned pdf_nch;
static unsigned pdf_ch_cap;
static bool pdf_rec;
static unsigned pdf_page;
static int pdf_base_y; // strip 0 = 0、strip 1 = 448
static int cur_font_id;
static bool pdf_rot; // 次に記録する字は縦書きで回した字（2026-12-05）
static bool vertical;  // F8 で切り替え（縦書き / 横書き）
static unsigned vpage; // 縦書きのレイアウトの画面で見ている頁
static bool vmore;     // 見ている頁の後ろにまだ頁がある
#define PDF_NFONTS 3u
// PDF に埋めるフォント（0=ipa_mj, 1=ipa_gothic, 2=NotoSansMono）。使ったものだけ作る。
typedef struct {
    uint16_t *ug;      // 使う元のグリフ番号（重複なし）
    uint16_t *wid;     // ug と同じ並びの送り幅（1000 単位）
    uint32_t nug;
    uint8_t *subset;   // サブセット TTF
    uint32_t subset_len;
    uint8_t *tounicode; // ToUnicode の CMap
    uint32_t tounicode_len;
    uint32_t upem;
    int32_t asc, desc, xmin, ymin, xmax, ymax;
} pdf_font_t;
static pdf_font_t pdf_fnt[PDF_NFONTS];
static uint8_t pdf_forder[PDF_NFONTS]; // 使ったフォント番号（/F1, /F2.. の順）
static int8_t pdf_fslot[PDF_NFONTS];   // フォント番号 → /F の番号。未使用は -1
static unsigned pdf_nfonts;
static bool pdf_text_ok;
static uint16_t *pdf_gids;       // 組み立て中だけ（pdf_ch と同じ並びの元のグリフ番号）
static uint16_t *pdf_cgids;      // pdf_ch と同じ並びの振り直した番号（0..N-1）
static uint8_t *pdf_cpage[512];  // ページごとの圧縮データ（実サイズ）
static int pdf_npages;
static const char *const pdf_font_name[PDF_NFONTS] = {
    "ipa_mj", "ipa_gothic", "NotoSansMono-Regular.ttf"};
static const char *const pdf_font_pdfname[PDF_NFONTS] = {
    "FumitJP", "FumitGothic", "FumitMono"};


// プロジェクト / scene
static uint32_t scene_nums[SCENE_MAX];
static unsigned scene_count, scene_index, binder_sel;
// binder の題の入力（2026-12-05）: R で始め、Enter で決める・ESC でやめる。題は scene の先頭の `#` の行
static bool title_edit;
static char title_buf[96];
// 一覧の題の控え。binder を開いたとき・scene を足す・消す・題を変えたときに読み直す（ra_open は開くたびに
// SRAM を 16KB 使うので、キーごとに全部の題を読まない）
static char title_cache[SCENE_MAX][96];
static bool titles_valid;

// 文字一覧（F3）
static int return_view;   // 一覧から戻るビュー
static int block_i;       // いまのブロック
static uint32_t list_page, list_sel; // ページ・ブロック内の選んでいる位置

// 前方宣言（文字一覧・PDF から使う）
static void draw_layout(void);
static int layout_render_ex(int y0, bool status, bool keep_font);
static int layout_render(int y0, bool status);
static void enter_edit(void);

// ---- UTF-8 ----
static bool wide_cp(uint32_t cp) {
    return ((cp >= 0x2E80u));
}
static uint32_t utf8_next(uint32_t p) {
    if ((p >= doc_len))
        return doc_len;
    const unsigned char c = (unsigned char)doc[p];
    unsigned n = 1;
    if (((c & 0xE0u) == 0xC0u))
        n = 2;
    else if (((c & 0xF0u) == 0xE0u))
        n = 3;
    else if (((c & 0xF8u) == 0xF0u))
        n = 4;
    if (((p + n) > doc_len))
        n = 1;
    return ((p + n));
}
static uint32_t utf8_prev(uint32_t p) {
    if ((!p))
        return 0;
    p--;
    while (((p > 0u) && ((((unsigned char)doc[p]) & 0xC0u) == 0x80u)))
        p--;
    return p;
}
static uint32_t utf8_get(uint32_t p, uint32_t *cp) {
    if ((p >= doc_len)) {
        *cp = 0;
        return 0;
    }
    const unsigned char c = (unsigned char)doc[p];
    if ((c < 0x80u)) {
        *cp = c;
        return 1;
    }
    unsigned n = 1;
    uint32_t v = 0;
    if (((c & 0xE0u) == 0xC0u)) {
        n = 2;
        v = ((c & 0x1Fu));
    } else if (((c & 0xF0u) == 0xE0u)) {
        n = 3;
        v = ((c & 0x0Fu));
    } else if (((c & 0xF8u) == 0xF0u)) {
        n = 4;
        v = ((c & 0x07u));
    } else {
        *cp = 0xFFFDu;
        return 1;
    }
    if (((p + n) > doc_len)) {
        *cp = 0xFFFDu;
        return 1;
    }
    for (unsigned i = 1; (i < n); (i++))
        v = (((v << 6) | (((unsigned char)doc[(p + i)]) & 0x3Fu)));
    *cp = v;
    return n;
}
static unsigned utf8_put(uint32_t cp, char *out) {
    if ((cp < 0x80u)) {
        out[0] = (char)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if ((cp < 0x10000u)) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

// ---- 行 ----
static uint32_t line_start(uint32_t p) {
    while (((p > 0u) && (doc[(p - 1u)] != '\n')))
        p--;
    return p;
}
static uint32_t line_end(uint32_t p) {
    while (((p < doc_len) && (doc[p] != '\n')))
        p++;
    return p;
}
static uint32_t line_number(uint32_t p) {
    uint32_t n = 0;
    for (uint32_t i = 0; (i < p); (i++))
        if ((doc[i] == '\n'))
            n++;
    return n;
}
static uint32_t col_chars(uint32_t p) {
    uint32_t s = line_start(p), n = 0;
    while ((s < p)) {
        s = utf8_next(s);
        n++;
    }
    return n;
}
static uint32_t pos_at_col(uint32_t s, uint32_t col) {
    while ((((s < doc_len) && (doc[s] != '\n')) && col)) {
        s = utf8_next(s);
        col--;
    }
    return s;
}

// ---- 文書 ----
static void doc_set_sample(void) {
    static const char sample[] =
        "# Fumit\n\n"
        "Fumit は**日本語**のワープロです。\n\n"
        "## はじめに\n\n"
        "- F5 でレイアウト、F6 で binder（scene 一覧）です。\n"
        "- `F2` で保存します。\n"
        "- *斜体*と**太字**と`コード`も出ます。\n"
        "- ルビは {漢字|かんじ} のように書きます。\n\n"
        "> まずは短い scene から書き始めましょう。\n";
    doc_len = (uint32_t)(sizeof sample - 1u);
    memcpy(doc, sample, doc_len);
    doc[doc_len] = 0;
}

// ---- scene（プロジェクト）----
static void scene_path(unsigned n, char *out, unsigned cap) {
    snprintf(out, cap, PROJ_DIR "/%03u.md", n);
}
static void sort_scenes(void) {
    for (unsigned i = 1; (i < scene_count); (i++))
        for (unsigned j = i; ((j > 0u) && (scene_nums[j] < scene_nums[(j - 1u)])); (j--)) {
            const uint32_t t = scene_nums[j];
            scene_nums[j] = scene_nums[(j - 1u)];
            scene_nums[(j - 1u)] = t;
        }
}
static void scene_visit(const sgx_dirent_t *e, void *user) {
    (void)user;
    if (((e->is_dir) || (e->name_len < 4u)))
        return;
    const char *n = e->name;
    if ((strncmp(((n + e->name_len) - 3u), ".md", 3u)))
        return;
    unsigned num = 0;
    bool ok = ((e->name_len > 3u));
    for (unsigned i = 0; ((i + 3u) < e->name_len); (i++)) {
        const char c = n[i];
        if (((c < '0') || (c > '9'))) {
            ok = false;
            break;
        }
        num = (((num * 10u) + (unsigned)(c - '0')));
    }
    if (((ok && (num > 0u)) && (scene_count < SCENE_MAX)))
        scene_nums[(scene_count++)] = num;
}
static unsigned index_of(unsigned n) {
    for (unsigned i = 0; (i < scene_count); (i++))
        if ((scene_nums[i] == n))
            return i;
    return 0;
}
static void scene_load(unsigned idx);
static void scene_new(void) {
    unsigned n = 1;
    for (;;) {
        bool used = false;
        for (unsigned i = 0; (i < scene_count); (i++))
            if ((scene_nums[i] == n)) {
                used = true;
                break;
            }
        if ((!used))
            break;
        n++;
    }
    if ((scene_count >= SCENE_MAX)) {
        snprintf(msg, sizeof msg, "too many scenes");
        return;
    }
    scene_nums[(scene_count++)] = n;
    sort_scenes();
    char path[40];
    scene_path(n, path, sizeof path);
    static const char sample[] = "# 新しい scene\n\n";
    sgx->write_file(path, sample, (uint32_t)(sizeof sample - 1u));
    // 新しい scene を読み込む（2026-12-05）。以前は番号だけ切り替えて文書は前の scene のままで、次の
    // 保存で前の scene の文が新しい scene のファイルに書かれた
    scene_load(index_of(n));
}
static void project_scan(void) {
    scene_count = 0;
    sgx->list(PROJ_DIR, scene_visit, NULL);
    sort_scenes();
    if ((!scene_count)) {
        sgx->mkdir(PROJ_DIR);
        // 最初の scene は見本の Markdown（レイアウトで試せるように）
        scene_nums[(scene_count++)] = 1u;
        char path[40];
        scene_path(1u, path, sizeof path);
        doc_set_sample();
        sgx->write_file(path, doc, doc_len);
        scene_index = 0;
    }
    if ((scene_index >= scene_count))
        scene_index = 0;
}
static void undo_clear(void);
static void scene_load(unsigned idx) {
    if ((idx >= scene_count))
        idx = 0;
    undo_clear(); // 前の scene の UNDO を残さない（位置が今の文書の外を指す。2026-12-04、監査 M11）
    scene_index = idx;
    char path[40];
    scene_path(scene_nums[idx], path, sizeof path);
    uint32_t got = 0;
    if ((sgx->read_file(path, doc, (DOC_MAX - 1u), (&got)) == 0)) {
        doc_len = got;
        if ((doc_len >= DOC_MAX))
            doc_len = ((DOC_MAX - 1u));
        doc[doc_len] = 0;
        if ((!doc_len))
            doc_set_sample();
    } else
        doc_set_sample();
    cursor = 0;
    top_line = 0;
    hscroll = 0;
    dirty = false;
}
static bool scene_save(void) {
    if ((!doc))
        return false;
    char path[40];
    scene_path(scene_nums[scene_index], path, sizeof path);
    const int rc = sgx->write_file(path, doc, doc_len);
    if ((!rc)) {
        dirty = false;
        msg[0] = 0;
        return true;
    }
    snprintf(msg, sizeof msg, "save failed: %s", sgx->strerror(rc));
    return false;
}
static void scene_delete(unsigned idx) {
    if ((scene_count <= 1u))
        return;
    char path[40];
    scene_path(scene_nums[idx], path, sizeof path);
    sgx->remove(path);
    for (unsigned i = idx; ((i + 1u) < scene_count); (i++))
        scene_nums[i] = scene_nums[(i + 1u)];
    scene_count--;
    if ((idx < scene_index)) // 前の scene を消したら、開いている scene の番号も 1 つ前へ（2026-12-05）
        scene_index--;
    if ((scene_index >= scene_count))
        scene_index = ((scene_count - 1u));
    if ((binder_sel >= scene_count))
        binder_sel = ((scene_count - 1u));
}

// ---- UNDO（1 操作 128 バイトまで）----
#define UNDO_N 64u
typedef struct {
    uint32_t pos;
    uint16_t len;
    uint8_t del;
    char data[128];
} undo_t;
static undo_t undo_buf[UNDO_N];
static unsigned undo_n, undo_i;
static void undo_clear(void) {
    undo_n = 0;
    undo_i = 0;
}
static void undo_push(uint32_t pos, const char *s, uint32_t len, bool del) {
    if ((len > sizeof undo_buf[0].data))
        return;
    if ((undo_i < undo_n))
        undo_n = undo_i;
    if ((undo_n >= UNDO_N)) {
        memmove((&undo_buf[0]), (&undo_buf[1]),
                ((UNDO_N - 1u) * sizeof undo_buf[0]));
        undo_n = ((UNDO_N - 1u));
    }
    undo_t *u = (&undo_buf[undo_n]);
    u->pos = pos;
    u->len = (uint16_t)len;
    u->del = (uint8_t)(del ? 1 : 0);
    if ((len))
        memcpy(u->data, s, len);
    undo_n++;
    undo_i = undo_n;
}
static void insert_raw(uint32_t pos, const char *s, uint32_t len) {
    if ((((!len) || ((doc_len + len) >= DOC_MAX)) || (pos > doc_len)))
        return; // 位置が文書の外なら何もしない（監査 M11 の守り）
    memmove(((doc + pos) + len), (doc + pos), (doc_len - pos));
    memcpy((doc + pos), s, len);
    doc_len += len;
    doc[doc_len] = 0;
    dirty = true;
}
static void delete_raw(uint32_t pos, uint32_t len) {
    if (((!len) || ((pos + len) > doc_len)))
        return;
    memmove((doc + pos), ((doc + pos) + len), (doc_len - (pos + len)));
    doc_len -= len;
    doc[doc_len] = 0;
    dirty = true;
}
static void do_insert(uint32_t pos, const char *s, uint32_t len) {
    if (((!len) || ((doc_len + len) >= DOC_MAX))) {
        snprintf(msg, sizeof msg, "document is full");
        return;
    }
    undo_push(pos, s, len, false);
    insert_raw(pos, s, len);
    cursor = ((pos + len));
}
static void do_delete(uint32_t pos, uint32_t len) {
    if (((!len) || ((pos + len) > doc_len)))
        return;
    undo_push(pos, (doc + pos), len, true);
    delete_raw(pos, len);
    cursor = pos;
}
static void undo_apply(const undo_t *u, bool redo) {
    const bool remove = (((u->del != 0u) != redo));
    if ((remove))
        delete_raw(u->pos, u->len);
    else
        insert_raw(u->pos, u->data, u->len);
    cursor = u->pos;
}
static void undo_do(void) {
    if ((!undo_i))
        return;
    undo_i--;
    undo_apply((&undo_buf[undo_i]), false);
}
static void redo_do(void) {
    if ((undo_i >= undo_n))
        return;
    undo_apply((&undo_buf[undo_i]), true);
    undo_i++;
}

// ---- 色 ----
static uint32_t C(unsigned r, unsigned g, unsigned b) {
    return sgx->gfx_rgb(FB, r, g, b);
}
static void palette4(void) {
    // sgnano のネイティブ画素は R が下位（R:0-4, G:5-9, B:10-14）。
    sgx->fb_palette(P_BLACK, 0x0000);
    sgx->fb_palette(P_WHITE, 0x7FFF);
    sgx->fb_palette(P_GRAY, 0x4210);
    sgx->fb_palette(P_DGRAY, 0x2108);
    sgx->fb_palette(P_RED, 0x001F);     // R=31
    sgx->fb_palette(P_GREEN, 0x03E0);   // G=31
    sgx->fb_palette(P_BLUE, 0x7C00);    // B=31
    sgx->fb_palette(P_YELLOW, 0x03FF);  // R+G
    sgx->fb_palette(P_CYAN, 0x7FE0);    // G+B
    sgx->fb_palette(P_MAGENTA, 0x7C1F); // B+R
    sgx->fb_palette(P_NAVY, 0x4000);    // B=16
    sgx->fb_palette(P_LGRAY, 0x6318);
    sgx->fb_palette(P_ORANGE, 0x021F); // R=31,G=16
    sgx->fb_palette(P_BROWN, 0x0110);  // R=16,G=8
    sgx->fb_palette(P_PINK, 0x421F);   // R=31,G=16,B=16
    sgx->fb_palette(P_TEAL, 0x4200);   // G=16,B=16
}

// ---- 描く（エディット）----
static void set_rom(int h, unsigned flags) {
    sgx->gfx_font(FB, SGX_FONT_ROM, h, SGX_FW_NORMAL, flags, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
}
static void draw_status(void) {
    char b[160];
    sgx->gfx_fill_rect(FB, 0, STATUS_Y, 640, 480, C(0, 0, 16));
    set_rom(16, 0);
    sgx->gfx_text_color(FB, C(31, 31, 31), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    const char *vn = (((view == V_LAYOUT)   ? "LAYOUT"
                        : ((view == V_BINDER) ? "BINDER"
                                              : ((view == V_CHARLIST) ? "LIST"
                                                                      : "EDIT"))));
    char vt[16];
    if (((view == V_LAYOUT) && vertical))
        snprintf(vt, sizeof vt, "縦 p%u", (unsigned)(vpage + 1u));
    else
        snprintf(vt, sizeof vt, "%s", (vertical ? "縦" : "横"));
    snprintf(b, sizeof b, "%s %s  %03u  IME:%s  %u,%u  %s  %u B", vn, vt,
             (unsigned)scene_nums[scene_index], sgx->ime_state(),
             (unsigned)(line_number(cursor) + 1u),
             (unsigned)(col_chars(cursor) + 1u), (dirty ? "*" : " "),
             (unsigned)doc_len);
    sgx->gfx_text_out(FB, 8, STATUS_Y, b, (uint32_t)strlen(b));
    if ((msg[0]))
        snprintf(b, sizeof b, "%s", msg);
    else if (((view == V_BINDER) && title_edit))
        snprintf(b, sizeof b, "title: Enter set  Esc cancel  Ctrl+Space IME");
    else if ((view == V_BINDER))
        snprintf(b, sizeof b,
                 "Up/Down select  Enter open  N new  D delete  R title  F6 back");
    else if ((view == V_CHARLIST))
        snprintf(b, sizeof b,
                 "PgUp/PgDn page  F7/F8 block  Enter insert  Esc back");
    else
        snprintf(b, sizeof b,
                 "F2 save F5 layout F6 binder F3 list F7 pdf F8 tate Ctrl+Z undo Esc quit");
    sgx->gfx_text_out(FB, 8, (STATUS_Y + 16), b, (uint32_t)strlen(b));
}
static void draw_cell(uint32_t p, uint32_t cp, uint32_t n, int x, int y,
                      bool cur) {
    if ((cur)) {
        sgx->gfx_fill_rect(FB, x, y, ((x + CELL) - 1), ((y + CELL) - 1), C(0, 0, 31));
        sgx->gfx_text_color(FB, C(31, 31, 31), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    } else {
        sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    }
    const int ox = ((x + (wide_cp(cp) ? 0 : 4)));
    sgx->gfx_text_out(FB, ox, y, (doc + p), n);
}
// 文字列 s（UTF-8）を、編集の升目（1 字 CELL）で x から描き、描いた字数を返す。下の本文と重ならない
// よう升目を塗ってから描く。選んでいる文節（sel）は青地に白い字、ほかは白地に青い字（モード 4 の 16 色で
// 見える色にする。薄い水色は白に丸められて見えなかった）
static int ime_cells(const char *s, int x, int y, bool sel, int xmax) {
    int n = 0;
    while ((*s)) {
        const unsigned char c = (unsigned char)(*s);
        unsigned l = 1;
        uint32_t cp = c;
        if (((c & 0xE0u) == 0xC0u)) {
            l = 2;
            cp = ((c & 0x1Fu));
        } else if (((c & 0xF0u) == 0xE0u)) {
            l = 3;
            cp = ((c & 0x0Fu));
        } else if (((c & 0xF8u) == 0xF0u)) {
            l = 4;
            cp = ((c & 0x07u));
        }
        unsigned k = 1;
        for (; ((k < l) && ((((unsigned char)s[k]) & 0xC0u) == 0x80u)); (k++))
            cp = (((cp << 6) | (((unsigned char)s[k]) & 0x3Fu)));
        if (((x + CELL) > xmax))
            break;
        sgx->gfx_fill_rect(FB, x, y, ((x + CELL) - 1), ((y + CELL) - 1),
                           (sel ? C(0, 0, 31) : C(31, 31, 31)));
        sgx->gfx_text_color(FB, (sel ? C(31, 31, 31) : C(0, 0, 31)),
                            (SGX_TA_LEFT | SGX_TA_TOP), 0);
        sgx->gfx_text_out(FB, (x + (wide_cp(cp) ? 0 : 4)), y, s, k);
        s += k;
        x += CELL;
        n++;
    }
    return n;
}
// 5.35 があるか（文節と、キーが動かしている候補の窓の並び）
static bool ime_has_view(void) {
    return ((sgx->size >= (offsetof(sgx_api_t, ime_view_window) +
                           sizeof(sgx->ime_view_window))));
}
// 候補の窓（モード 4 の FB の下に）。5.35 ではキーと同じ形: ふだんの窓は SGX_IME_SMALL_N 個 +「→→→」、
// 大きな窓は 2 列 x 8 行。5.30 だけのファームでは文全体の候補を 8 個まで
static void draw_ime_window(void) {
    const bool v = ime_has_view();
    const int n = ((v ? sgx->ime_view_count() : sgx->ime_candidate_count()));
    if ((n <= 0))
        return;
    int sel = ((v ? sgx->ime_view_selected() : sgx->ime_selected_candidate()));
    if ((sel < 0))
        sel = 0;
    if ((sel >= n))
        sel = ((n - 1));
    const int win = ((v ? sgx->ime_view_window() : 1));
    const bool big = ((win == 3));
    const int per = ((big ? SGX_IME_BIG_N : (v ? SGX_IME_SMALL_N : 8)));
    const int base = (((sel / per) * per));
    const bool more = ((((!big) && v) && (n > SGX_IME_SMALL_N)));
    const int rows = ((big ? 8 : (per + (more ? 1 : 0))));
    const int bx = 8, bw = 624, bh = (((rows * 17) + 8));
    const int by = (((STATUS_Y - 4) - bh));
    sgx->gfx_fill_rect(FB, bx, by, (bx + bw), (by + bh), C(24, 24, 24));
    sgx->gfx_pen(FB, C(10, 10, 10), 1, SGX_PS_SOLID);
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_rectangle(FB, bx, by, (bx + bw), (by + bh));
    set_rom(16, 0);
    sgx->gfx_clip(FB, (bx + 4), (by + 2), ((bx + bw) - 4), ((by + bh) - 2));
    const int colw = ((big ? (bw / 2) : bw));
    for (int k = 0; ((k < per) && ((base + k) < n)); (k++)) {
        const int i = ((base + k));
        const int cx = ((bx + ((big ? (k / 8) : 0) * colw)));
        const int y = (((by + 4) + ((big ? (k % 8) : k) * 17)));
        const char *s = ((v ? sgx->ime_view_item(i) : sgx->ime_candidate(i)));
        char head[12];
        snprintf(head, sizeof head, "%d ", (k + 1));
        if (((i == sel) && (win != 2))) {
            sgx->gfx_fill_rect(FB, (cx + 2), (y - 1), ((cx + colw) - 2),
                               (y + 16), C(0, 0, 31));
            sgx->gfx_text_color(FB, C(31, 31, 31), (SGX_TA_LEFT | SGX_TA_TOP),
                                0);
        } else
            sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
        // 大きな窓は列ごとに切り抜く（長い候補が右の列へはみ出していた。監査・低）
        if (big)
            sgx->gfx_clip(FB, (cx + 4), (by + 2), ((cx + colw) - 4),
                          ((by + bh) - 2));
        sgx->gfx_text_out(FB, (cx + 6), y, head, (uint32_t)strlen(head));
        if (s)
            sgx->gfx_text_out(FB, (cx + 30), y, s, (uint32_t)strlen(s));
    }
    if (more) { // 「→→→」: 続きがある。選ぶ（↓）と Enter・Space・→ で大きな窓
        const int y = (((by + 4) + (per * 17)));
        if ((win == 2))
            sgx->gfx_fill_rect(FB, (bx + 2), (y - 1), ((bx + bw) - 2),
                               (y + 16), C(0, 0, 31));
        sgx->gfx_text_color(FB, ((win == 2) ? C(31, 31, 0) : C(20, 12, 0)),
                            (SGX_TA_LEFT | SGX_TA_TOP), 0);
        char t[48];
        snprintf(t, sizeof t, "  \xe2\x86\x92\xe2\x86\x92\xe2\x86\x92  %d/%d",
                 (sel + 1), n);
        sgx->gfx_text_out(FB, (bx + 6), y, t, (uint32_t)strlen(t));
    }
    sgx->gfx_clip(FB, 0, 0, 640, 480);
}
static void draw_ime(void) {
    if ((!sgx->ime_composing()))
        return;
    const uint32_t cl = line_number(cursor);
    const uint32_t cc = col_chars(cursor);
    if (((cl >= top_line) && (cl < (top_line + TEXT_ROWS)))) {
        int x = (int)((cc - hscroll) * CELL);
        const int y = (int)((cl - top_line) * CELL);
        set_rom(16, SGX_FF_UNDERLINE);
        sgx->gfx_text_color(FB, C(0, 0, 31), (SGX_TA_LEFT | SGX_TA_TOP), 0);
        // 先に候補の並びを作らせる（変換した直後は先頭の文節を選ぶ）。でないと 1 フレーム目は文節の
        // 色地が無いまま、先頭の文節の候補の窓が出た（2026-12-04、監査 M6）
        if (ime_has_view())
            (void)sgx->ime_view_count();
        const int nb = ((ime_has_view() ? sgx->ime_bunsetsu_count() : 0));
        if ((nb > 0)) { // 変換中: 文節ごとに。選んでいる文節は色地
            const int sb = sgx->ime_bunsetsu_selected();
            for (int b = 0; (b < nb); (b++)) {
                const char *seg = sgx->ime_bunsetsu_text(b);
                if ((!seg))
                    continue;
                x += ((ime_cells(seg, x, y, (b == sb), 640) * CELL));
            }
        } else {
            const char *pre = sgx->ime_preedit();
            if ((pre && pre[0]))
                (void)ime_cells(pre, x, y, false, 640);
        }
    }
    draw_ime_window();
}
static void draw_edit(void) {
    sgx->gfx_reset(FB);
    sgx->gfx_aa(FB, false);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(31, 31, 31));
    const uint32_t cl = line_number(cursor);
    if ((cl < top_line))
        top_line = cl;
    if ((cl >= (top_line + TEXT_ROWS)))
        top_line = (((cl - TEXT_ROWS) + 1u));
    const uint32_t cc = col_chars(cursor);
    if ((cc < hscroll))
        hscroll = cc;
    if ((cc >= (hscroll + COLS)))
        hscroll = (((cc - COLS) + 1u));
    set_rom(16, 0);
    uint32_t ls = 0;
    for (uint32_t i = 0; (i < top_line); (i++)) {
        const uint32_t le = line_end(ls);
        if ((le >= doc_len)) {
            ls = doc_len;
            break;
        }
        ls = ((le + 1u));
    }
    for (uint32_t row = 0; ((row < TEXT_ROWS) && (ls <= doc_len)); (row++)) {
        const uint32_t le = line_end(ls);
        uint32_t p = ls;
        for (uint32_t k = 0; ((k < hscroll) && (p < le)); (k++))
            p = utf8_next(p);
        uint32_t col = 0;
        while (((p < le) && (col < COLS))) {
            uint32_t cp = 0;
            const uint32_t n = utf8_get(p, (&cp));
            if ((!n))
                break;
            const int x = (int)(col * CELL);
            const int y = (int)(row * CELL);
            draw_cell(p, cp, n, x, y, (p == cursor));
            p += n;
            col++;
        }
        if ((((cursor >= ls) && (cursor <= le)) && ((cursor == le) || (p >= le)))) {
            const uint32_t c = col_chars(cursor);
            if ((((cursor == le) && (c >= hscroll)) && (c < (hscroll + COLS)))) {
                const int x = (int)((c - hscroll) * CELL);
                const int y = (int)(row * CELL);
                sgx->gfx_fill_rect(FB, x, y, ((x + CELL) - 1), ((y + CELL) - 1),
                                   C(0, 0, 31));
            }
        }
        if ((le >= doc_len))
            break;
        ls = ((le + 1u));
    }
    draw_status();
    draw_ime();
}

// ---- 描く（binder）----
static void scene_title(unsigned n, char *out, unsigned cap) {
    char path[40];
    scene_path(n, path, sizeof path);
    // 頭だけを読む（2026-12-05）。以前は read_file で 63 バイトまでを読んでいて、それより大きい scene は
    // 読めずに番号だけが出た
    char buf[128];
    int got = -1;
    int err = 0;
    sgx_file_t *f = sgx->ra_open(path, (&err));
    if (f) { // ra_read は成功で 0 を返す（読んだ数ではない）。大きさは ra_size から
        uint32_t n = sgx->ra_size(f);
        if ((n > (sizeof buf - 1u)))
            n = ((sizeof buf - 1u));
        if (((n == 0u) || (sgx->ra_read(f, 0, buf, n) == 0)))
            got = (int)n;
        sgx->ra_close(f);
    }
    if ((got >= 0)) {
        buf[got] = 0;
        // 切った所が字の途中なら、その字の頭まで戻す
        int e = got;
        while (((e > 0) && ((((unsigned char)buf[(e - 1)]) & 0xC0u) == 0x80u)))
            e--;
        if (((e > 0) && ((((unsigned char)buf[(e - 1)]) & 0x80u) != 0u)) && (e < got))
            e--;
        if (((got == (int)(sizeof buf - 1u)) && (!strchr(buf, '\n'))))
            buf[e] = 0;
        char *nl = strchr(buf, '\n');
        if (nl)
            *nl = 0;
        const char *t = buf;
        if (((t[0] == '#') && (t[1] == ' ')))
            t += 2;
        snprintf(out, cap, "%s", t);
    } else
        snprintf(out, cap, "%03u", n);
}
// scene の題を変える（2026-12-05）。先頭の行が `#` で始まればその行を「# 題」に置き換え、無ければ頭に
// 「# 題」の行を足す。いま開いている scene なら文書の上で替える（Ctrl+Z で戻せる）。ほかの scene は
// 一度読み込んで替えて書き、開いていた scene を読み直す
static void scene_set_title(unsigned idx, const char *t) {
    if (((idx >= scene_count) || (!t[0])))
        return;
    scene_save();
    const unsigned orig = scene_index;
    const bool cur = ((idx == orig));
    if ((!cur))
        scene_load(idx);
    char nt[(sizeof title_buf + 4u)];
    const uint32_t le = line_end(0);
    const bool has = (((doc_len > 0u) && (doc[0] == '#')));
    const int n = ((has ? snprintf(nt, sizeof nt, "# %s", t)
                        : snprintf(nt, sizeof nt, "# %s\n", t)));
    const uint32_t old_len = ((has ? le : 0u));
    if (((((doc_len - old_len) + (uint32_t)n) >= DOC_MAX))) {
        snprintf(msg, sizeof msg, "title too long for the scene");
        if ((!cur))
            scene_load(orig);
        return;
    }
    const uint32_t oc = cursor;
    if (old_len)
        do_delete(0, old_len);
    do_insert(0, nt, (uint32_t)n);
    if (cur) // 題の後ろにいたカーソルは、伸び縮みの分だけ動かす。題の中にいたら行の頭へ
        cursor = (((oc >= old_len) ? ((oc - old_len) + (uint32_t)n) : 0u));
    scene_save();
    if ((!cur))
        scene_load(orig);
}
static void draw_binder(void) {
    if ((!titles_valid)) {
        for (unsigned i = 0; (i < scene_count); (i++))
            scene_title(scene_nums[i], title_cache[i], sizeof title_cache[i]);
        titles_valid = true;
    }
    sgx->gfx_reset(FB);
    sgx->gfx_aa(FB, false);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(31, 31, 31));
    set_rom(16, 0);
    sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    sgx->gfx_text_out(FB, 8, 8, "Fumit — scenes", 15);
    for (unsigned i = 0; ((i < scene_count) && (i < 24u)); (i++)) {
        const int y = ((40 + ((int)i * 18)));
        char line[120];
        const char *title = title_cache[i];
        snprintf(line, sizeof line, "%03u  %s", (unsigned)scene_nums[i], title);
        if (((i == binder_sel) && title_edit)) { // 題の入力欄（黄地）。後ろに IME の組み立て中の字
            sgx->gfx_fill_rect(FB, 8, (y - 2), 632, (y + 16), C(31, 31, 0)); // 16 色の黄
            sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
            snprintf(line, sizeof line, "%03u  ", (unsigned)scene_nums[i]);
            sgx->gfx_text_out(FB, 12, y, line, (uint32_t)strlen(line));
            sgx->gfx_text_out(FB, (12 + (5 * 8)), y, title_buf, (uint32_t)strlen(title_buf));
            int32_t tw = 0, th = 0;
            sgx->gfx_text_extent(FB, title_buf, (uint32_t)strlen(title_buf), (&tw), (&th));
            int x = (((12 + (5 * 8)) + (int)tw));
            if (sgx->ime_composing()) {
                set_rom(16, SGX_FF_UNDERLINE);
                if (ime_has_view())
                    (void)sgx->ime_view_count();
                const int nb = ((ime_has_view() ? sgx->ime_bunsetsu_count() : 0));
                if ((nb > 0)) {
                    const int sb = sgx->ime_bunsetsu_selected();
                    for (int b = 0; (b < nb); (b++)) {
                        const char *seg = sgx->ime_bunsetsu_text(b);
                        if (seg)
                            x += ((ime_cells(seg, x, y, (b == sb), 628) * CELL));
                    }
                } else {
                    const char *pre = sgx->ime_preedit();
                    if ((pre && pre[0]))
                        x += ((ime_cells(pre, x, y, false, 628) * CELL));
                }
                set_rom(16, 0);
            }
            if (((x + 8) <= 630)) // カーソルの印
                sgx->gfx_fill_rect(FB, x, (y + 14), (x + 7), (y + 15), C(0, 0, 0));
            continue;
        }
        if ((i == binder_sel)) {
            sgx->gfx_fill_rect(FB, 8, (y - 2), 632, (y + 16), C(0, 0, 31));
            sgx->gfx_text_color(FB, C(31, 31, 31), (SGX_TA_LEFT | SGX_TA_TOP), 0);
        } else
            sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
        sgx->gfx_text_out(FB, 12, y, line, (uint32_t)strlen(line));
    }
    draw_status();
    if (title_edit)
        draw_ime_window();
}

// ---- 描く（文字一覧）----
#define LCOLS 20u
#define LROWS 23u
#define LPER (LCOLS * LROWS)
#define LCELLX 32
#define LCELLY 18
static const struct {
    uint32_t start, end;
    const char *name;
} BLOCKS[] = {
    {0x3000, 0x303F, "記号"},
    {0x3041, 0x309F, "ひらがな"}, // 0x3040 は未割り当て
    {0x30A1, 0x30FF, "カタカナ"}, // 0x30A0 は未割り当て
    {0x4E00, 0x9FFF, "漢字"},
};
#define NBLOCK_BMP 4u
#define NBLOCK 5u // 0..3 = BMP、4 = GJ の PUP 一覧
static const char *block_name(void) {
    return (((block_i < (int)NBLOCK_BMP) ? BLOCKS[block_i].name : "GJ"));
}
static uint32_t block_size(void) {
    if ((block_i == (int)NBLOCK_BMP))
        return ((GJ_COUNT - 1u));
    return ((BLOCKS[block_i].end - BLOCKS[block_i].start));
}
static uint32_t block_cp(uint32_t sel) {
    if ((block_i == (int)NBLOCK_BMP))
        return GJ_PUP[sel];
    return ((BLOCKS[block_i].start + sel));
}
// フォントを読む。USB ストレージが一度だけ失敗することがあるので、
// 失敗したら少し待って 1 回だけやり直す（2026-12-04）。
static bool font_load(const char *font, int h, unsigned weight,
                      unsigned flags) {
    if ((!sgx->gfx_font_file(FB, font, h, weight, flags, 0)))
        return true;
    sgx->sleep_us(20000);
    return (!sgx->gfx_font_file(FB, font, h, weight, flags, 0));
}
static void charlist_font(int h) {
    // 常に ipa_mj。GJ の PUP は Fonts.cfg の fallback（acgjm）が描く
    // （acgjm を主フォントにすると 5.3MB を読み直して遅い）。
    font_load("ipa_mj", h, SGX_FW_NORMAL, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
}
static void charlist_insert(void) {
    const uint32_t cp = block_cp(list_sel);
    char b[4];
    const unsigned n = utf8_put(cp, b);
    do_insert(cursor, b, n);
}
static void draw_charlist(void) {
    sgx->gfx_reset(FB);
    sgx->gfx_aa(FB, true);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(31, 31, 31));
    charlist_font(16);
    sgx->gfx_text_color(FB, C(0, 0, 0), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    char b[120];
    const uint32_t base_off = ((list_page * LPER));
    const uint32_t cp0 = block_cp(base_off);
    if ((block_i == (int)NBLOCK_BMP))
        snprintf(b, sizeof b, "GJ%06u  U+%05X  %u/%u", (unsigned)(base_off + 1u),
                 (unsigned)cp0, (unsigned)(list_page + 1u),
                 (unsigned)((block_size() / LPER) + 1u));
    else
        snprintf(b, sizeof b, "%s  U+%04X  %u/%u", BLOCKS[block_i].name,
                 (unsigned)cp0, (unsigned)(list_page + 1u),
                 (unsigned)((block_size() / LPER) + 1u));
    sgx->gfx_text_out(FB, 8, 2, b, (uint32_t)strlen(b));
    char s[4];
    for (uint32_t r = 0; (r < LROWS); (r++)) {
        for (uint32_t c = 0; (c < LCOLS); (c++)) {
            const uint32_t off = (((r * LCOLS) + c));
            const uint32_t sel = ((base_off + off));
            if ((sel > block_size()))
                break;
            const uint32_t cp = block_cp(sel);
            const int x = (int)(c * LCELLX);
            const int y = (int)(22 + (r * LCELLY));
            const unsigned n = utf8_put(cp, s);
            if ((off == (list_sel % LPER))) {
                sgx->gfx_fill_rect(FB, x, y, ((x + LCELLX) - 1),
                                   ((y + LCELLY) - 1), C(0, 0, 31));
                sgx->gfx_text_color(FB, C(31, 31, 31),
                                    (SGX_TA_LEFT | SGX_TA_TOP), 0);
            } else {
                sgx->gfx_text_color(FB, C(0, 0, 0),
                                    (SGX_TA_LEFT | SGX_TA_TOP), 0);
            }
            sgx->gfx_text_out(FB, (x + 8), (y + 1), s, n);
        }
    }
    draw_status();
}
static void enter_charlist(void) {
    const char *e = sgx->set_mode(2);
    if (e) {
        sgx->term_write(e, (unsigned)strlen(e));
        return;
    }
    view = V_CHARLIST;
    block_i = 0;
    list_page = 0;
    list_sel = 0;
    draw_charlist();
}
static void leave_charlist(void) {
    if ((return_view == V_LAYOUT)) {
        view = V_LAYOUT;
        draw_layout();
    } else
        enter_edit();
}

// ---- 描く（レイアウト）----
// インラインの強調: **太字**、*斜体*、`コード`
enum { S_TEXT = 0, S_BOLD, S_ITALIC, S_CODE, S_RUBY };
typedef struct {
    const char *s;
    uint32_t len;
    int style;
    const char *ruby; // S_RUBY のときのルビ
    uint32_t ruby_len;
} seg_t;
// 「{基底|ルビ}」の位置か
static bool ruby_at(const char *p) {
    if ((p[0] != '{'))
        return false;
    const char *bar = strchr((p + 1), '|');
    if ((!bar))
        return false;
    const char *end = strchr((bar + 1), '}');
    return ((((end) && (bar > (p + 1))) && (end > (bar + 1))));
}
static uint32_t md_utf8(const char *p, uint32_t *cp) {
    const unsigned char c = (unsigned char)(*p);
    if ((c < 0x80u)) {
        *cp = c;
        return 1;
    }
    unsigned n = 1;
    uint32_t v = 0;
    if (((c & 0xE0u) == 0xC0u)) {
        n = 2;
        v = ((c & 0x1Fu));
    } else if (((c & 0xF0u) == 0xE0u)) {
        n = 3;
        v = ((c & 0x0Fu));
    } else if (((c & 0xF8u) == 0xF0u)) {
        n = 4;
        v = ((c & 0x07u));
    } else {
        *cp = 0xFFFDu;
        return 1;
    }
    // 続きのバイトが 10xxxxxx でなければ（NUL・長い行を切った所を含む）1 バイトだけ進む（2026-12-04、監査 H10。
    // 以前は確かめずに n バイト読み進め、行の終わりを越えて読み、呼び手の残りの数が負へ回った）
    for (unsigned i = 1; (i < n); (i++)) {
        const unsigned char b = (unsigned char)p[i];
        if (((b & 0xC0u) != 0x80u)) {
            *cp = 0xFFFDu;
            return 1;
        }
        v = (((v << 6) | (b & 0x3Fu)));
    }
    *cp = v;
    return n;
}
static unsigned md_segments(const char *s, seg_t *out, unsigned max) {
    unsigned n = 0;
    const char *p = s;
    while (((*p) && (n < max))) {
        int style = S_TEXT;
        const char *start;
        if ((ruby_at(p))) {
            p++;
            start = p;
            const char *bar = strchr(start, '|');
            const char *rb = ((bar + 1));
            const char *end = strchr(rb, '}');
            out[n].s = start;
            out[n].len = (uint32_t)(bar - start);
            out[n].style = S_RUBY;
            out[n].ruby = rb;
            out[n].ruby_len = (uint32_t)(end - rb);
            n++;
            p = ((end + 1));
        } else if (((p[0] == '*') && (p[1] == '*'))) {
            p += 2;
            start = p;
            style = S_BOLD;
            while (((*p) && (!((p[0] == '*') && (p[1] == '*')))))
                p++;
            out[n].s = start;
            out[n].len = (uint32_t)(p - start);
            out[n].style = style;
            n++;
            if ((p[0] == '*'))
                p += 2;
        } else if ((p[0] == '*')) {
            p++;
            start = p;
            style = S_ITALIC;
            while (((*p) && ((*p) != '*')))
                p++;
            out[n].s = start;
            out[n].len = (uint32_t)(p - start);
            out[n].style = style;
            n++;
            if ((*p))
                p++;
        } else if ((p[0] == '`')) {
            p++;
            start = p;
            style = S_CODE;
            while (((*p) && ((*p) != '`')))
                p++;
            out[n].s = start;
            out[n].len = (uint32_t)(p - start);
            out[n].style = style;
            n++;
            if ((*p))
                p++;
        } else {
            start = p;
            while (((((*p) && ((*p) != '*')) && ((*p) != '`')) &&
                   (((p[0] != '{')) || (!ruby_at(p)))))
                p++;
            out[n].s = start;
            out[n].len = (uint32_t)(p - start);
            out[n].style = style;
            out[n].ruby = NULL;
            out[n].ruby_len = 0;
            n++;
        }
    }
    return n;
}
static void seg_font(int style, int h, unsigned base_weight,
                     const char *base_font, const char *text, uint32_t len) {
    const char *font = base_font;
    unsigned weight = base_weight, flags = 0;
    if ((style == S_BOLD))
        weight = SGX_FW_BOLD;
    else if ((style == S_ITALIC))
        flags = SGX_FF_ITALIC;
    else if ((style == S_CODE))
        font = "ipa_gothic"; // IPA ゴシック（等幅。ASCII 1024・和文 2048）
    cur_font_id = (((!strcmp(font, "ipa_gothic"))
                       ? 1
                       : ((!strcmp(font, "NotoSansMono-Regular.ttf")) ? 2 : 0)));
    font_load(font, h, weight, flags);
    if ((style == S_CODE))
        sgx->gfx_bk(FB, SGX_BK_OPAQUE, C(26, 26, 26)); // 薄い灰色の帯でコードと分かるように
    else
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
}
// PDF のテキスト層へ 1 字を記録する（見える行だけ）
static void pdf_rec_ch(int x, int y, int size, int font, int style,
                       uint32_t cp) {
    if ((((!pdf_rec) || (!pdf_ch)) || (pdf_nch >= pdf_ch_cap)))
        return;
    // 頁の頭の帯（pdf_base_y == 0）の 1 行目のルビは、頁の上の端をルビの大きさ分だけ越える。0 に寄せて
    // 残す（以前は捨てていた。監査 M12）。ルビだけに限る: ルビが -size 以上なら、その行の頭はこの頁にある。
    // ほかの負の位置の字（前の頁から続く行）は前の頁が記録するので捨てる
    if (((((y < 0) && (pdf_base_y == 0)) && (style == S_RUBY)) &&
         (y >= (-size))))
        y = 0;
    if (((y < 0) || (y >= STATUS_Y)))
        return;
    if ((font >= (int)PDF_NFONTS))
        font = 0;
    pdf_ch[pdf_nch].cp = cp;
    pdf_ch[pdf_nch].x = (int16_t)x;
    pdf_ch[pdf_nch].y = (int16_t)(pdf_base_y + y);
    pdf_ch[pdf_nch].size = (uint16_t)size;
    pdf_ch[pdf_nch].page = (uint16_t)pdf_page;
    pdf_ch[pdf_nch].font = (uint8_t)font;
    pdf_ch[pdf_nch].style = (uint8_t)style;
    pdf_ch[pdf_nch].rot = (uint8_t)(pdf_rot ? 1 : 0);
    pdf_nch++;
}
static void pdf_rec_str(int x, int y, int size, int font, int style,
                        const char *s, uint32_t len) {
    int cx = x;
    uint32_t i = 0;
    while ((i < len)) {
        uint32_t cp = 0;
        const uint32_t cl = md_utf8((s + i), (&cp));
        pdf_rec_ch(cx, y, size, font, style, cp);
        int32_t w = 0, hh = 0;
        sgx->gfx_text_extent(FB, (s + i), cl, (&w), (&hh));
        cx += w;
        i += cl;
    }
}
static int32_t draw_rich(int x, int y, int w, const char *s, int h,
                         unsigned weight, const char *font, uint32_t color) {
    seg_t segs[64];
    const unsigned ns = md_segments(s, segs, 64);
    if ((!ns))
        return 0;
    sgx->gfx_text_color(FB, color, (SGX_TA_LEFT | SGX_TA_TOP), 0);
    int cx = x, cy = y;
    int rh = ((h / 2));
    if ((rh < 8))
        rh = 8;
    const int lh = ((h + 4));
    bool started = false;
    bool line_ruby = false;
    for (unsigned i = 0; (i < ns); (i++)) {
        // 見出しは weight が太字なので、PDF にも太字として記録する
        const int rec_style =
            ((((segs[i].style == S_BOLD) ||
              (((segs[i].style == S_TEXT) || (segs[i].style == S_RUBY)) &&
               (weight == SGX_FW_BOLD)))
                 ? S_BOLD
                 : segs[i].style));
        if ((segs[i].style == S_RUBY)) {
            // 基底の幅を測って、入らなければ折り返す
            seg_font(S_TEXT, h, weight, font, NULL, 0);
            int32_t bw = 0, bh = 0;
            sgx->gfx_text_extent(FB, segs[i].s, segs[i].len, (&bw), (&bh));
            if ((((cx + bw) > (x + w)) && started)) {
                cx = x;
                cy += ((lh + (line_ruby ? rh : 0)));
                line_ruby = false;
                started = false;
            }
            if (pdf_rec)
                pdf_rec_str(cx, cy, h, 0, rec_style, segs[i].s, segs[i].len);
            else
                sgx->gfx_text_out(FB, cx, cy, segs[i].s, segs[i].len);
            // ルビは小さく、基底の上に中央揃え
            seg_font(S_TEXT, rh, weight, font, NULL, 0);
            int32_t rw = 0, rht = 0;
            sgx->gfx_text_extent(FB, segs[i].ruby, segs[i].ruby_len, (&rw),
                                 (&rht));
            if (pdf_rec)
                pdf_rec_str((cx + ((bw - rw) / 2)), (cy - rh), rh, 0,
                            rec_style, segs[i].ruby, segs[i].ruby_len);
            else
                sgx->gfx_text_out(FB, (cx + ((bw - rw) / 2)), (cy - rh),
                                  segs[i].ruby, segs[i].ruby_len);
            cx += bw;
            started = true;
            line_ruby = true;
            continue;
        }
        seg_font(segs[i].style, h, weight, font, segs[i].s, segs[i].len);
        const char *p = segs[i].s;
        uint32_t rem = segs[i].len;
        while (rem) {
            uint32_t cp = 0;
            uint32_t clen = md_utf8(p, (&cp));
            if ((clen > rem))
                clen = rem; // 区切りの途中で切れた字（監査 H10）
            int32_t cw = 0, ch = 0;
            sgx->gfx_text_extent(FB, p, clen, (&cw), (&ch));
            if ((((cx + cw) > (x + w)) && started)) {
                cx = x;
                cy += ((lh + (line_ruby ? rh : 0)));
                line_ruby = false;
                started = false;
            }
            if (((!started) && (cp == ' '))) {
                p += clen;
                rem -= clen;
                continue;
            }
            if (pdf_rec) {
                // インラインコードの薄い灰色の帯（文字を描かないので、ここで敷く）
                if ((segs[i].style == S_CODE))
                    sgx->gfx_fill_rect(FB, cx, cy, (cx + cw), (cy + h),
                                       C(26, 26, 26));
                pdf_rec_ch(cx, cy, h, cur_font_id, rec_style, cp);
            } else {
                sgx->gfx_text_out(FB, cx, cy, p, clen);
            }
            cx += cw;
            started = true;
            p += clen;
            rem -= clen;
        }
    }
    return ((((cy - y) + lh) + (line_ruby ? rh : 0)));
}
static int32_t draw_body(int x, int y, int w, const char *s, int h,
                         unsigned weight, const char *font, uint32_t color) {
    return draw_rich(x, y, w, s, h, weight, font, color);
}
static void layout_begin(bool keep_font) {
    if ((!keep_font))
        sgx->gfx_reset(FB); // フォントも返す（PDF の連続描画では返さない）
    sgx->gfx_aa(FB, true);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(31, 31, 31));
    sgx->gfx_clip(FB, 0, 0, 640, STATUS_Y);
}
// 1 行を y に描く（pdf_rec のときは字を記録するだけ）。次の行の y を返す。
static int layout_draw_line(int y, const char *line, unsigned len,
                            bool in_code) {
    if ((in_code)) {
        if (((y > -20) && (y < STATUS_Y))) {
            sgx->gfx_fill_rect(FB, 24, y, (layout_w - 24), (y + 18),
                               C(26, 26, 26));
            font_load("ipa_gothic", 16, SGX_FW_NORMAL, 0);
            if (pdf_rec) {
                pdf_rec_str(32, y, 16, 1, S_CODE, line, len);
            } else {
                sgx->gfx_text_color(FB, C(0, 0, 0),
                                    (SGX_TA_LEFT | SGX_TA_TOP), 0);
                sgx->gfx_text_out(FB, 32, y, line, len);
            }
        }
        return ((y + 18));
    }
    if ((line[0] == '#')) {
        // 【2026-12-04、監査 M10】見出しの段（# の数）と、本文の頭（空白を飛ばした位置）を分けて数える。
        // 以前は同じ数を使い、「# 題」が 2 段（4px 小さい）になっていた。画面の外の見出しも本文と同じく
        // 測って高さを返す（決め打ちの h + 8 は 1 行でも 4px 足りず、2 行以上の見出しは重なった）
        unsigned hashes = 0;
        while (((hashes < len) && (line[hashes] == '#')))
            hashes++;
        unsigned lv = hashes;
        while (((lv < len) && (line[lv] == ' ')))
            lv++;
        int h = ((32 - ((int)(hashes - 1u) * 4)));
        if ((h < 16))
            h = 16;
        const int32_t used =
            draw_body(32, y, (layout_w - 64), (line + lv), h, SGX_FW_BOLD,
                      "ipa_mj", C(0, 0, 0));
        return (((y + used) + 8));
    }
    if ((((line[0] == '-') || (line[0] == '*')) && (line[1] == ' '))) {
        if (((y > -20) && (y < STATUS_Y))) {
            font_load("ipa_mj", 18, SGX_FW_NORMAL, 0);
            if (pdf_rec) // PDF では文字の層へ（背景の画像に描かない。監査 M12）
                pdf_rec_str(20, y, 18, 0, S_TEXT, "・", 3);
            else {
                sgx->gfx_text_color(FB, C(8, 8, 8),
                                    (SGX_TA_LEFT | SGX_TA_TOP), 0);
                sgx->gfx_text_out(FB, 20, y, "・", 3);
            }
        }
        const int32_t used =
            draw_body(40, y, (layout_w - 80), (line + 2), 18, SGX_FW_NORMAL,
                      "ipa_mj", C(0, 0, 0));
        return (((y + used) + 4));
    }
    if ((line[0] == '>')) {
        const unsigned q = (((line[1] == ' ') ? 2u : 1u));
        if (((y > -20) && (y < STATUS_Y)))
            sgx->gfx_fill_rect(FB, 20, y, 23, (y + 20), C(18, 18, 18));
        const int32_t used =
            draw_body(32, y, (layout_w - 72), (line + q), 18, SGX_FW_NORMAL,
                      "ipa_mj", C(10, 10, 10));
        return (((y + used) + 4));
    }
    const int32_t used = draw_body(32, y, (layout_w - 64), line, 18,
                                   SGX_FW_NORMAL, "ipa_mj", C(0, 0, 0));
    return (((y + used) + 6));
}
static int layout_render(int y0, bool status) {
    return layout_render_ex(y0, status, false);
}
static int layout_render_ex(int y0, bool status, bool keep_font) {
    layout_begin(keep_font);
    int y = y0;
    bool code = false;
    uint32_t p = 0;
    char line[1024];
    while ((p < doc_len)) {
        const uint32_t e = line_end(p);
        uint32_t n = ((e - p));
        if ((n > (sizeof line - 1u)))
            n = ((sizeof line - 1u));
        memcpy(line, (doc + p), n);
        if (((n > 0u) && (line[(n - 1u)] == '\r')))
            n--; // CRLF の \r を落とす（以前は同じ位置に 0 を書き直すだけで落ちていなかった。監査・低）
        line[n] = 0;
        const unsigned len = (unsigned)strlen(line);
        if (((len >= 3u) && (!strncmp(line, "```", 3u)))) {
            code = (!code);
            y += 4;
        } else if ((!len)) {
            y += 8;
        } else {
            layout_ent_t *en = NULL;
            if ((layout_map_rec)) {
                if ((layout_nmap < layout_map_cap)) {
                    en = (&layout_map[layout_nmap]);
                    en->off = p;
                    en->y = y;
                    en->len = (uint16_t)len;
                    en->in_code = (uint8_t)(code ? 1 : 0);
                } else {
                    layout_map_full = true;
                }
            }
            const int y_line = y;
            y = layout_draw_line(y, line, len, code);
            if ((en)) {
                en->h = ((y - y_line));
                layout_nmap++;
            }
        }
        if ((e >= doc_len))
            break;
        p = ((e + 1u));
    }
    sgx->gfx_clip(FB, 0, 0, 640, 480);
    if (status)
        draw_status();
    return y;
}
// 一度測った行の位置を使い、頁の 1 本の帯（448 行）だけを描く。
static void layout_render_map(unsigned page, unsigned strip) {
    layout_begin(true);
    const int32_t top = ((((int32_t)page * (int32_t)PDF_H) +
                         ((strip) ? (int32_t)PDF_STRIP : 0)));
    const int32_t bot = ((((int32_t)page * (int32_t)PDF_H) +
                         ((strip) ? (int32_t)PDF_H : (int32_t)PDF_STRIP)));
    unsigned lo = 0, hi = layout_nmap;
    while ((lo < hi)) {
        const unsigned mid = (((lo + hi) / 2u));
        if (((layout_map[mid].y + layout_map[mid].h) <= top))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    char line[1024];
    for (unsigned i = lo;
         ((i < layout_nmap) && (layout_map[i].y < bot)); (i++)) {
        const layout_ent_t *en = (&layout_map[i]);
        uint32_t n = en->len;
        if ((n > (sizeof line - 1u)))
            n = ((sizeof line - 1u));
        memcpy(line, (doc + en->off), n);
        if (((n > 0u) && (line[(n - 1u)] == '\r')))
            n--;
        line[n] = 0;
        (void)layout_draw_line((int)(en->y - top), line, n,
                               (en->in_code != 0));
    }
    sgx->gfx_clip(FB, 0, 0, 640, 480);
}
// ---- 縦書き（2026-12-05）----
// 頁ごとに組む: 列は上から下へ、列は右から左へ。画面は 640x448 を 1 頁、PDF は A4 縦長を 1 頁。
// 英数字・長音・括弧などは時計回りに 90 度回し、句読点は字の枠の右上へ、小さい仮名は少し右上へ寄せる。
// ルビは字の右に小さく。いまは縦中横（2〜3 桁の数字を横に並べる）は無い
#define VM_TOP 40
#define VM_BOT 40
#define VM_SIDE 36
static struct {
    int W, H;    // 頁の大きさ
    int target;  // 描く頁（-1 = 数えるだけ）
    int yoff;    // 描く帯の上（PDF の 2 本目は 448）
    int page;    // いまの頁
    int xr;      // いまの列の右の端
    int p;       // いまの列の幅（字 + ルビの場所）
    int y;       // 列の中の位置（頁の上から）
    bool started; // いまの列に字がある
    bool stop;   // 描く頁を越えた（組むのをやめる）
} V;
enum { VC_UP = 0, VC_PUNCT, VC_SMALL, VC_ROT };
static int v_class(uint32_t cp) {
    switch (cp) {
    case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E: case 0xFF61: case 0xFF64:
        return VC_PUNCT; // 、。，．｡､
    case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063:
    case 0x3083: case 0x3085: case 0x3087: case 0x308E: case 0x3095: case 0x3096:
    case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9: case 0x30C3:
    case 0x30E3: case 0x30E5: case 0x30E7: case 0x30EE: case 0x30F5: case 0x30F6:
        return VC_SMALL; // ぁぃぅぇぉっゃゅょゎゕゖ ァィゥェォッャュョヮヵヶ
    case 0x30FC: case 0x2015: case 0x2014: case 0x2010: case 0x2026: case 0x2025:
    case 0x301C: case 0xFF5E: case 0xFF0D: case 0xFF1D: case 0xFF1C: case 0xFF1E:
    case 0x2192: case 0x2190: case 0xFF5C: case 0xFF3F: case 0xFF1A: case 0xFF1B:
        return VC_ROT; // ー―—‐…‥〜～－＝＜＞→←｜＿：；
    default:
        break;
    }
    if (((cp >= 0x3008u) && (cp <= 0x3011u))) // 〈〉《》「」『』【】
        return VC_ROT;
    if (((cp >= 0x3014u) && (cp <= 0x301Bu))) // 〔〕〖〗〘〙〚〛
        return VC_ROT;
    if ((((cp == 0xFF08u) || (cp == 0xFF09u)) || (((cp == 0xFF3Bu) || (cp == 0xFF3Du)) ||
                                                  ((cp == 0xFF5Bu) || (cp == 0xFF5Du)))))
        return VC_ROT; // （）［］｛｝
    if (((cp < 0x2E80u) || ((cp >= 0xFF61u) && (cp <= 0xFFDCu))))
        return VC_ROT; // 欧文・半角（半角カナも横のまま回す）
    return VC_UP;
}
// 列の頭や行の頭に来てはいけない字（はみ出して前の列の下に置く）
static bool v_hang(uint32_t cp) {
    return (((v_class(cp) == VC_PUNCT) || ((cp == 0x300Du) || (cp == 0x300Fu))) ||
            (cp == 0xFF09u));
}
static void v_col_begin(int p) {
    V.p = p;
    if (((V.xr - p) < VM_SIDE)) { // 頁の左の端を越える: 次の頁へ
        V.page++;
        V.xr = ((V.W - VM_SIDE));
        if (((V.target >= 0) && (V.page > V.target)))
            V.stop = true;
    }
    V.y = VM_TOP;
    V.started = false;
}
static void v_col_end(void) {
    V.xr -= V.p;
}
// いまのフォントの上と下の大きさ（px）
static void v_metrics(int h, int *asc_px, int *desc_px) {
    sgx_font_metrics_t m;
    *asc_px = (((h * 88) / 100));
    if ((sgx->gfx_font_metrics(FB, (&m)) && ((m.ascent - m.descent) != 0)))
        *asc_px = (int)(((int64_t)m.ascent * h) / (m.ascent - m.descent));
    *desc_px = ((h - *asc_px));
}
// 1 字の送り（縦の長さ）
static int v_adv(const char *s, uint32_t clen, uint32_t cp, int h) {
    if ((v_class(cp) != VC_ROT))
        return h;
    int32_t w = 0, hh = 0;
    sgx->gfx_text_extent(FB, s, clen, (&w), (&hh));
    return (((w > 0) ? (int)w : (h / 2)));
}
// 1 字を字の箱の左 xl・上 y（頁の上から）に描く（pdf_rec のときは記録だけ）
static void v_glyph(int xl, int y, int h, const char *s, uint32_t clen,
                    uint32_t cp, int adv, int style, bool band) {
    if (((V.target < 0) || (V.page != V.target)))
        return;
    const int ys = ((y - V.yoff));
    if (((ys > STATUS_Y) || ((ys + adv) < 0)))
        return;
    if (band) // コードの薄い灰色の帯（回した字は字の背景を塗らないので、ここで敷く）
        sgx->gfx_fill_rect(FB, (xl - 1), ys, (xl + h), (ys + adv), C(26, 26, 26));
    const int cls = v_class(cp);
    if ((cls == VC_ROT)) {
        int asc = 0, desc = 0;
        v_metrics(h, (&asc), (&desc));
        if (pdf_rec) {
            pdf_rot = true;
            pdf_rec_ch(xl, ys, h, cur_font_id, style, cp);
            pdf_rot = false;
            return;
        }
        sgx->gfx_text_rotate(FB, 60); // 時計回りに 90 度（中心は字のベースラインの頭）
        sgx->gfx_text_out(FB, (xl + desc), (ys - asc), s, clen);
        sgx->gfx_text_rotate(FB, 0);
        return;
    }
    int x = xl, yy = ys;
    if ((cls == VC_PUNCT)) {
        x += ((h / 2) + (h / 10));
        yy -= ((h / 2) + (h / 10));
    } else if ((cls == VC_SMALL)) {
        x += ((h / 8));
        yy -= ((h / 8));
    }
    if (pdf_rec)
        pdf_rec_ch(x, yy, h, cur_font_id, style, cp);
    else
        sgx->gfx_text_out(FB, x, yy, s, clen);
}
// 縦中横にする字（半角の英数字と ! ?）
static bool v_tcy_ch(char c) {
    return ((((c >= '0') && (c <= '9')) || (((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z')))) ||
            ((c == '!') || (c == '?')));
}
static bool v_digit(char c) {
    return (((c >= '0') && (c <= '9')));
}
// 縦中横にする長さ（0 = しない）。半角の英数字がちょうど 2 字、半角の数字がちょうど 3 字か 1 字で、
// 後ろが半角の英数字でないとき（前は呼び手が見る）
static unsigned v_tcy_len(const char *q, uint32_t rem) {
    if ((((rem >= 3u) && ((v_digit(q[0]) && v_digit(q[1])) && v_digit(q[2]))) &&
         ((rem == 3u) || (!v_tcy_ch(q[3])))))
        return 3u;
    if ((((rem >= 2u) && (v_tcy_ch(q[0]) && v_tcy_ch(q[1]))) &&
         ((rem == 2u) || (!v_tcy_ch(q[2])))))
        return 2u;
    if (((rem >= 1u) && v_digit(q[0])) && ((rem == 1u) || (!v_tcy_ch(q[1]))))
        return 1u; // 1 字だけの数字も立てる
    return 0u;
}
// 縦中横（2026-12-05）: n 字を横に並べて 1 字分の高さに置く。幅が字の大きさを越えるとき（3 桁）は
// 字を小さくして収め、縦も真ん中に
static void v_tcy(int xl, int y, int h, const char *q, unsigned n, int st,
                  int style, unsigned weight, const char *font) {
    if (((V.target < 0) || (V.page != V.target)))
        return;
    const int ys = ((y - V.yoff));
    if (((ys > STATUS_Y) || ((ys + h) < 0)))
        return;
    int32_t w = 0, hh = 0;
    sgx->gfx_text_extent(FB, q, n, (&w), (&hh));
    int hs = h;
    if (((int)w > (h + (h / 16)))) { // 入らない: 小さい字で組み直す
        hs = (int)(((int32_t)h * h) / w);
        if ((hs < ((h * 2) / 3))) // 小さくしすぎない（はみ出しは字の間に入る）
            hs = (((h * 2) / 3));
        seg_font(st, hs, weight, font, NULL, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        sgx->gfx_text_extent(FB, q, n, (&w), (&hh));
    }
    int x = ((xl + ((h - (int)w) / 2)));
    const int y0 = ((ys + ((h - hs) / 2)));
    if (pdf_rec) {
        for (unsigned i = 0; (i < n); (i++)) {
            int32_t cw = 0;
            sgx->gfx_text_extent(FB, (q + i), 1, (&cw), (&hh));
            pdf_rec_ch(x, y0, hs, cur_font_id, style, (uint32_t)(unsigned char)q[i]);
            x += (int)cw;
        }
    } else {
        sgx->gfx_text_out(FB, x, y0, q, n);
    }
    if ((hs != h)) { // 元の大きさへ戻す
        seg_font(st, h, weight, font, NULL, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    }
}
// 段落を 1 つ組む。indent は折り返した列の頭を下げる量
static void v_para(const char *s, int h, unsigned weight, const char *font,
                   uint32_t color, int p, int indent, int fixed_style) {
    seg_t segs[64];
    unsigned ns = 0;
    if ((fixed_style == S_CODE)) {
        segs[0].s = s;
        segs[0].len = (uint32_t)strlen(s);
        segs[0].style = S_CODE;
        segs[0].ruby = NULL;
        segs[0].ruby_len = 0;
        ns = 1;
    } else
        ns = md_segments(s, segs, 64);
    sgx->gfx_text_color(FB, color, (SGX_TA_LEFT | SGX_TA_TOP), 0);
    const int bottom = ((V.H - VM_BOT));
    int rh = ((h / 2));
    if ((rh < 8))
        rh = 8;
    for (unsigned i = 0; ((i < ns) && (!V.stop)); (i++)) {
        const int st = segs[i].style;
        const int rec_style = (((st == S_BOLD) ||
                                (((st == S_TEXT) || (st == S_RUBY)) && (weight == SGX_FW_BOLD)))
                                   ? S_BOLD
                                   : st);
        if (((st == S_CODE) && (fixed_style == S_CODE))) {
            font_load("ipa_gothic", h, SGX_FW_NORMAL, 0);
            cur_font_id = 1;
        } else {
            seg_font(((st == S_RUBY) ? S_TEXT : st), h, weight, font, NULL, 0);
        }
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0); // コードの帯は v_glyph が敷く
        const char *q = segs[i].s;
        uint32_t rem = segs[i].len;
        if ((st == S_RUBY)) { // 基底の長さを測り、入らなければ次の列へ
            int blen = 0;
            for (uint32_t k = 0; (k < rem);) {
                uint32_t cp = 0;
                uint32_t cl = md_utf8((q + k), (&cp));
                if ((cl > (rem - k)))
                    cl = ((rem - k));
                blen += v_adv((q + k), cl, cp, h);
                k += cl;
            }
            if ((((V.y + blen) > bottom) && V.started)) {
                v_col_end();
                v_col_begin(p);
                V.y += indent;
                if (V.stop)
                    break;
            }
            const int y0 = V.y, xl = ((V.xr - V.p));
            while (rem) {
                uint32_t cp = 0;
                uint32_t cl = md_utf8(q, (&cp));
                if ((cl > rem))
                    cl = rem;
                const int a = v_adv(q, cl, cp, h);
                v_glyph(xl, V.y, h, q, cl, cp, a, rec_style, false);
                V.y += a;
                q += cl;
                rem -= cl;
            }
            V.started = true;
            // ルビ: 字の右に小さく、基底の長さの真ん中に
            seg_font(S_TEXT, rh, weight, font, NULL, 0);
            int rlen = 0;
            const char *r = segs[i].ruby;
            uint32_t rr = segs[i].ruby_len;
            for (uint32_t k = 0; (k < rr);) {
                uint32_t cp = 0;
                uint32_t cl = md_utf8((r + k), (&cp));
                if ((cl > (rr - k)))
                    cl = ((rr - k));
                rlen += v_adv((r + k), cl, cp, rh);
                k += cl;
            }
            int ry = ((y0 + ((blen - rlen) / 2)));
            while (rr) {
                uint32_t cp = 0;
                uint32_t cl = md_utf8(r, (&cp));
                if ((cl > rr))
                    cl = rr;
                const int a = v_adv(r, cl, cp, rh);
                v_glyph(((xl + h) + 1), ry, rh, r, cl, cp, a, rec_style, false);
                ry += a;
                r += cl;
                rr -= cl;
            }
            continue;
        }
        bool prev_alnum = false; // 1 つ前が半角の英数字（長い英数字の途中は縦中横にしない）
        while ((rem && (!V.stop))) {
            const unsigned tn = ((((st != S_CODE) && (!prev_alnum)) ? v_tcy_len(q, rem) : 0u));
            if (tn) {
                if ((((V.y + h) > bottom) && V.started)) {
                    v_col_end();
                    v_col_begin(p);
                    V.y += indent;
                    if (V.stop)
                        break;
                }
                v_tcy((V.xr - V.p), V.y, h, q, tn, st, rec_style, weight, font);
                V.y += h;
                V.started = true;
                q += tn;
                rem -= tn;
                prev_alnum = true;
                continue;
            }
            prev_alnum = v_tcy_ch(q[0]);
            uint32_t cp = 0;
            uint32_t cl = md_utf8(q, (&cp));
            if ((cl > rem))
                cl = rem;
            const int a = v_adv(q, cl, cp, h);
            if (((((V.y + a) > bottom) && V.started) &&
                 (!(v_hang(cp) && ((V.y + a) <= (bottom + h)))))) {
                v_col_end();
                v_col_begin(p);
                V.y += indent;
                if (V.stop)
                    break;
            }
            if (((!V.started) && (cp == ' ')) && (st != S_CODE)) {
                q += cl;
                rem -= cl;
                continue;
            }
            v_glyph((V.xr - V.p), V.y, h, q, cl, cp, a, rec_style, (st == S_CODE));
            V.y += a;
            V.started = true;
            q += cl;
            rem -= cl;
        }
    }
}
// 1 行（段落）を組む
static void v_line(const char *line, unsigned len, bool in_code) {
    if (in_code) {
        v_col_begin(24);
        if ((!V.stop))
            v_para(line, 16, SGX_FW_NORMAL, "ipa_gothic", C(0, 0, 0), 24, 0, S_CODE);
        v_col_end();
        return;
    }
    if ((line[0] == '#')) {
        unsigned hashes = 0;
        while (((hashes < len) && (line[hashes] == '#')))
            hashes++;
        unsigned lv = hashes;
        while (((lv < len) && (line[lv] == ' ')))
            lv++;
        int h = ((32 - ((int)(hashes - 1u) * 4)));
        if ((h < 16))
            h = 16;
        const int p = ((h + (h / 2)) + 4);
        v_col_begin(p);
        if ((!V.stop))
            v_para((line + lv), h, SGX_FW_BOLD, "ipa_mj", C(0, 0, 0), p, 0, S_TEXT);
        v_col_end();
        return;
    }
    const int h = 18, p = 30;
    if ((((line[0] == '-') || (line[0] == '*')) && (line[1] == ' '))) {
        v_col_begin(p);
        if ((!V.stop)) {
            font_load("ipa_mj", h, SGX_FW_NORMAL, 0);
            cur_font_id = 0;
            sgx->gfx_text_color(FB, C(8, 8, 8), (SGX_TA_LEFT | SGX_TA_TOP), 0);
            v_glyph((V.xr - V.p), V.y, h, "・", 3, 0x30FBu, h, S_TEXT, false);
            V.y += h;
            v_para((line + 2), h, SGX_FW_NORMAL, "ipa_mj", C(0, 0, 0), p, h, S_TEXT);
        }
        v_col_end();
        return;
    }
    if ((line[0] == '>')) {
        const unsigned q = (((line[1] == ' ') ? 2u : 1u));
        v_col_begin(p);
        V.y += ((h * 2));
        if ((!V.stop))
            v_para((line + q), h, SGX_FW_NORMAL, "ipa_mj", C(10, 10, 10), p, (h * 2), S_TEXT);
        v_col_end();
        return;
    }
    v_col_begin(p);
    if ((!V.stop))
        v_para(line, h, SGX_FW_NORMAL, "ipa_mj", C(0, 0, 0), p, 0, S_TEXT);
    v_col_end();
}
// 縦書きで組む。target の頁だけを描く（-1 なら描かずに数える）。頁の数を返す
static int vlayout_render(int target, int yoff, bool begin, bool keep_font) {
    V.W = (int)layout_w;
    V.H = (((layout_w == 640) ? (int)STATUS_Y : (int)PDF_H));
    V.target = target;
    V.yoff = yoff;
    V.page = 0;
    V.xr = ((V.W - VM_SIDE));
    V.p = 30;
    V.y = VM_TOP;
    V.started = false;
    V.stop = false;
    if (begin)
        layout_begin(keep_font);
    bool code = false;
    uint32_t pos = 0;
    char line[1024];
    while (((pos < doc_len) && (!V.stop))) {
        const uint32_t e = line_end(pos);
        uint32_t n = ((e - pos));
        if ((n > (sizeof line - 1u)))
            n = ((sizeof line - 1u));
        memcpy(line, (doc + pos), n);
        if (((n > 0u) && (line[(n - 1u)] == '\r')))
            n--;
        line[n] = 0;
        const unsigned len = (unsigned)strlen(line);
        if (((len >= 3u) && (!strncmp(line, "```", 3u))))
            code = (!code);
        else if ((!len))
            V.xr -= 14; // 空の行は半分の列ぶん空ける
        else
            v_line(line, len, code);
        if ((e >= doc_len))
            break;
        pos = ((e + 1u));
    }
    if (begin)
        sgx->gfx_clip(FB, 0, 0, 640, 480);
    vmore = V.stop;
    return ((V.page + 1));
}
static void draw_layout(void) {
    if (vertical) {
        vlayout_render((int)vpage, 0, true, false);
        draw_status();
        return;
    }
    layout_render((8 - (int)layout_scroll), true);
}

// ---- キー ----
static void move_up(void) {
    const uint32_t ls = line_start(cursor);
    if ((!ls))
        return;
    const uint32_t col = col_chars(cursor);
    cursor = pos_at_col(line_start((ls - 1u)), col);
}
static void move_down(void) {
    const uint32_t le = line_end(cursor);
    if ((le >= doc_len))
        return;
    const uint32_t col = col_chars(cursor);
    cursor = pos_at_col((le + 1u), col);
}
static void move_lines(int n) {
    if ((n < 0))
        for (int i = 0; ((i < (-n)) && (cursor)); (i++))
            move_up();
    else
        for (int i = 0; ((i < n) && (cursor < doc_len)); (i++))
            move_down();
}
static void edit_key(int k) {
    char b[8];
    if ((k == SGX_KEY_LEFT)) {
        cursor = utf8_prev(cursor);
    } else if ((k == SGX_KEY_RIGHT)) {
        cursor = utf8_next(cursor);
    } else if ((k == SGX_KEY_UP)) {
        move_up();
    } else if ((k == SGX_KEY_DOWN)) {
        move_down();
    } else if ((k == SGX_KEY_HOME)) {
        cursor = line_start(cursor);
    } else if ((k == SGX_KEY_END)) {
        cursor = line_end(cursor);
    } else if ((k == SGX_KEY_PGUP)) {
        move_lines((-((int)TEXT_ROWS)));
    } else if ((k == SGX_KEY_PGDN)) {
        move_lines((int)TEXT_ROWS);
    } else if ((k == SGX_KEY_ENTER)) {
        do_insert(cursor, "\n", 1);
    } else if ((k == SGX_KEY_BS)) {
        const uint32_t p = utf8_prev(cursor);
        if ((p < cursor))
            do_delete(p, (cursor - p));
    } else if ((k == SGX_KEY_DEL)) {
        if ((cursor < doc_len)) {
            const uint32_t n = ((utf8_next(cursor) - cursor));
            do_delete(cursor, n);
        }
    } else if ((k == SGX_KEY_TAB)) {
        do_insert(cursor, "  ", 2);
    } else if (((k >= 0x20) && (k < 0x7F))) {
        b[0] = (char)k;
        do_insert(cursor, b, 1);
    }
}

static void enter_edit(void) {
    const char *e = sgx->set_mode(4);
    if (e) {
        sgx->term_write(e, (unsigned)strlen(e));
        return;
    }
    palette4();
    view = V_EDIT;
    draw_edit();
}
static void enter_layout(void) {
    const char *e = sgx->set_mode(2);
    if (e) {
        sgx->term_write(e, (unsigned)strlen(e));
        return;
    }
    view = V_LAYOUT;
    layout_scroll = 0;
    vpage = 0;
    draw_layout();
}

// ---- PDF 書き出し（F7）----
// レイアウトを 640x448 のページに分け、グレースケール画像を FlateDecode で
// 圧縮して PDF に埋める。PSRAM の空きが少ないので、create_file + ra_write で
// 512 バイトずつ流す。圧縮は「大きさを測る → 書き出す」の 2 パス。

static uint8_t *pdf_work;

// 書式を snprintf して長さを返す（大きさ計算と書き込みで同じ書式を使う）
static unsigned flen(char *b, unsigned cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(b, cap, fmt, ap);
    va_end(ap);
    return (unsigned)(((r < 0) ? 0 : r));
}
// FB の上から rows 行をグレーにして、ページの dst_row 行目から書く。
// FB の幅は 640 で、A4 の幅 595 の左だけを読む。
static void fb_to_gray(unsigned dst_row, unsigned rows) {
    const int wp = sgx->write_page();
    const uint8_t *base = sgx->fb_page(wp);
    uint8_t *dst = ((pdf_work + ((size_t)dst_row * PDF_W)));
    if ((!base)) {
        memset(dst, 0, ((size_t)rows * PDF_W));
        return;
    }
    for (uint32_t y = 0; (y < rows); (y++)) {
        const uint16_t *row = ((const uint16_t *)(const void *)(
            base + ((size_t)y * (640u * 2u))));
        uint8_t *o = ((dst + ((size_t)y * PDF_W)));
        for (uint32_t x = 0; (x < PDF_W); (x++)) {
            const uint16_t v = row[x];
            const uint32_t r = (((v & 31u) << 3)), g = ((((v >> 5) & 31u) << 3)),
                           b = ((((v >> 10) & 31u) << 3));
            o[x] = (uint8_t)((((r * 30u) + (g * 59u)) + (b * 11u)) / 100u);
        }
    }
}
// ページ page を A4 の大きさ（595x842）に描き、グレーを圧縮して長さを返す。
// 圧縮できなければ生（comp=false）。A4 は FB の 448 行に収まらないので 2 回に分ける。
// ページを描いてグレーにする（A4 は FB の 448 行に収まらないので 2 回に分ける）
static void page_render(unsigned page) {
    pdf_page = page;
    if (vertical) { // 縦書き: 頁を組み直して、その頁の字だけを記録する（帯 2 本）
        pdf_rec = true;
        pdf_base_y = 0;
        vlayout_render((int)page, 0, true, true);
        pdf_rec = false;
        fb_to_gray(0, PDF_STRIP);
        pdf_rec = true;
        pdf_base_y = (int)PDF_STRIP;
        vlayout_render((int)page, (int)PDF_STRIP, true, true);
        pdf_rec = false;
        fb_to_gray(PDF_STRIP, (unsigned)(PDF_H - PDF_STRIP));
        return;
    }
    pdf_rec = true;
    pdf_base_y = 0;
    if (((layout_map) && (layout_nmap)))
        layout_render_map(page, 0);
    else
        layout_render_ex((8 - (int)(page * PDF_H)), false, true);
    pdf_rec = false;
    fb_to_gray(0, PDF_STRIP);
    if ((PDF_H > PDF_STRIP)) {
        pdf_rec = true;
        pdf_base_y = (int)PDF_STRIP;
        if (((layout_map) && (layout_nmap)))
            layout_render_map(page, 1);
        else
            layout_render_ex(((8 - (int)(page * PDF_H)) - (int)PDF_STRIP),
                             false, true);
        pdf_rec = false;
        fb_to_gray(PDF_STRIP, (unsigned)(PDF_H - PDF_STRIP));
    }
}
// ページを描いて dst へ圧縮する。成功なら 0（失敗は負の値）。
static int page_compress_into(unsigned page, uint8_t *dst, uint32_t *clen) {
    page_render(page);
    return sgx->arc_mem(SGX_ARC_COMPRESS, SGX_ARC_ZLIB, 6, pdf_work, GRAY_BYTES,
                        dst, CMP_CAP, clen);
}
// 画像オブジェクトの辞書の頭。/Filter は圧縮したときだけ。
static unsigned img_head(char *b, unsigned cap, unsigned n, uint32_t clen,
                         bool comp) {
    if (comp)
        return flen(b, cap,
                    "%u 0 obj\n<< /Type /XObject /Subtype /Image /Width %u "
                    "/Height %u /ColorSpace /DeviceGray /BitsPerComponent 8 "
                    "/Filter /FlateDecode /Length %u >>\nstream\n",
                    n, PDF_W, PDF_H, clen);
    return flen(b, cap,
                "%u 0 obj\n<< /Type /XObject /Subtype /Image /Width %u "
                "/Height %u /ColorSpace /DeviceGray /BitsPerComponent 8 "
                "/Length %u >>\nstream\n",
                n, PDF_W, PDF_H, clen);
}
// 画像をページいっぱいに置く内容ストリーム（A4 の大きさ）
static unsigned content_stream(char *b, unsigned cap) {
    return flen(b, cap, "q %u 0 0 %u 0 0 cm /Im0 Do Q\n", PDF_W, PDF_H);
}
static uint32_t pdf_text_len(unsigned page, unsigned nch);
static unsigned pdf_font_dict(char *b, unsigned cap, unsigned fo);
static uint32_t pdf_fonts_size(unsigned fo);
static uint32_t pdf_total_size(int npages, const uint32_t *clen, unsigned nch) {
    char b[512];
    uint32_t t = 0;
    t += flen(b, sizeof b, "%%PDF-1.4\n");
    t += flen(b, sizeof b, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    t += flen(b, sizeof b, "2 0 obj\n<< /Type /Pages /Kids [");
    for (int i = 0; (i < npages); (i++))
        t += flen(b, sizeof b, "%u 0 R ", (unsigned)(3u + (3u * i)));
    t += flen(b, sizeof b, "] /Count %d >>\nendobj\n", npages);
    char cs[64];
    const unsigned csl = content_stream(cs, sizeof cs);
    const unsigned fo = (unsigned)(3 + (3 * npages));
    char res[256];
    pdf_font_dict(res, sizeof res, fo);
    for (int i = 0; (i < npages); (i++)) {
        const uint32_t tlen = pdf_text_len((unsigned)i, nch);
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %u "
                  "%u] /Resources << /XObject << /Im0 %u 0 R >>%s >> "
                  "/Contents %u 0 R >>\nendobj\n",
                  (unsigned)(3u + (3u * i)), PDF_W, PDF_H,
                  (unsigned)(4u + (3u * i)), res,
                  (unsigned)(5u + (3u * i)));
        t += img_head(b, sizeof b, (unsigned)(4u + (3u * i)), clen[i], true);
        t += clen[i];
        t += flen(b, sizeof b, "\nendstream\nendobj\n");
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Length %u >>\nstream\n%sendstream\nendobj\n",
                  (unsigned)(5u + (3u * i)), (csl + tlen), cs);
        t += tlen; // テキスト層（cs の後ろに続く）
    }
    t += pdf_fonts_size(fo);
    const unsigned nobj = (unsigned)((2 + (3 * npages)) + (5 * pdf_nfonts));
    t += flen(b, sizeof b, "xref\n0 %u\n", (nobj + 1u));
    t += flen(b, sizeof b, "0000000000 65535 f \n");
    for (unsigned n = 1; (n <= nobj); (n++))
        t += flen(b, sizeof b, "%010u 00000 n \n", 0u);
    t += flen(b, sizeof b,
              "trailer\n<< /Size %u /Root 1 0 R >>\nstartxref\n%010u\n%%%%EOF\n",
              (nobj + 1u), 0u);
    return t;
}
// 512 バイト単位で書く
typedef struct {
    sgx_file_t *f;
    uint32_t off;
    uint8_t buf[512];
    unsigned fill;
    bool err; // 書き込みに失敗した（監査・低: 以前は見ていなかった）
} fw_t;
static void fw_put(fw_t *w, const void *d, uint32_t n) {
    const uint8_t *p = (const uint8_t *)d;
    while (n) {
        const uint32_t take = ((((512u - w->fill) < n) ? (512u - w->fill) : n));
        memcpy((w->buf + w->fill), p, take);
        w->fill += take;
        p += take;
        n -= take;
        if ((w->fill == 512u)) {
            if ((sgx->ra_write(w->f, w->off, w->buf, 512u) < 0))
                w->err = true;
            w->off += 512u;
            w->fill = 0;
        }
    }
}
static void fw_puts(fw_t *w, const char *s) {
    fw_put(w, s, (uint32_t)strlen(s));
}
static void fw_putf(fw_t *w, const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fw_put(w, b, (uint32_t)((r < 0) ? 0 : r));
}
static void fw_finish(fw_t *w) {
    if (w->fill)
        if ((sgx->ra_write(w->f, w->off, w->buf, w->fill) < 0))
            w->err = true;
}
static void pdf_path(char *out, unsigned cap) {
    snprintf(out, cap, PROJ_DIR "/%03u.pdf", (unsigned)scene_nums[scene_index]);
}

static int pdf_baseline_y(const pdf_ch_t *c) {
    unsigned f = c->font;
    if ((f >= PDF_NFONTS))
        f = 0;
    const pdf_font_t *ft = (&pdf_fnt[f]);
    const int32_t cell = ((ft->asc - ft->desc));
    const int32_t asc_px = ((int32_t)(((int64_t)ft->asc * (int32_t)c->size) /
                                      ((cell != 0) ? cell : 1)));
    return (int)((int32_t)PDF_H - ((int32_t)c->y + asc_px));
}
static unsigned pdf_char_text(char *b, unsigned cap, const pdf_ch_t *c,
                              uint32_t gid) {
    unsigned f = c->font;
    if ((f >= PDF_NFONTS))
        f = 0;
    const unsigned fn = (((pdf_fslot[f] >= 0) ? ((unsigned)pdf_fslot[f] + 1u) : 1u));
    const int base = pdf_baseline_y(c);
    const bool bold = ((c->style == S_BOLD));
    const bool italic = ((c->style == S_ITALIC));
    int sw = ((((int)c->size) / 24));
    if ((sw < 1))
        sw = 1; // 18px でも太く見えるように
    if (c->rot) { // 縦書きで回した字: 字の x 軸を下へ、上を右へ（時計回りに 90 度）。原点はベースラインの頭
        const pdf_font_t *ft = (&pdf_fnt[f]);
        const int32_t cell = ((ft->asc - ft->desc));
        const int32_t desc_px = ((int32_t)(((int64_t)(-ft->desc) * (int32_t)c->size) /
                                           ((cell != 0) ? cell : 1)));
        return flen(b, cap,
                    "BT /F%u %u Tf %s %d w 0 -1 1 0 %d %d Tm <%04X> Tj ET\n",
                    fn, (unsigned)c->size, (bold ? "2 Tr" : "0 Tr"),
                    (bold ? sw : 0), ((int)c->x + (int)desc_px),
                    ((int)PDF_H - (int)c->y), (unsigned)gid);
    }
    if (italic)
        return flen(b, cap,
                    "BT /F%u %u Tf %s %d w 1 0 0.2 1 %d %d Tm <%04X> Tj ET\n",
                    fn, (unsigned)c->size, (bold ? "2 Tr" : "0 Tr"),
                    (bold ? sw : 0), (int)c->x, base, (unsigned)gid);
    return flen(b, cap,
                "BT /F%u %u Tf %s %d w 1 0 0 1 %d %d Tm <%04X> Tj ET\n",
                fn, (unsigned)c->size, (bold ? "2 Tr" : "0 Tr"),
                (bold ? sw : 0), (int)c->x, base, (unsigned)gid);
}
static uint32_t pdf_text_len(unsigned page, unsigned nch) {
    char b[96];
    uint32_t t = 0;
    if (((!pdf_text_ok) || (!pdf_cgids)))
        return 0;
    for (unsigned i = 0; (i < nch); (i++)) {
        if ((pdf_ch[i].page != page))
            continue;
        t += pdf_char_text(b, sizeof b, (&pdf_ch[i]), pdf_cgids[i]);
    }
    return t;
}
static void pdf_text_put(fw_t *w, unsigned page, unsigned nch) {
    char b[96];
    if (((!pdf_text_ok) || (!pdf_cgids)))
        return;
    for (unsigned i = 0; (i < nch); (i++)) {
        if ((pdf_ch[i].page != page))
            continue;
        const unsigned n = pdf_char_text(b, sizeof b, (&pdf_ch[i]), pdf_cgids[i]);
        fw_put(w, b, n);
    }
}
static uint32_t pdf_w_size(const pdf_font_t *ft) {
    char b[48];
    uint32_t t = 0u; // ブラケットは呼び手が書く
    for (uint32_t k = 0; (k < ft->nug); (k++))
        t += flen(b, sizeof b, " %u [%u]", (unsigned)k, (unsigned)ft->wid[k]);
    return t;
}
// ページの /Font（使ったフォントだけ /F1, /F2..）。頭に空白を付ける。
static unsigned pdf_font_dict(char *b, unsigned cap, unsigned fo) {
    if (((!pdf_text_ok) || (!pdf_nfonts)))
        return flen(b, cap, "");
    uint32_t t = flen(b, cap, " /Font << ");
    for (unsigned k = 0; (k < pdf_nfonts); (k++))
        t += flen((b + t), (cap - t), "/F%u %u 0 R ", (k + 1u),
                  (fo + (5u * k)));
    t += flen((b + t), (cap - t), ">>");
    return t;
}
// フォントのオブジェクト（1 フォント 5 個）。大きさを返す。
static uint32_t pdf_fonts_size(unsigned fo) {
    char b[512];
    uint32_t t = 0;
    if (((!pdf_text_ok) || (!pdf_nfonts)))
        return 0;
    for (unsigned k = 0; (k < pdf_nfonts); (k++)) {
        const unsigned id = pdf_forder[k];
        const pdf_font_t *ft = (&pdf_fnt[id]);
        const char *pn = pdf_font_pdfname[id];
        const unsigned ob = ((fo + (5u * k)));
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Type /Font /Subtype /Type0 /BaseFont /%s "
                  "/Encoding /Identity-H /DescendantFonts [%u 0 R] /ToUnicode "
                  "%u 0 R >>\nendobj\n",
                  ob, pn, (ob + 1u), (ob + 4u));
        const uint32_t ws = pdf_w_size(ft);
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Type /Font /Subtype /CIDFontType2 /BaseFont "
                  "/%s /CIDSystemInfo << /Registry (Adobe) /Ordering "
                  "(Identity) /Supplement 0 >> /FontDescriptor %u 0 R "
                  "/CIDToGIDMap /Identity /W [",
                  (ob + 1u), pn, (ob + 2u));
        t += ws;
        t += flen(b, sizeof b, " ] >>\nendobj\n");
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Type /FontDescriptor /FontName /%s /Flags 4 "
                  "/FontBBox [%d %d %d %d] /ItalicAngle 0 /Ascent %d /Descent "
                  "%d /CapHeight %d /StemV 80 /FontFile2 %u 0 R >>\nendobj\n",
                  (ob + 2u), pn, (int)ft->xmin, (int)ft->ymin, (int)ft->xmax,
                  (int)ft->ymax, (int)ft->asc, (int)ft->desc, (int)ft->asc,
                  (ob + 3u));
        t += flen(b, sizeof b,
                  "%u 0 obj\n<< /Length %u /Length1 %u >>\nstream\n",
                  (ob + 3u), (unsigned)ft->subset_len,
                  (unsigned)ft->subset_len);
        t += ft->subset_len;
        t += flen(b, sizeof b, "\nendstream\nendobj\n");
        t += flen(b, sizeof b, "%u 0 obj\n<< /Length %u >>\nstream\n",
                  (ob + 4u), (unsigned)ft->tounicode_len);
        t += ft->tounicode_len;
        t += flen(b, sizeof b, "\nendstream\nendobj\n");
    }
    return t;
}
static void pdf_free_fonts(void) {
    for (unsigned f = 0; (f < PDF_NFONTS); (f++)) {
        pdf_font_t *ft = (&pdf_fnt[f]);
        if (ft->ug)
            sgx->psram_free(ft->ug);
        if (ft->wid)
            sgx->psram_free(ft->wid);
        if (ft->subset)
            sgx->psram_free(ft->subset);
        if (ft->tounicode)
            sgx->psram_free(ft->tounicode);
        memset(ft, 0, sizeof *ft);
        pdf_fslot[f] = -1;
    }
    pdf_nfonts = 0;
    pdf_text_ok = false;
}
static void pdf_free_pages(void) {
    for (int i = 0; (i < pdf_npages); (i++)) {
        if (pdf_cpage[i]) {
            sgx->psram_free(pdf_cpage[i]);
            pdf_cpage[i] = NULL;
        }
    }
    pdf_npages = 0;
}
static void pdf_free_map(void) {
    if ((layout_map)) {
        sgx->psram_free(layout_map);
        layout_map = NULL;
    }
    layout_nmap = 0;
    layout_map_cap = 0;
    layout_map_rec = false;
    layout_map_full = false;
}
static void pdf_free_text(void) {
    pdf_free_pages();
    pdf_free_fonts();
    pdf_free_map();
    if (pdf_gids) { sgx->psram_free(pdf_gids); pdf_gids = NULL; }
    if (pdf_cgids) { sgx->psram_free(pdf_cgids); pdf_cgids = NULL; }
    if (pdf_ch) { sgx->psram_free(pdf_ch); pdf_ch = NULL; }
    pdf_nch = 0;
    pdf_ch_cap = 0;
}
static void pdf_fonts_put(fw_t *w, unsigned fo, uint32_t *off) {
    for (unsigned k = 0; (k < pdf_nfonts); (k++)) {
        const unsigned id = pdf_forder[k];
        const pdf_font_t *ft = (&pdf_fnt[id]);
        const char *pn = pdf_font_pdfname[id];
        const unsigned ob = ((fo + (5u * k)));
        off[ob] = ((w->off + w->fill));
        fw_putf(w,
                "%u 0 obj\n<< /Type /Font /Subtype /Type0 /BaseFont /%s "
                "/Encoding /Identity-H /DescendantFonts [%u 0 R] /ToUnicode "
                "%u 0 R >>\nendobj\n",
                ob, pn, (ob + 1u), (ob + 4u));
        off[(ob + 1u)] = ((w->off + w->fill));
        fw_putf(w,
                "%u 0 obj\n<< /Type /Font /Subtype /CIDFontType2 /BaseFont "
                "/%s /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) "
                "/Supplement 0 >> /FontDescriptor %u 0 R /CIDToGIDMap "
                "/Identity /W [",
                (ob + 1u), pn, (ob + 2u));
        for (uint32_t n = 0; (n < ft->nug); (n++))
            fw_putf(w, " %u [%u]", (unsigned)n, (unsigned)ft->wid[n]);
        fw_putf(w, " ] >>\nendobj\n");
        off[(ob + 2u)] = ((w->off + w->fill));
        fw_putf(w,
                "%u 0 obj\n<< /Type /FontDescriptor /FontName /%s /Flags 4 "
                "/FontBBox [%d %d %d %d] /ItalicAngle 0 /Ascent %d /Descent "
                "%d /CapHeight %d /StemV 80 /FontFile2 %u 0 R >>\nendobj\n",
                (ob + 2u), pn, (int)ft->xmin, (int)ft->ymin, (int)ft->xmax,
                (int)ft->ymax, (int)ft->asc, (int)ft->desc, (int)ft->asc,
                (ob + 3u));
        off[(ob + 3u)] = ((w->off + w->fill));
        fw_putf(w, "%u 0 obj\n<< /Length %u /Length1 %u >>\nstream\n",
                (ob + 3u), (unsigned)ft->subset_len,
                (unsigned)ft->subset_len);
        fw_put(w, ft->subset, ft->subset_len);
        fw_puts(w, "\nendstream\nendobj\n");
        off[(ob + 4u)] = ((w->off + w->fill));
        fw_putf(w, "%u 0 obj\n<< /Length %u >>\nstream\n", (ob + 4u),
                (unsigned)ft->tounicode_len);
        fw_put(w, ft->tounicode, ft->tounicode_len);
        fw_puts(w, "\nendstream\nendobj\n");
    }
}

// ---- PDF のテキスト層（選べる文字。2026-12-04）----
// 記録した字（pdf_ch）から、フォントごとのサブセット TTF と ToUnicode を作り、
// ページごとに見えるベクタの文字として書く（【訂正 2026-12-04】以前の不可視テキスト
// 3 Tr はやめた）。字の番号はサブセットで 0..N-1 に振り直したもの。

static unsigned pdf_utf8(uint32_t cp, uint8_t *o) {
    if ((cp < 0x80u)) { o[0] = (uint8_t)cp; return 1; }
    if ((cp < 0x800u)) { o[0] = (uint8_t)(0xC0u | (cp >> 6)); o[1] = (uint8_t)(0x80u | (cp & 0x3Fu)); return 2; }
    if ((cp < 0x10000u)) { o[0] = (uint8_t)(0xE0u | (cp >> 12)); o[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); o[2] = (uint8_t)(0x80u | (cp & 0x3Fu)); return 3; }
    o[0] = (uint8_t)(0xF0u | (cp >> 18)); o[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu)); o[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); o[3] = (uint8_t)(0x80u | (cp & 0x3Fu)); return 4;
}
// 字をフォントごとのグリフ番号へ。使ったフォントのサブセットと ToUnicode を作る。成功で 0。
static int pdf_text_build(unsigned nch) {
    if (((!nch) || (!pdf_ch)))
        return -1;
    unsigned cnt[PDF_NFONTS];
    for (unsigned f = 0; (f < PDF_NFONTS); (f++)) {
        cnt[f] = 0;
        pdf_fslot[f] = -1;
    }
    for (unsigned i = 0; (i < nch); (i++)) {
        unsigned f = pdf_ch[i].font;
        if ((f >= PDF_NFONTS))
            f = 0;
        cnt[f]++;
    }
    uint8_t *sub = NULL;
    for (unsigned id = 0; (id < PDF_NFONTS); (id++)) {
        if ((!cnt[id]))
            continue;
        pdf_font_t *ft = (&pdf_fnt[id]);
        if ((!font_load(pdf_font_name[id], 18, SGX_FW_NORMAL, 0))) {
            plogf("fumit pdf tb: font %u fail\n", id);
            goto fail;
        }
        // gids はフォントを読んだ後に取る（1MB の連続空きを残すため。2026-12-04）
        if ((!pdf_gids)) {
            pdf_gids = sgx->psram_alloc((nch * 2u), 2);
            if ((!pdf_gids)) {
                plogf("fumit pdf tb: gids fail\n");
                goto fail;
            }
        }
        sgx_font_metrics_t m;
        if (((!sgx->gfx_font_metrics(FB, (&m))) || (!m.upem))) {
            plogf("fumit pdf tb: metrics %u fail\n", id);
            goto fail;
        }
        ft->upem = (uint32_t)m.upem;
        ft->asc = m.ascent;
        ft->desc = m.descent;
        ft->xmin = m.xmin;
        ft->ymin = m.ymin;
        ft->xmax = m.xmax;
        ft->ymax = m.ymax;
        // このフォントの字の元のグリフ番号
        for (unsigned i = 0; (i < nch); (i++)) {
            if ((pdf_ch[i].font != id))
                continue;
            uint8_t u[4];
            const unsigned ul = pdf_utf8(pdf_ch[i].cp, u);
            uint16_t g = 0;
            (void)sgx->gfx_font_gids(FB, (const char *)u, ul, (&g), 1u);
            pdf_gids[i] = g;
        }
        // 使うグリフ番号（重複を除く。コンパクトなサブセットの番号になる）
        ft->ug = sgx->psram_alloc((cnt[id] * 2u), 2);
        ft->wid = sgx->psram_alloc((cnt[id] * 2u), 2);
        uint32_t *ucp = sgx->psram_alloc((cnt[id] * 4u), 4);
        if ((((!ft->ug) || (!ft->wid)) || (!ucp))) {
            plogf("fumit pdf tb: ug fail\n");
            if (ucp)
                sgx->psram_free(ucp);
            goto fail;
        }
        if ((!pdf_cgids)) {
            pdf_cgids = sgx->psram_alloc((nch * 2u), 2);
            if ((!pdf_cgids)) {
                plogf("fumit pdf tb: cgids fail\n");
                sgx->psram_free(ucp);
                goto fail;
            }
        }
        for (unsigned i = 0; (i < nch); (i++)) {
            if ((pdf_ch[i].font != id))
                continue;
            const uint16_t g = pdf_gids[i];
            uint32_t k = 0;
            for (; (k < ft->nug); (k++))
                if ((ft->ug[k] == g))
                    break;
            if ((k == ft->nug)) {
                ft->ug[k] = g;
                ucp[k] = pdf_ch[i].cp;
                ft->nug++;
            }
            pdf_cgids[i] = (uint16_t)k;
        }
        // 送り幅（PDF の W 配列。1000 単位）
        for (uint32_t k = 0; (k < ft->nug); (k++)) {
            const uint16_t adv = sgx->gfx_font_advance(FB, ft->ug[k]);
            ft->wid[k] = (uint16_t)((((uint32_t)adv) * 1000u) / ft->upem);
        }
        // サブセット（使う字の数から見積もった作業バッファに作って、実サイズへコピー）
        uint32_t sub_cap = ((((uint32_t)ft->nug * 1024u) + (16u * 1024u)));
        if ((sub_cap > (1024u * 1024u)))
            sub_cap = ((1024u * 1024u));
        sub = sgx->psram_alloc(sub_cap, 4);
        if ((!sub)) {
            plogf("fumit pdf tb: subset alloc fail\n");
            sgx->psram_free(ucp);
            goto fail;
        }
        ft->subset_len = sgx->gfx_font_subset(FB, ft->ug, ft->nug, sub,
                                              sub_cap);
        if ((!ft->subset_len)) {
            plogf("fumit pdf tb: subset %u fail\n", id);
            sgx->psram_free(ucp);
            goto fail;
        }
        ft->subset = sgx->psram_alloc(ft->subset_len, 4);
        if ((!ft->subset)) {
            plogf("fumit pdf tb: subset copy fail\n");
            sgx->psram_free(ucp);
            goto fail;
        }
        memcpy(ft->subset, sub, ft->subset_len);
        sgx->psram_free(sub);
        sub = NULL;
        // ToUnicode（振り直した番号 → Unicode。同じグリフは最初の字）。
        // 【2026-12-04、監査 H9】受け場が足りなかった（頭と終わりだけで約 330 B 要るのに 字数 x 24 + 256 B。
        // 字が 7 つ以下で必ず溢れ、snprintf の切り詰めで tl が tc を越えて残りの計算が負へ回った）。
        // 1 つの beginbfchar は PDF の決まりで 100 件まで。BMP の外の字は UTF-16BE のサロゲートの組で書く
        const uint32_t tc =
            (((512u + (((ft->nug / 100u) + 1u) * 48u)) + (ft->nug * 24u)));
        ft->tounicode = sgx->psram_alloc(tc, 4);
        if ((!ft->tounicode)) {
            plogf("fumit pdf tb: tounicode fail\n");
            sgx->psram_free(ucp);
            goto fail;
        }
        char *t = (char *)ft->tounicode;
        unsigned tl = 0;
        bool tov = false; // 溢れた（来ないはずだが、来たら ToUnicode を付けない）
#define TU_PUT(...)                                                            \
    do {                                                                       \
        if ((!tov)) {                                                          \
            const int n_ = snprintf((t + tl), (tc - tl), __VA_ARGS__);         \
            if (((n_ < 0) || ((unsigned)n_ >= (tc - tl))))                     \
                tov = true;                                                    \
            else                                                               \
                tl += (unsigned)n_;                                            \
        }                                                                      \
    } while (0)
        TU_PUT("/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
               "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
               "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
               "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
        for (uint32_t k0 = 0; (k0 < ft->nug); (k0 += 100u)) {
            const uint32_t kn =
                ((((ft->nug - k0) < 100u) ? (ft->nug - k0) : 100u));
            TU_PUT("%u beginbfchar\n", (unsigned)kn);
            for (uint32_t k = k0; (k < (k0 + kn)); (k++)) {
                const uint32_t cp = ucp[k];
                if ((cp < 0x10000u))
                    TU_PUT("<%04X> <%04X>\n", (unsigned)k, (unsigned)cp);
                else {
                    const uint32_t v = ((cp - 0x10000u));
                    TU_PUT("<%04X> <%04X%04X>\n", (unsigned)k,
                           (unsigned)(0xD800u + (v >> 10)),
                           (unsigned)(0xDC00u + (v & 0x3FFu)));
                }
            }
            TU_PUT("endbfchar\n");
        }
        TU_PUT("endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
#undef TU_PUT
        if (tov) {
            plogf("fumit pdf tb: tounicode overflow\n");
            tl = 0;
        }
        ft->tounicode_len = tl;
        sgx->psram_free(ucp);
        pdf_fslot[id] = (int8_t)pdf_nfonts;
        pdf_forder[(pdf_nfonts++)] = (uint8_t)id;
    }
    if (pdf_gids) {
        sgx->psram_free(pdf_gids);
        pdf_gids = NULL;
    }
    pdf_text_ok = true;
    return 0;
fail:
    if (sub) { sgx->psram_free(sub); sub = NULL; }
    if (pdf_gids) { sgx->psram_free(pdf_gids); pdf_gids = NULL; }
    if (pdf_cgids) { sgx->psram_free(pdf_cgids); pdf_cgids = NULL; }
    pdf_free_fonts();
    return -1;
}
// UART のログ（PDF の進み具合の確認用）
static void plogf(const char *fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((r > 0))
        sgx->log(b, (unsigned)r);
}
// PDF の作業場（頁の灰色の像 566KB と圧縮の受け場 64KB）。フォントを読む前に取る（2026-12-05）
static uint8_t *pdf_cscratch;
static bool pdf_work_get(void) {
    pdf_work = sgx->psram_alloc(WORK_BYTES, 8);
    if (pdf_work)
        pdf_cscratch = sgx->psram_alloc(CMP_CAP, 8);
    if (((!pdf_work) || (!pdf_cscratch))) {
        if (pdf_work)
            sgx->psram_free(pdf_work);
        pdf_work = NULL;
        pdf_cscratch = NULL;
        return false;
    }
    return true;
}
static void pdf_work_release(void) {
    if (pdf_cscratch)
        sgx->psram_free(pdf_cscratch);
    if (pdf_work)
        sgx->psram_free(pdf_work);
    pdf_work = NULL;
    pdf_cscratch = NULL;
}
static void pdf_export(void) {
    scene_save();
    const char *e = sgx->set_mode(2);
    if (e) {
        sgx->term_write(e, (unsigned)strlen(e));
        return;
    }
    layout_w = (int)PDF_W; // A4 の幅で組み直す
    // 高さを測るパスでも字を描かない（記録だけして、あとで捨てる）。
    // 描くと原稿全体の字形を作るので、ページ数が多いととても遅い。
    // 字の記録と行の地図は、原稿の字数・行数から必要な分だけ取る
    // （多めに取ると、圧縮のための PSRAM が足りなくなる）。
    uint32_t doc_cp = 0, doc_lines = 1;
    const uint8_t *dp = ((const uint8_t *)doc);
    for (uint32_t i = 0; (i < doc_len); (i++)) {
        if (((dp[i] & 0xC0u) != 0x80u))
            doc_cp++; // UTF-8 の頭のバイト = 1 字
        if ((dp[i] == '\n'))
            doc_lines++;
    }
    uint32_t ch_cap = (((doc_cp + doc_lines) + 64u)); // 箇条書きの「・」の分
    if ((ch_cap > PDF_CH_MAX))
        ch_cap = PDF_CH_MAX;
    if ((ch_cap < 64u))
        ch_cap = 64u;
    pdf_ch = sgx->psram_alloc((ch_cap * (uint32_t)sizeof(pdf_ch_t)), 4);
    if ((!pdf_ch)) {
        snprintf(msg, sizeof msg, "pdf: not enough memory");
        layout_w = 640;
        enter_edit();
        return;
    }
    pdf_ch_cap = ch_cap;
    pdf_nch = 0;
    uint32_t map_cap = ((doc_lines + 16u)); // 空行は記録しないので行数で足りる
    if ((map_cap > 16384u))
        map_cap = 16384u;
    layout_map = sgx->psram_alloc((map_cap * (uint32_t)sizeof(layout_ent_t)), 4);
    layout_map_cap = (((layout_map) ? map_cap : 0u));
    layout_nmap = 0;
    layout_map_full = false;
    layout_map_rec = ((layout_map != NULL));
    sgx->gfx_reset(FB); // ここで一度だけ状態を戻す（フォントは次から保つ）
    // 頁の作業場（566KB）と圧縮の受け場は、フォントを読む前に取る（2026-12-05）。測るパスで読んだ
    // フォントの小さな置き場が大きな空きの真ん中に入ると、566KB の連続した空きが無くなる
    if ((!pdf_work_get())) {
        snprintf(msg, sizeof msg, "pdf: not enough memory");
        pdf_free_text();
        layout_w = 640;
        enter_edit();
        return;
    }
    int npages = 0;
    if (vertical) { // 縦書き: 描かずに組んで頁を数える（行の地図は使わない）
        layout_map_rec = false;
        pdf_free_map();
        npages = vlayout_render(-1, 0, false, true);
        pdf_nch = 0;
    } else {
        pdf_rec = true;
        pdf_page = 0;
        pdf_base_y = 0;
        const int y_end = layout_render_ex(8, false, true); // ページ 0 を描いて高さを測る
        pdf_rec = false;
        layout_map_rec = false;
        pdf_nch = 0;
        if (((layout_map_full) || (!layout_nmap)))
            pdf_free_map(); // 地図が作れなければ、これまでどおり頁ごとに測り直す
        const int total = ((y_end - 8));
        if ((total <= 0)) {
            pdf_work_release();
            pdf_free_text();
            layout_w = 640;
            enter_edit();
            return;
        }
        npages = ((((total + (int)PDF_H) - 1) / (int)PDF_H));
    }
    if ((npages > 512)) {
        snprintf(msg, sizeof msg, "pdf: too many pages");
        pdf_work_release();
        pdf_free_text();
        layout_w = 640;
        enter_edit();
        return;
    }
    // パス 1: 各ページを描いて圧縮し、実サイズの入れ物へ写す。
    // 64KB × ページ数を先に取ると、ページが多いとき PSRAM が足りない。
    uint32_t clen[512];
    pdf_npages = npages;
    for (int i = 0; (i < npages); (i++)) {
        const int crc = page_compress_into((unsigned)i, pdf_cscratch, (&clen[i]));
        if ((crc)) {
            plogf("fumit pdf: compress %d rc=%d\n", i, crc);
            snprintf(msg, sizeof msg, "pdf: compress failed");
            pdf_work_release();
            pdf_free_text();
            layout_w = 640;
            enter_edit();
            return;
        }
        pdf_cpage[i] = sgx->psram_alloc(clen[i], 4);
        if ((!pdf_cpage[i])) {
            snprintf(msg, sizeof msg, "pdf: not enough memory");
            pdf_work_release();
            pdf_free_text();
            layout_w = 640;
            enter_edit();
            return;
        }
        memcpy(pdf_cpage[i], pdf_cscratch, clen[i]);

    }

    pdf_free_map(); // 頁の描画が終わったので、サブセットの場所を空ける
    // 画像の作業場はもう要らない（パス 2 は圧縮データだけ）。サブセットのために返す
    pdf_work_release();
    // テキスト層（選べる文字）。失敗しても画像だけの PDF にする。
    // フォントの読みが一度化けることがあるので、読み直して 1 回だけやり直す。
    // 【2026-12-05】やり直しは 3 回まで（1 回では横書きの 002 で 2 回とも外れた）
    int tr = pdf_text_build(pdf_nch);
    for (int retry = 0; ((tr != 0) && (retry < 3)); (retry++)) {
        plogf("fumit pdf: text retry\n");
        sgx->gfx_reset(FB);
        sgx->sleep_us(50000);
        tr = pdf_text_build(pdf_nch);
    }
    if ((tr))
        plogf("fumit pdf: text layer failed\n");
    const uint32_t size = pdf_total_size(npages, clen, pdf_nch);
    char path[40];
    pdf_path(path, sizeof path);
    int rc = sgx->create_file(path, size);
    if ((rc)) {
        snprintf(msg, sizeof msg, "pdf: %s", sgx->strerror(rc));
        pdf_free_text();
        pdf_work_release();
        layout_w = 640;
        enter_edit();
        return;
    }
    sgx_file_t *f = sgx->ra_open(path, (&rc));
    if ((!f)) {
        snprintf(msg, sizeof msg, "pdf: %s", sgx->strerror(rc));
        pdf_free_text();
        pdf_work_release();
        layout_w = 640;
        enter_edit();
        return;
    }
    // パス 2: 取っておいた圧縮データで書き出す（描き直さない）
    static uint32_t off[2048];
    fw_t w = {f, 0u, {0}, 0u, false};
    fw_puts((&w), "%PDF-1.4\n");
    off[1] = ((w.off + w.fill));
    fw_putf((&w), "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = ((w.off + w.fill));
    fw_putf((&w), "2 0 obj\n<< /Type /Pages /Kids [");
    for (int i = 0; (i < npages); (i++))
        fw_putf((&w), "%u 0 R ", (unsigned)(3u + (3u * i)));
    fw_putf((&w), "] /Count %d >>\nendobj\n", npages);
    const unsigned fo = (unsigned)(3 + (3 * npages));
    char res[256];
    pdf_font_dict(res, sizeof res, fo);
    for (int i = 0; (i < npages); (i++)) {
        off[(3 + (3 * i))] = ((w.off + w.fill));
        fw_putf((&w),
                "%u 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %u "
                "%u] /Resources << /XObject << /Im0 %u 0 R >>%s >> "
                "/Contents %u 0 R >>\nendobj\n",
                (unsigned)(3u + (3u * i)), PDF_W, PDF_H,
                (unsigned)(4u + (3u * i)), res,
                (unsigned)(5u + (3u * i)));
        off[(4 + (3 * i))] = ((w.off + w.fill));
        char hb[512];
        const unsigned hl = img_head(hb, sizeof hb, (unsigned)(4u + (3u * i)),
                                     clen[i], true);
        fw_put((&w), hb, hl);
        fw_put((&w), pdf_cpage[i], clen[i]);
        fw_puts((&w), "\nendstream\nendobj\n");
        off[(5 + (3 * i))] = ((w.off + w.fill));
        char cb[64];
        const unsigned cbl = content_stream(cb, sizeof cb);
        const uint32_t tlen = pdf_text_len((unsigned)i, pdf_nch);
        fw_putf((&w), "%u 0 obj\n<< /Length %u >>\nstream\n",
                (unsigned)(5u + (3u * i)), (cbl + tlen));
        fw_put((&w), cb, cbl);
        pdf_text_put((&w), (unsigned)i, pdf_nch);
        fw_puts((&w), "endstream\nendobj\n");
    }
    pdf_fonts_put((&w), fo, off);
    const unsigned nobj = (unsigned)((2 + (3 * npages)) + (5 * pdf_nfonts));
    const uint32_t xref = ((w.off + w.fill));
    fw_putf((&w), "xref\n0 %u\n", (nobj + 1u));
    fw_putf((&w), "0000000000 65535 f \n");
    for (unsigned n = 1; (n <= nobj); (n++))
        fw_putf((&w), "%010u 00000 n \n", (unsigned)off[n]);
    fw_putf((&w),
            "trailer\n<< /Size %u /Root 1 0 R >>\nstartxref\n%010u\n%%%%EOF\n",
            (nobj + 1u), (unsigned)xref);
    fw_finish((&w));
    sgx->ra_close(f);
    sgx->gfx_reset(FB); // 保っていたフォントを返す
    pdf_free_text();
    pdf_work_release();
    layout_w = 640; // 画面の幅に戻す
    plogf("fumit pdf: done %u B %d pages%s\n", (unsigned)size, npages,
          (w.err ? " (write error)" : ""));
    if (w.err)
        snprintf(msg, sizeof msg, "PDF write error: %s", (path + 8));
    else
        snprintf(msg, sizeof msg, "saved %s (%u B, %d pages)", (path + 8),
                 (unsigned)size, npages);
    if ((return_view == V_LAYOUT))
        draw_layout();
    else
        enter_edit();
}
// FB を 1 頁で取り直す（FB を使わないモード 1 で返してから）。だめなら既定のまま
static bool fb_shrunk;
static void fb_one_page(void) {
    if ((sgx->size < (offsetof(sgx_api_t, fb_acquire) + sizeof(sgx->fb_acquire))))
        return;
    if (sgx->set_mode(1))
        return;
    if ((sgx->fb_release() == 0)) {
        if ((sgx->fb_acquire(1) > 0))
            fb_shrunk = true;
        else
            (void)sgx->fb_acquire(0);
    }
}
// 終わるときに既定の 4 頁へ戻す（ファイラーは FB のページを切り替えて使う）
static void fb_restore_pages(void) {
    if ((!fb_shrunk))
        return;
    sgx->set_mode(1);
    if ((sgx->fb_release() == 0))
        (void)sgx->fb_acquire(0);
    fb_shrunk = false;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    sgx = api;
    if ((api->size < (offsetof(sgx_api_t, ime_preedit) +
                      sizeof(api->ime_preedit)))) {
        api->term_write("Fumit needs SGX ABI 5.30\n", 26);
        return 1;
    }
    // FB は 1 頁だけにする（2026-12-05、ユーザー判断）。Fumit は表示と書き込みに同じ 1 頁しか使わない
    // （PDF もその頁に帯を描いて読む）。既定の 4 頁（2.4MB）のままだと、IME の辞書と合わせて PSRAM が
    // 細くなり、PDF の書き出しでフォントと圧縮の作業場が入らなかった。終わるときに 4 頁へ戻す
    fb_one_page();
    doc = api->psram_alloc(DOC_MAX, 8);
    if ((!doc)) {
        api->term_write("Fumit: no PSRAM\n", 16);
        fb_restore_pages();
        return 1;
    }
    project_scan();
    scene_load(scene_index);
    enter_edit();
    for (;;) {
        int k = api->key(true);
        if ((k < 0))
            continue;
        k &= 0x7FFF;

        if ((view == V_CHARLIST)) {
            if ((k == SGX_KEY_ESC)) {
                leave_charlist();
                continue;
            }
            if ((k == SGX_KEY_ENTER)) {
                charlist_insert();
                leave_charlist();
                continue;
            }
            if ((k == SGX_KEY_LEFT)) {
                if ((list_sel > 0u))
                    list_sel--;
            } else if ((k == SGX_KEY_RIGHT)) {
                if ((list_sel < block_size()))
                    list_sel++;
            } else if ((k == SGX_KEY_UP)) {
                list_sel = (((list_sel >= LCOLS) ? (list_sel - LCOLS) : 0u));
            } else if ((k == SGX_KEY_DOWN)) {
                list_sel = ((((list_sel + LCOLS) <= block_size())
                                ? (list_sel + LCOLS)
                                : block_size()));
            } else if ((k == SGX_KEY_PGUP)) {
                list_sel = (((list_sel >= LPER) ? (list_sel - LPER) : 0u));
            } else if ((k == SGX_KEY_PGDN)) {
                list_sel = ((((list_sel + LPER) <= block_size())
                                ? (list_sel + LPER)
                                : block_size()));
            } else if ((k == SGX_KEY_F(7))) {
                block_i = ((((block_i + (int)NBLOCK) - 1) % (int)NBLOCK));
                list_sel = 0;
            } else if ((k == SGX_KEY_F(8))) {
                block_i = (((block_i + 1) % (int)NBLOCK));
                list_sel = 0;
            }
            list_page = ((list_sel / LPER));
            draw_charlist();
            continue;
        }

        if (((view == V_BINDER) && title_edit)) {
            char ic[128];
            ic[0] = 0;
            if ((api->ime_key(k, ic, sizeof ic))) { // 組み立て中のキー（ESC・Enter も）は IME へ
                if ((ic[0] && ((strlen(title_buf) + strlen(ic)) < sizeof title_buf)))
                    strcat(title_buf, ic);
            } else if ((k == SGX_KEY_ESC)) {
                title_edit = false;
            } else if ((k == SGX_KEY_ENTER)) {
                title_edit = false;
                if (title_buf[0])
                    scene_set_title(binder_sel, title_buf);
                titles_valid = false;
            } else if ((k == SGX_KEY_BS)) {
                size_t l = strlen(title_buf);
                while (((l > 0u) && ((((unsigned char)title_buf[(l - 1u)]) & 0xC0u) == 0x80u)))
                    l--; // UTF-8 の続きのバイトを飛ばして、字の頭まで
                if ((l > 0u))
                    l--;
                title_buf[l] = 0;
            } else if ((((k >= 0x20) && (k < 0x7F)) && ((strlen(title_buf) + 1u) < sizeof title_buf))) {
                const size_t l = strlen(title_buf);
                title_buf[l] = (char)k;
                title_buf[(l + 1u)] = 0;
            }
            draw_binder();
            continue;
        }
        if ((view == V_BINDER)) {
            if (((k == 'r') || (k == 'R'))) {
                snprintf(title_buf, sizeof title_buf, "%s", title_cache[binder_sel]);
                title_edit = true;
                draw_binder();
                continue;
            }
            if (((k == SGX_KEY_ESC) || (k == SGX_KEY_F(6)))) {
                enter_edit();
                continue;
            }
            if ((k == SGX_KEY_UP)) {
                if ((binder_sel))
                    binder_sel--;
                draw_binder();
                continue;
            }
            if ((k == SGX_KEY_DOWN)) {
                if (((binder_sel + 1u) < scene_count))
                    binder_sel++;
                draw_binder();
                continue;
            }
            if ((k == SGX_KEY_ENTER)) {
                scene_save();
                scene_load(binder_sel);
                enter_edit();
                continue;
            }
            if (((k == 'n') || (k == 'N'))) {
                scene_save();
                scene_new();
                binder_sel = scene_index;
                titles_valid = false;
                draw_binder();
                continue;
            }
            if (((k == 'd') || (k == 'D'))) {
                scene_save();
                scene_delete(binder_sel);
                scene_load(scene_index);
                titles_valid = false;
                draw_binder();
                continue;
            }
            continue;
        }

        // 【2026-12-04、監査 H11】IME で組み立て中（変換中・候補の窓を含む）は、どのキーも先に IME へ渡す。
        // 以前は ESC と F キーを先に見ていて、変換中の ESC で Fumit が終わった
        if (((view != V_LAYOUT) && api->ime_composing())) {
            char ic[128];
            ic[0] = 0;
            if ((api->ime_key(k, ic, sizeof ic))) {
                if ((ic[0]))
                    do_insert(cursor, ic, (uint32_t)strlen(ic));
                draw_edit();
                continue;
            }
        }
        if ((k == SGX_KEY_ESC)) {
            if ((view == V_LAYOUT)) { // レイアウトの ESC は編集へ戻るだけ（申し送りの決まり。監査 H11）
                enter_edit();
                continue;
            }
            scene_save();
            break;
        }
        if ((k == SGX_KEY_F(2))) {
            scene_save();
            if ((view == V_LAYOUT))
                draw_layout();
            else
                draw_edit();
            continue;
        }
        if ((k == SGX_KEY_F(5))) {
            scene_save();
            if ((view == V_LAYOUT))
                enter_edit();
            else
                enter_layout();
            continue;
        }
        if ((k == SGX_KEY_F(6))) {
            scene_save();
            const char *e = sgx->set_mode(4);
            if (e) {
                sgx->term_write(e, (unsigned)strlen(e));
                continue;
            }
            palette4();
            view = V_BINDER;
            binder_sel = scene_index;
            titles_valid = false;
            draw_binder();
            continue;
        }
        if ((k == SGX_KEY_F(3))) {
            scene_save();
            return_view = view;
            enter_charlist();
            continue;
        }
        if ((k == SGX_KEY_F(7))) {
            return_view = view;
            pdf_export();
            continue;
        }
        if ((k == SGX_KEY_F(8))) { // 縦書き / 横書き（2026-12-05）
            vertical = (!vertical);
            vpage = 0;
            layout_scroll = 0;
            if ((view == V_LAYOUT))
                draw_layout();
            else
                draw_edit();
            continue;
        }
        if (((view == V_LAYOUT) && vertical)) { // 縦書きは頁で送る（左へ読み進む）
            if ((((k == SGX_KEY_LEFT) || (k == SGX_KEY_PGDN)) || (k == SGX_KEY_DOWN))) {
                if (vmore)
                    vpage++;
            } else if ((((k == SGX_KEY_RIGHT) || (k == SGX_KEY_PGUP)) || (k == SGX_KEY_UP))) {
                if (vpage)
                    vpage--;
            } else if ((k == SGX_KEY_HOME)) {
                vpage = 0;
            } else {
                continue;
            }
            draw_layout();
            continue;
        }
        if ((view == V_LAYOUT)) {
            if ((k == SGX_KEY_UP)) {
                layout_scroll = (((layout_scroll >= 24) ? (layout_scroll - 24) : 0));
                draw_layout();
            } else if ((k == SGX_KEY_DOWN)) {
                layout_scroll += 24;
                draw_layout();
            } else if ((k == SGX_KEY_PGUP)) {
                layout_scroll = (((layout_scroll >= 400) ? (layout_scroll - 400) : 0));
                draw_layout();
            } else if ((k == SGX_KEY_PGDN)) {
                layout_scroll += 400;
                draw_layout();
            } else if ((k == SGX_KEY_HOME)) {
                layout_scroll = 0;
                draw_layout();
            }
            continue;
        }
        if ((k == 0x1A)) { // Ctrl+Z
            undo_do();
            draw_edit();
            continue;
        }
        if ((k == 0x19)) { // Ctrl+Y
            redo_do();
            draw_edit();
            continue;
        }
        char commit[128];
        commit[0] = 0;
        if ((api->ime_key(k, commit, sizeof commit))) {
            if ((commit[0]))
                do_insert(cursor, commit, (uint32_t)strlen(commit));
            draw_edit();
            continue;
        }
        edit_key(k);
        draw_edit();
    }
    api->set_mode(1);
    api->psram_free(doc);
    fb_restore_pages();
    return 0;
}
