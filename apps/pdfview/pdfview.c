// PDF ビュアー（2026-12-05、α3）。ファイラーから `pdfview.sgx <file.pdf>` で開く。
// 芯（pdf_obj.c・pdf_font.c・pdf_page.c・pdf_crypt.c・pdf_ras.c）は PC の試し（scripts/host_pdf/）と同じ物。
// ページを PSRAM の画像（RGB555）へ描き、見える所を FB へ写す。FB は 1 頁だけにして PSRAM を空ける。
//
// キー: PgDn / Space 次の頁、PgUp / BS 前の頁、Home / End 最初 / 最後、↑↓←→ 動かす、
//       + / - 倍率（頁全体 -> 幅に合わせる -> 1.5 倍）、ESC / q 終わり。描いている間のキーは描くのを止める。
#include "pdf.h"
#include "sgx_api.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const sgx_api_t *sgx;
#define FB SGX_GFX_FB
#define SW 640
#define SH 480
#define STATUS_H 16

static bool fb_shrunk;

static void fb_one_page(void) {
    if (sgx->size < offsetof(sgx_api_t, fb_acquire) + sizeof(sgx->fb_acquire))
        return;
    if (sgx->set_mode(1))
        return;
    if (sgx->fb_release() == 0) {
        if (sgx->fb_acquire(1) > 0)
            fb_shrunk = true;
        else
            (void)sgx->fb_acquire(0);
    }
}
static void fb_restore_pages(void) {
    if (!fb_shrunk)
        return;
    sgx->set_mode(1);
    if (sgx->fb_release() == 0)
        (void)sgx->fb_acquire(0);
    fb_shrunk = false;
}

static pdf_doc_t doc;

// ---- 入れ物 ----
// 時間の内訳（ログ用）
static uint32_t t_io, t_inf, n_io, n_inf;
static bool io_read(void *u, uint32_t off, void *dst, uint32_t n) {
    const uint32_t t0 = sgx->ms();
    const bool ok = sgx->ra_read((sgx_file_t *)u, off, dst, n) == 0;
    t_io += sgx->ms() - t0;
    n_io++;
    return ok;
}

// zlib の展開（ファームの arc_mem）。出力の大きさは分からないので、入らなければ広げて試し直す
static bool fw_inflate1(const uint8_t *src, uint32_t n, uint8_t **out, uint32_t *outn);
static bool fw_inflate(const uint8_t *src, uint32_t n, uint8_t **out, uint32_t *outn) {
    const uint32_t t0 = sgx->ms();
    const bool ok = fw_inflate1(src, n, out, outn);
    t_inf += sgx->ms() - t0;
    n_inf++;
    return ok;
}
static bool fw_inflate1(const uint8_t *src, uint32_t n, uint8_t **out, uint32_t *outn) {
    // 中身のストリームは 10 倍近く縮んでいることが多い。入らなければ展開をやり直すので、初めから大きめに
    // 画像は展開後の大きさの見込み（最大で 1 画素 4 成分ぶん）だけを取る。以前は大きい方を取っていて、
    // 圧縮後 313KB の画像に 3.8MB を求めて PSRAM が取れず、雑誌の図が抜けた（入らなければ下で 4 倍にやり直す）
    uint32_t cap = doc.inflate_hint ? doc.inflate_hint + 1024u : n * 12u + 65536u;
    for (int tries = 0; tries < 8; tries++) {
        uint8_t *o = malloc(cap);
        if (!o)
            return false;
        uint32_t got = 0;
        const int r = sgx->arc_mem(SGX_ARC_DECOMPRESS, SGX_ARC_ZLIB, 0, src, n, o, cap, &got);
        if (r == 0 || (r == -SGX_EDATA && got)) { // 終わりの欠けた流れも読めた所まで使う
            *out = o;
            *outn = got;
            return got > 0;
        }
        free(o);
        if (r != -SGX_EINVAL)
            return false;
        if (cap > 64u * 1024u * 1024u / 4u)
            return false;
        cap *= 4u;
    }
    return false;
}

// ---- 状態 ----
static uint16_t *page_px; // 頁の絵（ヒープの外の PSRAM、キャッシュを通る番地。FB へは gfx_draw_dib で写す）
static int img_w, img_h;  // 画素
static int view_x, view_y;
static uint32_t page;
static int zoom = 1; // 0 = 頁全体、1 = 幅、2 = 1.5 倍
static const char *fname = "";
static uint32_t render_ms;
static bool render_cut; // 途中で止めた

