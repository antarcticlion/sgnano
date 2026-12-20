// ファイラー: いま見えている画面（FB・ローレゾ・テキスト・マウスカーソルを合成したもの）を PNG で保存する。
// 2026-10-29 に Alt+PrintScreen へ一本化（以前の Ctrl+F5 の FB だけ / Alt+F5 は廃止）。
//
// - 形: 640 x 表示ライン数（480 か 400）、RGB 8 ビット x 3（色の種類 2）、フィルタなし。圧縮は deflate の
//   「無圧縮のブロック」（stored、65535 バイトずつ）。可逆（RGB555 の各 5 ビットを (v << 3) | (v >> 2) で 8 ビットに広げる）
// - 段取り: 描画のワーカーが合成し終えたラインを SRAM の受け場（render.c の cap_line、数〜十数ライン）へ写し、
//   アプリ時間にそれを PSRAM の置き場（W x H の RGB555）へ移して次の窓を決める。何フレームかで 1 枚が揃ったら、
//   アプリ時間に 1 行ずつ PNG を組み立て、開始後の長い仕事（filer_work -> fshot_work）で rbfs_write する。
//   書いている間は FB を隠す（USB の受け口がアプリ時間の外で PSRAM の置き場を読むため）
// - いまのフォルダへ scr_YYYYMMDD_HHMMSS.png（時計を合わせていなければ scr_upNNNNNN.png、起動からの秒）。
//   進みは窓のプログレスバー。写している間は窓を出さない（写り込むので）。Alt を離してファンクションキーの表示が
//   戻るまで待ってから始める。窓の下のテキストは覚えておき、終わったら戻す（ビュアー・エディタの上でも使える）
#include "filer/fstr.h"
#include "filer/fshot.h"
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "filer/fjob.h"
#include "filer/fcopy.h"
#include "app/app.h"
#include "app/rtc.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"
#include "video/render.h"
#include "filer/fchrome.h"

#include <stdio.h>
#include <string.h>

#define BLK 65535u
// 大きさは W x H で決まる（画面の写しは表示ライン数で 480 か 400）
static uint32_t row_raw(uint32_t w) {
    return ((1u + (w * 3u)));
} // フィルタの 1 バイト + RGB
static uint32_t idat_len(uint32_t w, uint32_t h) {
    const uint32_t raw = ((h * row_raw(w)));
    return ((((2u + raw) + ((((raw + BLK) - 1u) / BLK) * 5u)) + 4u));
} // zlib の頭 + データ + ブロックの頭 + Adler-32
static uint32_t png_len(uint32_t w, uint32_t h) {
    return ((((((8u + 25u) + 8u) + idat_len(w, h)) + 4u) + 12u));
}
#define ROW_MIN_US 300u // アプリ時間の残りがこれより少なければ、次のフレームへ
#define CAP_MIN_US                                                             \
    500u // 受け場から PSRAM へ移すのに残しておく時間（16 ライン 20KB で約 0.35ms）
#define CAP_SETTLE                                                             \
    4u // 修飾キーを離してから写し始めるまでのフレーム（ファンクションキーの表示が戻るのを待つ）
#define CAP_GIVEUP                                                             \
    180u // 1 つの窓が揃わないまま、これだけフレームが過ぎたらやめる（表示が止まっている・モードが変わった）

#define C_BOX TATTR(15, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(14, 1)
#define BOX_X 10u
#define BOX_Y 10u
#define BOX_W 60u
#define BOX_H 7u
#define BAR_W 52u

enum { S_OFF, S_CAP, S_BUILD, S_WRITE, S_DONE };

static struct {
    uint8_t st;
    bool ok, dirty, fb_was, armed, boxed, silent;
    uint8_t *out;       // PSRAM の置き場（png_len）
    uint8_t *row;       // SRAM の 1 行
    const uint16_t *fb; // 組み立てる元（画面の写しの置き場）
    uint16_t *comp;     // 画面の写しの置き場（PSRAM、W x H の RGB555）
    uint16_t *cap;      // 写しの受け場（SRAM、cap_lines ライン）
    uint32_t *
        box; // 窓の下のテキスト（PSRAM。字 16 ビット + 属性 32 ビットを 2 語で）
    uint32_t w, h, cap_lines, cap_y, cap_wait, settle;
    uint32_t pos, y, blk_left, raw_left, crc, a1, a2;
    char abs[300], name[48], text[96];
} *S; // 使う間だけ取る（app_alloc）

