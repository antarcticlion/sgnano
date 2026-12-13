// PDF ビュアーの芯（2026-12-05）。ファイルの読み・オブジェクト・ページの描画を、ファームに頼らない C で書く。
// 描く所（パスの塗り・線・切り抜き・文字の代わり）は pdf_dev_t の関数を通す。実機は gfx_*（pdfview.c）、
// PC の試しは自前のラスタライザ（scripts/host_pdf/）。画像は dev->px（RGB555）へ直に書く。
#ifndef PDF_H
#define PDF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- 入れ物 ----
typedef struct {
    // off から n バイトを dst へ。読めたら true
    bool (*read)(void *u, uint32_t off, void *dst, uint32_t n);
    void *u;
    uint32_t size;
} pdf_io_t;

// zlib（FlateDecode）の展開。実機は arc_mem、PC は zlib。*out は malloc したもの（呼び手が free）
typedef bool (*pdf_inflate_fn)(const uint8_t *src, uint32_t n, uint8_t **out,
                               uint32_t *outn);

// ---- 区画の置き場（ページを描く間の一時の物。終わりにまとめて返す）----
typedef struct pdf_blk pdf_blk_t;
typedef struct {
    pdf_blk_t *head;
    uint32_t used; // 合計（見張り）
} pdf_arena_t;
typedef struct {
    pdf_blk_t *blk;
    uint32_t pos;
} pdf_mark_t;

// ---- オブジェクト ----
typedef enum {
    PO_NULL = 0,
    PO_BOOL,
    PO_INT,
    PO_REAL,
    PO_NAME,
    PO_STR,
    PO_ARR,
    PO_DICT,
    PO_REF,
    PO_STREAM,
    PO_OP, // 中身のストリームの演算子（名前と同じ形）
} pdf_kind_t;

typedef struct pdf_obj pdf_obj_t;
struct pdf_obj {
    uint8_t kind;
    union {
        bool b;
        int32_t i;
        float r;
        struct {
            char *s; // NAME / OP は 0 で終わる。STR は len バイト（0 も入りうる）
            uint32_t len;
        } str;
        struct {
            pdf_obj_t **v;
            uint32_t n;
        } arr;
        struct {
            pdf_obj_t **k; // 名前のオブジェクト
            pdf_obj_t **v;
            uint32_t n;
        } dict;
        struct {
            uint32_t num, gen;
        } ref;
        struct {
            pdf_obj_t *dict;
            uint32_t off; // ファイルの位置（PDF_STM_MEM ならメモリ）
            uint32_t len;
            const uint8_t *mem; // オブジェクトストリームの中の物は無い。インラインの画像
            uint32_t num, gen;  // 暗号を解く鍵の番号（0 は解かない）
        } stm;
    } u;
};

// ---- 文書 ----
typedef struct {
    uint8_t type; // 0 = 無い、1 = ファイルの位置、2 = オブジェクトストリームの中
    uint16_t gen;
    uint32_t a; // type 1: 位置 / type 2: ストリームのオブジェクト番号
    uint32_t b; // type 2: ストリームの中の番号
} pdf_xref_t;

typedef struct pdf_font pdf_font_t;

typedef struct {
    pdf_io_t io;
    pdf_inflate_fn inflate;
    uint32_t inflate_hint;
    uint32_t (*now_ms)(void); // 開く段の時間を数える（NULL なら数えない）
    uint32_t t_xref, t_root, t_pages;
    uint32_t render_gen; // pdf_render のたびに 1 つ進む（読めなかったフォントの読み直しを頁ごとに 1 回に）
    uint32_t font_fail; // 埋め込みのフォントを読めなかった数（置き場が足りないなど。次に使うときに読み直す）
    uint8_t *ldbuf; // オブジェクトを読む受け場（使い回す。毎回 malloc しない）
    uint32_t ldcap; // 展開したあとの大きさの見込み（画像の幅・高さから。0 は分からない）
    // 読みのキャッシュ（4KB x 16）
    uint8_t *cache;
    uint32_t cache_off[16];
    uint32_t cache_age[16];
    uint32_t cache_tick;
    // 相互参照
    pdf_xref_t *xref;
    uint32_t nxref;
    uint32_t xcap;
    pdf_obj_t *pages_root; // 頁を使うときに Count でたどる根（NULL なら pages は全部入っている） // 置き場の大きさ（nxref より大きく取って、1 つずつ広げない）
    pdf_obj_t *trailer;
    pdf_arena_t doc_arena; // 文書の間ずっと持つ物（trailer・ページの一覧・フォントの辞書）
    pdf_arena_t page_arena; // ページを描く間だけ
    // オブジェクトストリームのキャッシュ（最後に開いた 2 つ）
    struct {
        uint32_t num;
        uint8_t *data;
        uint32_t len;
        uint32_t first;
        uint32_t n;
        uint32_t *offs; // n 個（番号と位置の組の位置）
        uint32_t *nums;
        uint32_t age;
    } ostm[2];
    // ページ
    pdf_obj_t **pages; // ページの辞書（doc_arena）
    uint32_t npages;
    // フォント（文書の間ずっと持つ。オブジェクトの番号で引く）
    pdf_font_t *fonts;
    // 暗号（pdf_crypt.c）。str / stm: 0 = 無し、1 = RC4、2 = AES
    struct {
        bool on;
        uint8_t key[16], keylen, str, stm;
    } crypt;
    // 誤りの理由（最後のもの）
    const char *why;
    char whybuf[96];
} pdf_doc_t;