static int pending_key = -1; // 描いている間に届いたキー
static bool key_waiting(void *u) {
    (void)u;
    if (pending_key < 0)
        pending_key = sgx->key(false);
    return pending_key >= 0;
}

static void plogf(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    const int r = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (r > 0)
        sgx->log(b, (unsigned)(r < (int)sizeof b ? r : (int)sizeof b - 1));
}

static uint32_t t_fill, n_fill;
static void (*real_fill)(void *u, bool eo, uint16_t c);
static void (*real_stroke)(void *u, float w, uint16_t c, int cap, int join);
static void tm_fill(void *u, bool eo, uint16_t c) {
    const uint32_t t0 = sgx->us();
    real_fill(u, eo, c);
    t_fill += sgx->us() - t0;
    n_fill++;
}
static void tm_stroke(void *u, float w, uint16_t c, int cap, int join) {
    const uint32_t t0 = sgx->us();
    real_stroke(u, w, c, cap, join);
    t_fill += sgx->us() - t0;
    n_fill++;
}
static uint32_t now_us32(void) {
    return (uint32_t)sgx->us();
}
static bool rgb_plain; // ファームの色が R | G << 5 | B << 10 の並びなら自分で作る（1 画素ずつ呼ばない）
static uint16_t pv_rgb(void *u, int r, int g, int b) {
    (void)u;
    if (rgb_plain)
        return (uint16_t)(((unsigned)r >> 3) | ((unsigned)g >> 3) << 5 | ((unsigned)b >> 3) << 10);
    return sgx->rgb((unsigned)r, (unsigned)g, (unsigned)b);
}

static void status(const char *msg) {
    char s[160];
    if (msg)
        snprintf(s, sizeof s, "%s", msg);
    else
        snprintf(s, sizeof s, " %u / %u  %s  %s%lu ms  [PgUp/PgDn +/- ESC]", (unsigned)(page + 1),
                 (unsigned)doc.npages, zoom == 0 ? "page" : zoom == 1 ? "width" : "x1.5",
                 render_cut ? "(stopped) " : "", (unsigned long)render_ms);
    // テキスト面は透過で消し（FB が見える）、29 行目だけ紺の地に出す
    sgx->text_clear(SGX_T_BG_TRANS | SGX_T_FG(15));
    char line[81];
    memset(line, ' ', 80);
    line[80] = 0;
    sgx->text_puts(0, 29, line, SGX_T_FG(15) | SGX_T_BG(1));
    sgx->text_puts(0, 29, s, SGX_T_FG(15) | SGX_T_BG(1));
    const size_t fl = strlen(fname);
    sgx->text_puts(80 - (unsigned)(fl > 30 ? 30 : fl), 29, fl > 30 ? fname + fl - 30 : fname,
                   SGX_T_FG(11) | SGX_T_BG(1));
}

static void blit(void) {
    const int vh = SH - STATUS_H;
    sgx->set_fb_visible(true);
    sgx->gfx_clip(FB, 0, 0, SW, vh);
    // 余白は灰色
    if (img_w < SW || img_h < vh)
        sgx->gfx_fill_rect(FB, 0, 0, SW, vh, sgx->gfx_rgb(FB, 12, 12, 12));
    const int dx = img_w < SW ? (SW - img_w) / 2 : 0;
    const int dy = img_h < vh ? (vh - img_h) / 2 : 0;
    const int w = img_w < SW ? img_w : SW, h = img_h < vh ? img_h : vh;
    if (page_px)
        sgx->gfx_draw_dib(FB, dx, dy, w, h, page_px, SGX_DIB_NATIVE, img_w, img_h, img_w * 2, NULL,
                          0, view_x, view_y, w, h, SGX_SRCCOPY);
    sgx->gfx_clip(FB, 0, 0, 0, 0);
}

static void clamp_view(void) {
    const int vh = SH - STATUS_H;
    const int mx = img_w > SW ? img_w - SW : 0, my = img_h > vh ? img_h - vh : 0;
    if (view_x > mx) view_x = mx;
    if (view_y > my) view_y = my;
    if (view_x < 0) view_x = 0;
    if (view_y < 0) view_y = 0;
}