volatile bool fshot_want;

// CRC32（PNG と同じ多項式）。表は 16 項（ニブルずつ）: 1KB の表を SRAM に置かないため
static const uint32_t crc_nib[16] = {
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
    0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
    0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};
static uint32_t crc_upd(uint32_t c, const uint8_t *p, uint32_t n) {
    while ((n--)) {
        c ^= (*(p++));
        c = (((c >> 4) ^ crc_nib[(c & 15u)]));
        c = (((c >> 4) ^ crc_nib[(c & 15u)]));
    }
    return c;
}
static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

// IDAT のデータへ足す（無圧縮のブロックの頭を 65535 バイトごとに挟む）。CRC は IDAT のデータの全部、Adler-32 は元の行だけ
static void put_idat(const uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++)) {
        S->a1 = (((S->a1 + p[i]) % 65521u));
        S->a2 = (((S->a2 + S->a1) % 65521u));
    }
    while (n) {
        if ((!S->blk_left)) {
            const bool last =
                ((S->raw_left <=
                  BLK)); // 残りが 1 ブロックに収まれば、それが最後（BFINAL）
            const uint32_t len = ((last ? S->raw_left : BLK));
            const uint8_t h[5] = {(uint8_t)(last ? 1u : 0u), (uint8_t)len,
                                  (uint8_t)(len >> 8), (uint8_t)(~len),
                                  (uint8_t)((~len) >> 8)};
            memcpy((S->out + S->pos), h, 5);
            S->crc = crc_upd(S->crc, h, 5);
            S->pos += 5u;
            S->blk_left = len;
        }
        const uint32_t m = (((n < S->blk_left) ? n : S->blk_left));
        memcpy((S->out + S->pos), p, m);
        S->crc = crc_upd(S->crc, p, m);
        S->pos += m;
        p += m;
        n -= m;
        S->blk_left -= m;
        S->raw_left -= m;
    }
}

static void box_save(void);
static void free_all(void) {
    if (S->cap) {
        render_cap_buf = NULL;
        render_cap_n = 0;
        app_free(S->cap);
    }
    if (S->row)
        app_free(S->row);
    if (S->comp)
        app_free_psram(S->comp);
    if (S->out)
        app_free_psram(S->out);
    if (S->box)
        app_free_psram(S->box);
    app_free(S);
    S = NULL;
}

// 頭: 署名・IHDR・IDAT の頭・zlib の頭
static void put_head(void) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    uint8_t *o = S->out;
    memcpy(o, sig, 8);
    uint8_t ih[17] = {'I', 'H', 'D', 'R'};
    be32((ih + 4), S->w);
    be32((ih + 8), S->h);
    ih[12] = 8;
    ih[13] = 2;
    ih[14] = 0;
    ih[15] = 0;
    ih[16] = 0;
    be32((o + 8), 13);
    memcpy((o + 12), ih, 17);
    be32((o + 29), (crc_upd(0xFFFFFFFFu, ih, 17) ^ 0xFFFFFFFFu));
    be32((o + 33), idat_len(S->w, S->h));
    memcpy((o + 37), "IDAT", 4);
    S->crc = crc_upd(0xFFFFFFFFu, (const uint8_t *)"IDAT", 4);
    static const uint8_t zh[2] = {0x78, 0x01};
    memcpy((o + 41), zh, 2);
    S->crc = crc_upd(S->crc, zh, 2);
    S->pos = 43;
    S->raw_left = ((S->h * row_raw(S->w)));
    S->a1 = 1;
    S->a2 = 0;
}