// ---- 描く先 ----
typedef struct {
    void *u;
    int w, h;    // 画素
    uint16_t *px; // RGB555（ピン順の色。rgb で作る）。画像を直に書く
    int stride;   // 1 行の画素数
    // パス（座標は描く先の画素。小数のまま）
    void (*path_begin)(void *u);
    void (*move_to)(void *u, float x, float y);
    void (*line_to)(void *u, float x, float y);
    void (*cubic_to)(void *u, float x1, float y1, float x2, float y2, float x,
                     float y);
    void (*close)(void *u);
    void (*fill)(void *u, bool evenodd, uint16_t color);
    void (*stroke)(void *u, float width, uint16_t color, int cap, int join);
    void (*clip)(void *u, int l, int t, int r, int b); // r <= l で全体
    // 埋め込みの無いフォントの代わり（UTF-8 を size 画素で、ベースラインの左 x,y に）。NULL なら描かない
    void (*text)(void *u, float x, float y, float size, const char *utf8,
                 uint32_t len, uint16_t color);
    uint16_t (*rgb)(void *u, int r, int g, int b); // 0..255
    bool (*cancel)(void *u); // true で描くのをやめる（キー）
    uint32_t (*now_us)(void); // 時間の内訳を数える（NULL なら数えない）
    uint32_t t_img_dec, t_img_draw, n_img; // 画像の解読・貼り付けの合計（µs）
} pdf_dev_t;

// ---- 口 ----
bool pdf_open(pdf_doc_t *d, const pdf_io_t *io, pdf_inflate_fn inflate);
void pdf_close(pdf_doc_t *d);
pdf_obj_t *pdf_page_obj(pdf_doc_t *d, uint32_t i); // 頁 i の辞書（初めて使うときに読む）
// ページの大きさ（ポイント。回転を入れた後）
bool pdf_page_size(pdf_doc_t *d, uint32_t page, float *w, float *h);
// ページを dev へ描く。scale は 1 ポイントあたりの画素、ox, oy はページの左上をずらす（画素）
bool pdf_render(pdf_doc_t *d, uint32_t page, const pdf_dev_t *dev, float scale,
                float ox, float oy);

// ---- 中の口（pdf_*.c の間）----
void *pdf_alloc(pdf_arena_t *a, uint32_t n);
void pdf_arena_free(pdf_arena_t *a);
pdf_mark_t pdf_arena_mark(pdf_arena_t *a);
void pdf_arena_release(pdf_arena_t *a, pdf_mark_t m);

pdf_obj_t *pdf_resolve(pdf_doc_t *d, pdf_obj_t *o, pdf_arena_t *a);
pdf_obj_t *pdf_get(pdf_doc_t *d, pdf_obj_t *dict, const char *key,
                   pdf_arena_t *a); // 参照をたどる
pdf_obj_t *pdf_get_raw(pdf_obj_t *dict, const char *key);
pdf_obj_t *pdf_load(pdf_doc_t *d, uint32_t num, pdf_arena_t *a);
bool pdf_is_name(const pdf_obj_t *o, const char *s);
float pdf_num(const pdf_obj_t *o, float def);
int32_t pdf_int(const pdf_obj_t *o, int32_t def);
// ストリームの中身を展開して返す（malloc。呼び手が free）
uint8_t *pdf_stream_data(pdf_doc_t *d, pdf_obj_t *stm, uint32_t *len,
                         bool *is_dct, pdf_arena_t *a);
// メモリの中の字句・オブジェクト
typedef struct {
    const uint8_t *p, *end, *base;
    unsigned depth; // 配列・辞書の入れ子の深さ（2026-12-05。{p, end, base} の初期化で 0）
} pdf_lex_t;
pdf_obj_t *pdf_parse_obj(pdf_doc_t *d, pdf_lex_t *L, pdf_arena_t *a,
                         bool ops); // ops: 演算子を PO_OP で返す
void pdf_skip_ws(pdf_lex_t *L);
bool pdf_read_at(pdf_doc_t *d, uint32_t off, void *dst, uint32_t n);
void pdf_set_why(pdf_doc_t *d, const char *fmt, ...);

// 暗号（pdf_crypt.c）
bool pdf_crypt_init(pdf_doc_t *d, pdf_obj_t *enc);
void pdf_crypt_buf(pdf_doc_t *d, uint32_t num, uint32_t gen, bool str, uint8_t *buf,
                   uint32_t *len);

// フォント（pdf_font.c）
pdf_font_t *pdf_font_get(pdf_doc_t *d, pdf_obj_t *ref_or_dict);
void pdf_font_free_all(pdf_doc_t *d);
// 1 字ぶんを読む。s の頭から字の符号を取り、使ったバイト数を返す（0 で終わり）
uint32_t pdf_font_next(const pdf_font_t *f, const uint8_t *s, uint32_t n,
                       uint32_t *code);
float pdf_font_width(pdf_font_t *f, uint32_t code); // 1000 分の 1
// 字の輪郭を dev のパスへ（m は字の空間 1000 単位 -> 画素）。輪郭が無ければ false（代わりの文字で描く）
bool pdf_font_glyph(pdf_font_t *f, uint32_t code, const float m[6],
                    const pdf_dev_t *dev);
bool pdf_font_embedded(const pdf_font_t *f);
uint32_t pdf_font_unicode(pdf_font_t *f, uint32_t code);
bool pdf_font_vertical(const pdf_font_t *f);

// ラスタライザ（pdf_ras.c）
typedef struct {
    float x0, y0, x1, y1;
    int dir;
} pdf_edge_t;
typedef struct {
    int w, h, stride;
    uint16_t *px;
    pdf_edge_t *e;
    int ne, cap;
    float cx, cy, sx, sy;
    int clip[4];
    float *cov;
} pdf_ras_t;
bool pdf_ras_init(pdf_ras_t *r, pdf_dev_t *dev, uint16_t *px, int w, int h, int stride);
void pdf_ras_free(pdf_ras_t *r);

#endif