static bool render_page(void) {
    float pw = 612, ph = 792;
    pdf_page_size(&doc, page, &pw, &ph);
    const int vh = SH - STATUS_H;
    float scale;
    if (zoom == 0)
        scale = (pw * vh > ph * SW) ? SW / pw : vh / ph;
    else
        scale = (SW / pw) * (zoom == 2 ? 1.5f : 1.0f);
    int w = (int)(pw * scale + 0.5f), h = (int)(ph * scale + 0.5f);
    // 3MB を越えないように
    while ((uint32_t)w * (uint32_t)h * 2u > 3u * 1024u * 1024u) {
        scale *= 0.9f;
        w = (int)(pw * scale + 0.5f), h = (int)(ph * scale + 0.5f);
    }
    // 頁の絵は 1 つだけ持つ（以前は描く置き場と表示の画像の 2 つで、1〜2MB 余計に使い、
    // 置き場が細ってフォントが読めず本文が抜けることがあった）
    // 頁の絵はヒープ（上限 4MB）の外に、ファームの PSRAM から直に取る（キャッシュを通る番地）。
    // ヒープに置くと、文書・フォント・画像の置き場と合わせて 4MB に届き、大きいフォントが読めず本文が抜けた
    if (page_px && (w != img_w || h != img_h)) {
        sgx->psram_free(page_px);
        page_px = NULL;
    }
    if (!page_px) {
        page_px = sgx->psram_alloc((uint32_t)w * (uint32_t)h * 2u, 32);
        if (!page_px) {
            img_w = img_h = 0;
            status(" no memory for the page image");
            return false;
        }
        img_w = w, img_h = h;
    }
    const int stride = w;
    uint16_t *px = page_px;
    const uint16_t white = sgx->rgb(255, 255, 255);
    for (int i = 0; i < w * h; i++)
        px[i] = white;
    status(" rendering...");
    pdf_ras_t r;
    pdf_dev_t dev;
    if (!pdf_ras_init(&r, &dev, px, w, h, stride)) {
        status(" no memory");
        return false;
    }
    dev.rgb = pv_rgb; // 画素の色はファームの rgb で（ピン順）
    dev.cancel = key_waiting;
    real_fill = dev.fill, real_stroke = dev.stroke;
    dev.fill = tm_fill, dev.stroke = tm_stroke;
    dev.now_us = now_us32;
    t_io = t_inf = n_io = n_inf = t_fill = n_fill = 0;
    sgx->set_fb_visible(false); // 描く間は FB を隠す（PSRAM の取り合いで遅くなるため）
    const uint32_t t0 = sgx->ms();
    const bool ok = pdf_render(&doc, page, &dev, scale, 0, 0);
    const uint32_t t1 = sgx->ms();
    render_ms = sgx->ms() - t0;
    plogf("pdfview: images %lu: decode %lu ms, draw %lu ms\n", (unsigned long)dev.n_img,
          (unsigned long)(dev.t_img_dec / 1000u), (unsigned long)(dev.t_img_draw / 1000u));
    plogf("pdfview: render %lu ms (fill %lu ms / %lu, read %lu ms / %lu, inflate %lu ms / %lu, copy %lu ms)\n",
          (unsigned long)(t1 - t0), (unsigned long)(t_fill / 1000u), (unsigned long)n_fill,
          (unsigned long)t_io, (unsigned long)n_io,
          (unsigned long)t_inf, (unsigned long)n_inf, (unsigned long)(sgx->ms() - t1));
    if (doc.font_fail) {
        sgx_mem_info_t mi;
        memset(&mi, 0, sizeof mi);
        sgx->mem_info(&mi);
        extern uint32_t sgx_heap_bytes;
        plogf("pdfview: %lu font(s) could not be loaded (heap %lu KB, PSRAM free %lu KB, largest %lu KB)\n",
              (unsigned long)doc.font_fail, (unsigned long)(sgx_heap_bytes / 1024u),
              (unsigned long)(mi.psram_free / 1024u), (unsigned long)(mi.psram_largest / 1024u));
    }
    render_cut = !ok;
    pdf_ras_free(&r);
    clamp_view();
    blit();
    status(NULL);
    return true;
}