// 画面の写しを始める（呼ぶのはアプリ時間）。silent=true は実行中（SGX / 3 言語）向けで進捗窓を出さない
bool fshot_start_ex(const char *cwd, bool silent, const char **why) {
    if ((fjob_copying() || fcopy_active())) {
        *why = "a copy is running";
        return false;
    }
    if (S) {
        *why = "already saving";
        return false;
    }
    const uint32_t w = render_line_pixels(), h = render_frame_lines();
    if (((w != VGA_H_ACTIVE) || (h > VGA_V_ACTIVE))) {
        *why = "only in a 640-wide screen mode";
        return false;
    }
    if ((!rbfs_writable(cwd))) {
        *why = "the drive is not writable";
        return false;
    }
    S = app_alloc(sizeof *S, 4, "screen png");
    if ((!S)) {
        *why = "no memory";
        return false;
    }
    memset(S, 0, sizeof *S);
    S->silent = silent;
    S->w = w;
    S->h = h;
    S->row = app_alloc((row_raw(w) + 3u), 4, "screen png row");
    // 2026-12-18: 出力（約 900KB）は上の端から取る（取れなければ下から）。下の端から取ると、言語の
    // ヒープ（Python は下から伸ばす）の行き先を塞ぎ、撮っている間に伸ばせず空きも細切れになった
    S->out = app_alloc_psram_any(png_len(w, h), 32, "screen png");
    S->box = ((silent ? NULL
                      : app_alloc_psram_high(((BOX_W * BOX_H) * 8u), 4,
                                             "screen png box")));
    S->comp = app_alloc_psram_high(((w * h) * 2u), 32, "screen copy");
    // 受け場は SRAM の空きに合わせて 16 -> 8 -> 4 -> 2 ライン（多いほど早く揃う。16 ラインなら 30 フレーム = 0.5 秒）
    for (uint32_t n = 16u; ((n >= 2u) && (!S->cap)); (n /= 2u)) {
        S->cap = app_alloc(((n * w) * 2u), 4, "screen copy lines");
        if (S->cap)
            S->cap_lines = n;
    }
    if ((((((!S->row) || (!S->out)) || ((!silent) && (!S->box))) ||
          (!S->comp)) ||
         (!S->cap))) {
        free_all();
        *why = "no memory (about 1.5MB of PSRAM and 5KB of SRAM)";
        return false;
    }
    rtc_tm_t t;
    uint32_t us;
    if (rtc_local((&t), (&us)))
        snprintf(S->name, sizeof S->name, "scr_%04d%02d%02d_%02d%02d%02d.png",
                 t.year, t.mon, t.day, t.hour, t.min, t.sec);
    else
        snprintf(S->name, sizeof S->name, "scr_up%06lu.png",
                 (unsigned long)(time_us_64() / 1000000u));
    snprintf(S->abs, sizeof S->abs, "%s%s%s", cwd,
             ((cwd[(strlen(cwd) - 1u)] == '/') ? "" : "/"), S->name);
    put_head();
    S->st = S_CAP; // 窓はまだ出さない（写り込む）
    return true;
}

bool fshot_start(const char *cwd, const char **why) {
    return fshot_start_ex(cwd, false, why);
}

bool fshot_active(void) {
    return ((S != NULL));
}
bool fshot_take_dirty(void) {
    if ((((!S) || S->silent) || (S->st == S_CAP)))
        return false;
    const bool d = S->dirty;
    S->dirty = false;
    return d;
}

// 窓の下のテキストを覚える・戻す
static void box_save(void) {
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++)) {
            uint16_t c = 0;
            uint32_t a = TATTR_CLEAR;
            (void)text_get_raw((BOX_X + k), (BOX_Y + r), (&c), (&a));
            S->box[(((r * BOX_W) + k) * 2u)] = c;
            S->box[((((r * BOX_W) + k) * 2u) + 1u)] = a;
        }
    S->boxed = true;
}
static void box_restore(void) {
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++))
            text_put_raw((BOX_X + k), (BOX_Y + r),
                         (uint16_t)S->box[(((r * BOX_W) + k) * 2u)],
                         S->box[((((r * BOX_W) + k) * 2u) + 1u)]);
}