int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    sgx = api;
    if (api->size < offsetof(sgx_api_t, log) + sizeof(api->log))
        return 1;
    if (api->size < offsetof(sgx_api_t, fb_acquire) + sizeof(api->fb_acquire)) {
        api->term_write("pdfview needs SGX ABI 5.18\n", 27);
        return 1;
    }
    if (argc < 2) {
        api->term_write("usage: pdfview file.pdf\n", 24);
        return 1;
    }
    fname = argv[1];
    int err = 0;
    sgx_file_t *f = api->ra_open(argv[1], &err);
    if (!f) {
        plogf("pdfview: cannot open %s (%d)\n", argv[1], err);
        return 1;
    }
    fb_one_page();
    if (api->set_mode(2)) {
        api->ra_close(f);
        fb_restore_pages();
        return 1;
    }
    api->gfx_fill_rect(FB, 0, 0, SW, SH, api->gfx_rgb(FB, 12, 12, 12));
    status(" opening...");
    rgb_plain = api->rgb(255, 0, 0) == 0x001F && api->rgb(0, 255, 0) == 0x03E0 &&
                api->rgb(0, 0, 255) == 0x7C00;
    pdf_io_t io = {io_read, f, api->ra_size(f)};
    // 開く間は FB を隠す（FB を出していると、PSRAM を触るたびに表示の取得を待たされて何倍も遅い）
    api->set_fb_visible(false);
    const uint32_t topen = api->ms();
    doc.now_ms = api->ms;
    if (!pdf_open(&doc, &io, fw_inflate)) {
        char m[120];
        snprintf(m, sizeof m, " cannot open the PDF: %s  (any key)", doc.why ? doc.why : "?");
        plogf("pdfview: %s\n", m);
        status(m);
        api->key(true);
        pdf_close(&doc);
        api->ra_close(f);
        api->set_mode(1);
        fb_restore_pages();
        return 1;
    }
    plogf("pdfview: %s pages=%u open %lu ms (xref %lu root %lu pages %lu; read %lu ms / %lu, inflate %lu ms / %lu)\n", argv[1],
          (unsigned)doc.npages, (unsigned long)(api->ms() - topen), (unsigned long)doc.t_xref,
          (unsigned long)doc.t_root, (unsigned long)doc.t_pages, (unsigned long)t_io,
          (unsigned long)n_io, (unsigned long)t_inf, (unsigned long)n_inf);
    bool dirty = true, quit = false;
    while (!quit) {
        if (dirty) {
            render_page();
            plogf("pdfview: page %u %lu ms%s\n", (unsigned)(page + 1), (unsigned long)render_ms,
                   render_cut ? " (stopped)" : "");
            dirty = false;
        }
        int k = pending_key >= 0 ? pending_key : api->key(true);
        pending_key = -1;
        if (k >= 0)
            k &= ~SGX_KEY_UART; // 端末から来た印を外す
        const int vh = SH - STATUS_H, step = 48;
        bool moved = false;
        switch (k) {
        case SGX_KEY_ESC:
        case 'q':
            quit = true;
            break;
        case SGX_KEY_PGDN:
        case ' ':
            if (page + 1 < doc.npages) {
                page++, view_y = 0, dirty = true;
            }
            break;
        case SGX_KEY_PGUP:
        case 8:
            if (page > 0) {
                page--, view_y = 0, dirty = true;
            }
            break;
        case SGX_KEY_HOME:
            if (page) {
                page = 0, view_y = 0, dirty = true;
            }
            break;
        case SGX_KEY_END:
            if (page + 1 != doc.npages) {
                page = doc.npages - 1, view_y = 0, dirty = true;
            }
            break;
        case SGX_KEY_DOWN:
            if (view_y + vh >= img_h && page + 1 < doc.npages) { // 下の端なら次の頁の頭へ
                page++, view_y = 0, dirty = true;
            } else
                view_y += step, moved = true;
            break;
        case SGX_KEY_UP:
            if (view_y == 0 && page > 0) {
                page--, view_y = 1 << 20, dirty = true;
            } else
                view_y -= step, moved = true;
            break;
        case SGX_KEY_RIGHT:
            view_x += step, moved = true;
            break;
        case SGX_KEY_LEFT:
            view_x -= step, moved = true;
            break;
        case '+':
        case ';':
            if (zoom < 2)
                zoom++, dirty = true;
            break;
        case '-':
            if (zoom > 0)
                zoom--, dirty = true;
            break;
        case 'r': // 止めた頁を描き直す
            dirty = true;
            break;
        default:
            break;
        }
        if (moved) {
            clamp_view();
            blit();
        }
    }
    if (page_px)
        api->psram_free(page_px);
    page_px = NULL;
    pdf_close(&doc);
    api->ra_close(f);
    api->set_mode(1);
    fb_restore_pages();
    return 0;
}