// 画面の写し: 次の窓を決める（アプリ時間。ワーカーは描いていない）
static void cap_arm(void) {
    render_cap_n = 0;
    __dmb();
    const uint32_t n = ((((S->h - S->cap_y) < S->cap_lines) ? (S->h - S->cap_y)
                                                            : S->cap_lines));
    for (unsigned k = 0; (k < RENDER_CAP_MAX); (k++))
        render_cap_done[k] = 0;
    render_cap_buf = S->cap;
    render_cap_y0 = S->cap_y;
    __dmb();
    render_cap_n = n;
    S->armed = true;
    S->cap_wait = 0;
}
static void cap_fail(const char *why) {
    render_cap_buf = NULL;
    render_cap_n = 0;
    S->ok = false;
    snprintf(S->text, sizeof S->text, "screen -> PNG: %s", why);
    // 遠隔の SHOT は頼んだ時点で OK を返すので、失敗の理由をログにも残す（2026-12-18。
    // アプリ時間なので printf せず fio_log に溜める）
    fio_log(S->text);
    S->st = S_DONE;
    S->dirty = true;
}
// 画面の写し: 揃った窓を PSRAM へ移して次へ。全部揃ったら組み立てへ
static void cap_app_time(void) {
    if (((render_line_pixels() != S->w) || (render_frame_lines() != S->h))) {
        cap_fail("the screen mode changed");
        return;
    }
    if ((!S->armed)) {
        if (chrome_mods()) {
            S->settle = 0;
            return;
        } // Alt を押している間はファンクションキーの表示が違う
        if (((++S->settle) < CAP_SETTLE))
            return;
        cap_arm();
        return;
    }
    const uint32_t n = render_cap_n;
    for (uint32_t k = 0; (k < n); (k++))
        if ((!render_cap_done[k])) {
            if (((++S->cap_wait) > CAP_GIVEUP))
                cap_fail("the lines did not come (is the display running?)");
            return;
        }
    if ((video_app_us_left() < CAP_MIN_US))
        return; // 移すのは次のフレームで（受け場はそのまま残る）
    __dmb();
    memcpy((S->comp + (S->cap_y * S->w)), S->cap, ((n * S->w) * 2u));
    S->cap_y += n;
    if ((S->cap_y < S->h)) {
        cap_arm();
        return;
    }
    render_cap_buf = NULL;
    render_cap_n = 0;
    app_free(S->cap);
    S->cap = NULL;
    S->fb = S->comp;
    if ((!S->silent))
        box_save();
    S->st = S_BUILD;
    S->dirty = (!S->silent);
}

// アプリ時間に: 行を組み立てる。組み終えたら書くのを頼む
void fshot_app_time(void) {
    if ((!S))
        return;
    if ((S->st == S_CAP)) {
        cap_app_time();
        return;
    }
    if ((S->st == S_WRITE)) {
        static unsigned tick;
        if ((((++tick) % 8u) == 0))
            S->dirty = true;
        return;
    }
    if ((S->st != S_BUILD))
        return;
    const uint32_t y0 = S->y;
    while (((S->y < S->h) && (video_app_us_left() >= ROW_MIN_US))) {
        const uint16_t *src = ((S->fb + (S->y * S->w)));
        uint8_t *d = S->row;
        *d++ = 0; // フィルタなし
        for (unsigned x = 0; (x < S->w);
             (x++)) { // ピン順の RGB555（bit0-4 R・5-9 G・10-14 B）-> RGB888
            const uint16_t v = src[x];
            const unsigned r = ((v & 31u)), g = (((v >> 5) & 31u)),
                           b = (((v >> 10) & 31u));
            *d++ = (uint8_t)((r << 3) | (r >> 2));
            *d++ = (uint8_t)((g << 3) | (g >> 2));
            *d++ = (uint8_t)((b << 3) | (b >> 2));
        }
        put_idat(S->row, row_raw(S->w));
        S->y++;
    }
    if (((S->y / 24u) != (y0 / 24u)))
        S->dirty = true;
    if ((S->y < S->h))
        return;
    uint8_t ad[4];
    be32(ad, ((S->a2 << 16) | S->a1));
    memcpy((S->out + S->pos), ad, 4);
    S->crc = crc_upd(S->crc, ad, 4);
    S->pos += 4u;
    be32((S->out + S->pos), (S->crc ^ 0xFFFFFFFFu));
    S->pos += 4u;
    static const uint8_t iend[12] = {0,   0,   0,    0,    'I',  'E',
                                     'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    memcpy((S->out + S->pos), iend, 12);
    S->pos += 12u;
    app_free(S->row);
    S->row = NULL;
    S->fb_was = vga_fb_visible();
    vga_set_fb_visible(false); // 書いている間は FB を隠す
    S->st = S_WRITE;
    S->dirty = true;
    fshot_want = true;
}

// 開始後の長い仕事: 書く（終わるまで戻らない。中で app_yield）
void fshot_work(void) {
    fshot_want = false;
    if (((!S) || (S->st != S_WRITE)))
        return;
    const rbfs_err_t e = rbfs_write(S->abs, S->out, S->pos);
    S->ok = (!e);
    if (e)
        snprintf(S->text, sizeof S->text,
                 "screen -> PNG: could not write %.40s (%s)", S->name,
                 rbfs_strerror(e));
    else
        snprintf(S->text, sizeof S->text, "screen -> PNG: saved %s (%lu KB)",
                 S->name, (unsigned long)(S->pos / 1024u));
    // 遠隔の SHOT は頼んだ時点で OK を返すので、結果をログにも残す（2026-12-18。
    // 開始後の長い仕事なので直接出してよい）
    printf("[shot] %s\n", S->text);
    S->st = S_DONE;
    S->dirty = true;
}

bool fshot_result(bool *ok, char *text, unsigned n) {
    if (((!S) || (S->st != S_DONE)))
        return false;
    *ok = S->ok;
    snprintf(text, n, "%s", S->text);
    if (S->fb_was)
        vga_set_fb_visible(true);
    if (S->boxed)
        box_restore(); // 窓を出していた（写しが途中でやめたときは出していない）
    free_all();
    return true;
}

void fshot_draw(void) {
    if (((!S) || (S->st == S_CAP)))
        return;
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++))
            text_put((BOX_X + k), (BOX_Y + r), ' ', C_BOX);
    char l[TEXT_COLS * 3];
    snprintf(l, sizeof l, L(" %s を PNG で保存   %s"), L("画面"), S->name);
    text_puts_clip((BOX_X + 1u), BOX_Y, l, (BOX_W - 2u), (C_BOX | TATTR_BOLD));
    // 組み立てで半分、書き込みで半分
    uint32_t done = 0;
    if ((S->st == S_BUILD))
        done = (((S->y * 500u) / S->h));
    else if ((S->st == S_WRITE))
        done =
            ((500u + (rbfs_io.cap ? (uint32_t)(((uint64_t)rbfs_io.got * 500u) /
                                               rbfs_io.cap)
                                  : 0u)));
    else
        done = 1000u;
    const unsigned fill = (((done * BAR_W) / 1000u)),
                   bx = ((BOX_X + ((BOX_W - BAR_W) / 2u)));
    for (unsigned k = 0; (k < BAR_W); (k++))
        text_put((bx + k), (BOX_Y + 2u), ' ',
                 ((k < fill) ? C_BAR_ON : C_BAR_OFF));
    if ((S->st == S_BUILD))
        snprintf(l, sizeof l, L(" 組み立てています... %lu / %lu 行"),
                 (unsigned long)S->y, (unsigned long)S->h);
    else if ((S->st == S_WRITE))
        snprintf(l, sizeof l,
                 L(" 書いています... %lu / %lu KB（FB は隠しています）"),
                 (unsigned long)(rbfs_io.got / 1024u),
                 (unsigned long)(S->pos / 1024u));
    else
        snprintf(l, sizeof l, " %s",
                 (S->ok ? L("終了しました") : L("書けませんでした")));
    text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u),
                   (((S->st == S_DONE) && (!S->ok)) ? C_WARN : C_BOX));
    filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
}
