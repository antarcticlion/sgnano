// ビットマップ面（2026-10-23、画面モード 7）。説明は bitmap8.h
// 【2026-12-07】高さを実行時に（320x200 / 320x240）。ビットマップは vram[] の
// 固定配列をやめ、開くときにアリーナ（SRAM、入らなければ PSRAM）から取る。
// ヘッダは SRAM に固定（bm8_line の熱い道が読む）
#include "video/bitmap8.h"
#include "video/text.h"
#include "video/vga.h"
#include "mem/vmem.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"
#include "hardware/regs/addressmap.h"
#include "pico.h"
#include <string.h>
#include <stdio.h>

typedef struct {
    uint8_t *vram; // 表示面（1 枚目）。パレットは pal_sram（SRAM の写し）だけ
    // vram の表示用（キャッシュ経由なら非キャッシュの別名）
    uint8_t *vram_nc;
    uint8_t *front;   // 表示している面（CPU が書く。vram か page）
    uint8_t *
        front_nc; // 表示（VGA）が読む面（キャッシュ経由なら非キャッシュの別名）
    uint8_t *page; // 2 枚目の面（NULL = 1 枚だけ）
    uint8_t *page_nc;
    unsigned w, h; // 開いたときの大きさ（画素。h は 200 か 240）
    bool vram_psram, vram_cached;
    bool page_psram, page_cached;
    bool page_fresh; // 開くときに一緒に取った 2 枚目: 最初の bm8_back_page で表示面を写す
} bm8_t;
// ヘッダ（64 B ほど）。SRAM の .bss に置き、開いている間だけ B が指す
static bm8_t B_s;
static bm8_t *B;
static bool
    prefer_psram; // 次の bm8_open は SRAM を試さない（CD の音声の受け場を残す）
static bool prefer_cached; // 次の PSRAM はキャッシュ経由（mplay の OGG 用）
static uint32_t pal_sram
    [256]; // パレットの写し（SRAM）。行の描画で PSRAM を読まない（2026-10-30）
#define WRAP_MAX 2u
static struct {
    unsigned x, w, off;
} wrap[WRAP_MAX];
static unsigned wrap_n;
volatile bool bm8_on;

static uint8_t *cached_ptr(const void *p) {
    return (uint8_t *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
}
static uint8_t *uncached_ptr(const void *p) {
    return (uint8_t *)(((uintptr_t)p - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE);
}

// 1 枚を取る。まず SRAM（prefer_psram のときは試さない）、入らなければ PSRAM。
// キャッシュ経由なら cached_ptr を返す
static uint8_t *plane_alloc(size_t bytes, const char *name, bool cached,
                            bool *in_psram, bool *is_cached) {
    *in_psram = false;
    *is_cached = false;
    if ((!prefer_psram)) {
        // SGX_MODE_BM_CACHED では音楽オーバーレイ（56KB）を借りず、
        // 空いていなければキャッシュ付き PSRAM へ落とす（VGM/OPL2 と共存）
        if (cached)
            vmem_lend_hold(true);
        uint8_t *p = vmem_alloc(bytes, 32, VMEM_PLANE, name);
        if (cached)
            vmem_lend_hold(false);
        if (p)
            return p;
    }
    void *q = pmem_alloc(bytes, 32, VMEM_PLANE, name);
    if ((!q))
        return NULL;
    *in_psram = true;
    *is_cached = cached;
    return ((cached ? cached_ptr(q) : (uint8_t *)q));
}

static void plane_free(uint8_t *p, bool in_psram, bool cached) {
    if ((!p))
        return;
    if (in_psram)
        pmem_free((cached ? uncached_ptr(p) : p));
    else
        vmem_free(p);
}

static void plane_clean(uint8_t *p, bool cached, size_t bytes) {
    if (((!p) || (!cached)))
        return;
    const uintptr_t a = (uintptr_t)p,
                    b = (((uintptr_t)p + bytes));
    xip_cache_clean_range((a - XIP_BASE), (b - a));
}

bool bm8_is_open(void) {
    return ((B != NULL));
}
unsigned bm8_width(void) {
    return ((B ? B->w : BM8_W));
}
unsigned bm8_height(void) {
    return ((B ? B->h : BM8_H));
}
unsigned bm8_display_lines(void) {
    return ((bm8_height() * 2u));
}
unsigned bm8_text_rows(void) {
    return ((bm8_display_lines() / 16u));
}
unsigned bm8_page_count(void) {
    return ((B ? ((B->page) ? 2u : 1u) : 0u));
}
size_t bm8_alloc_bytes(unsigned h) {
    return ((((size_t)BM8_W) * h));
}
size_t bm8_total_bytes(unsigned h, unsigned pages) {
    if ((pages < 1u))
        pages = 1u;
    return ((((((size_t)pages) * bm8_alloc_bytes(h)) + sizeof(bm8_t)) + 128u));
}
uint8_t *bm8_vram(void) {
    return ((B ? B->front : NULL));
}

void bm8_set_cached_psram(bool on) {
    prefer_cached = on;
}

void bm8_flush(unsigned x, unsigned y, unsigned w, unsigned h) {
    if (((!B) || (!B->front)))
        return;
    const bool cached =
        (((B->front == B->vram) ? B->vram_cached : B->page_cached));
    if ((!cached))
        return;
    if (((x >= B->w) || (y >= B->h)))
        return;
    if (((x + w) > B->w))
        w = ((B->w - x));
    if (((y + h) > B->h))
        h = ((B->h - y));
    for (unsigned r = 0; (r < h); (r++)) {
        const uintptr_t a =
            (((uintptr_t)((B->front + (((y + r) * B->w) + x))) &
              (~(uintptr_t)31u)));
        const uintptr_t b =
            ((((uintptr_t)(((B->front + (((y + r) * B->w) + x)) + w)) + 31u) &
              (~(uintptr_t)31u)));
        xip_cache_clean_range((a - XIP_BASE), (b - a));
    }
}

void bm8_flush_back(void) {
    if (((!B) || (!B->page)))
        return;
    const bool back_is_page = ((B->front == B->vram));
    const uint8_t *back = ((back_is_page ? B->page : B->vram));
    const bool cached =
        ((back_is_page ? B->page_cached : B->vram_cached));
    if ((!cached))
        return;
    const size_t bytes = bm8_alloc_bytes(B->h);
    const uintptr_t a = (((uintptr_t)back & (~(uintptr_t)31u)));
    const uintptr_t b =
        (((((uintptr_t)(back + bytes)) + 31u) & (~(uintptr_t)31u)));
    xip_cache_clean_range((a - XIP_BASE), (b - a));
}

void bm8_present_from(const uint8_t *src) {
    if (((!B) || (!src)))
        return;
    uint8_t *dst = ((B->front_nc ? B->front_nc : B->front));
    if (dst)
        memcpy(dst, src, (bm8_alloc_bytes(B->h)));
}

uint8_t *bm8_back_page(void) {
    if ((!B))
        return NULL;
    const size_t bytes = bm8_alloc_bytes(B->h);
    if ((!B->page)) {
        // 2 枚目の面は音楽のオーバーレイ（56KB）を借りない（VGM/OPL2 と共存）
        vmem_lend_hold(true);
        B->page = vmem_alloc(bytes, 32, VMEM_PLANE, "bitmap page");
        vmem_lend_hold(false);
        if (B->page) {
            B->page_psram = false;
            B->page_cached = false;
        } else {
            void *p = pmem_alloc(bytes, 32, VMEM_PLANE, "bitmap page (PSRAM)");
            if (p) {
                B->page_psram = true;
                B->page_cached = B->vram_cached;
                B->page = ((B->vram_cached ? cached_ptr(p) : (uint8_t *)p));
            }
        }
        if ((!B->page))
            return NULL;
        B->page_nc = ((B->page_cached ? uncached_ptr(B->page) : B->page));
        memcpy(B->page, B->vram, bytes); // 最初は表示面と同じ中身
        plane_clean(B->page, B->page_cached, bytes);
        B->page_fresh = false;
    } else if (B->page_fresh) {
        // 320x240 で開くときに一緒に取った面。200 のときと同じく、
        // 最初は表示面を写す
        if ((B->front == B->vram)) {
            memcpy(B->page, B->vram, bytes);
            plane_clean(B->page, B->page_cached, bytes);
        }
        B->page_fresh = false;
    }
    return (((B->front == B->vram) ? B->page : B->vram));
}

bool bm8_page_flip(void) {
    if (((!B) || (!B->page)))
        return false;
    B->front = (((B->front == B->vram) ? B->page : B->vram));
    B->front_nc = (((B->front == B->vram) ? B->vram_nc : B->page_nc));
    B->page_fresh = false;
    return true;
}

void bm8_set_palette(unsigned i, uint16_t native) {
    if (((!B) || (i > 255u)))
        return;
    const uint32_t v =
        (((uint32_t)native |
          ((uint32_t)native
           << 16))); // 1 語の書き込みなので、描画の途中でも半端な色にならない
    pal_sram[i] = v;
}
uint16_t bm8_get_palette(unsigned i) {
    return (((B && (i <= 255u)) ? (uint16_t)pal_sram[i] : 0u));
}

void bm8_wrap_clear(void) {
    wrap_n = 0;
}
void bm8_wrap_set(unsigned x, unsigned w, unsigned off) {
    const unsigned width = ((B ? B->w : BM8_W));
    if (((!w) || (x >= width)))
        return;
    if ((w > (width - x)))
        w = ((width - x));
    off %= w;
    // 同じ x,w の領域が既にあれば off だけ差し替える（2026-11-10）。clear してから
    // set し直すと、その隙間に描画が走って巻き戻しなしの 1 フレームが出る。
    for (unsigned i = 0; (i < wrap_n); (i++))
        if (((wrap[i].x == x) && (wrap[i].w == w))) {
            wrap[i].off = off;
            return;
        }
    if ((wrap_n >= WRAP_MAX))
        return;
    wrap[wrap_n].x = x;
    wrap[wrap_n].w = w;
    wrap[wrap_n].off = off;
    wrap_n++;
}

void bm8_palette_default(void) {
    for (unsigned i = 0; (i < 16u); (i++))
        bm8_set_palette(i, text_get_palette(i));
    for (unsigned i = 0; (i < 216u); (i++)) { // 6x6x6（0, 6, 12, 18, 25, 31）
        static const uint8_t lv[6] = {0, 6, 12, 18, 25, 31};
        bm8_set_palette((16u + i),
                        RGB(lv[(i / 36u)], lv[((i / 6u) % 6u)], lv[(i % 6u)]));
    }
    for (unsigned i = 0; (i < 24u); (i++)) {
        const unsigned v = ((((i * 31u) + 11u) / 23u));
        bm8_set_palette((232u + i), RGB(v, v, v));
    }
}

const char *bm8_open_wh(unsigned w, unsigned h, unsigned pages) {
    if (B)
        return NULL;
    if ((w != BM8_W))
        return "the bitmap width must be 320";
    if (((h == 0u) || (h > BM8_H_MAX)))
        return "the bitmap height must be 1..240";
    bm8_wrap_clear();
    if ((pages < 1u))
        pages = 1u;
    if ((pages > 2u))
        pages = 2u;
    bm8_t *b = (&B_s);
    memset(b, 0, sizeof *b);
    b->w = w;
    b->h = h;
    const size_t bytes = bm8_alloc_bytes(h);
    const char *name =
        (((h > BM8_H) ? "bitmap 320x240x8" : "bitmap 320x200x8"));
    b->vram = plane_alloc(bytes, name, prefer_cached, (&b->vram_psram),
                          (&b->vram_cached));
    if ((!b->vram)) {
        memset(b, 0, sizeof *b);
        return (((h > BM8_H)
                     ? "not enough memory for the 320x240 bitmap (76,800 B)"
                     : "not enough memory for the 320x200 bitmap (64,000 B)"));
    }
    if ((pages > 1u)) {
        b->page = plane_alloc(bytes, "bitmap page", prefer_cached,
                              (&b->page_psram), (&b->page_cached));
        if ((!b->page))
            printf("[bm8] the second bitmap page was not allocated (using one "
                   "page)\n");
    }
    b->vram_nc = ((b->vram_cached ? uncached_ptr(b->vram) : b->vram));
    b->front = b->vram;
    b->front_nc = b->vram_nc;
    b->page_nc =
        ((b->page ? (b->page_cached ? uncached_ptr(b->page) : b->page) : NULL));
    b->page_fresh = ((b->page != NULL));
    memset(b->vram, 0, bytes);
    if ((b->page))
        memset(b->page, 0, bytes);
    plane_clean(b->vram, b->vram_cached, bytes);
    plane_clean(b->page, b->page_cached, bytes);
    B = b;
    prefer_psram = false;
    prefer_cached = false; // 1 回だけ
    if (b->vram_psram)
        printf("[bm8] bitmap in PSRAM%s\n",
               (b->vram_cached ? " (cached window, flushed by the app)"
                               : " (SRAM is left for the CD audio buffers)"));
    bm8_palette_default();
    return NULL;
}

const char *bm8_open(void) {
    return bm8_open_wh(BM8_W, BM8_H, 1u);
}

void bm8_set_prefer_psram(bool on) {
    prefer_psram = on;
}

const char *bm8_close(void) {
    if ((!B))
        return NULL;
    if (bm8_on)
        return "the bitmap is shown (turn it off first)";
    plane_free(B->page, B->page_psram, B->page_cached);
    plane_free(B->vram, B->vram_psram, B->vram_cached);
    B = NULL;
    bm8_wrap_clear();
    return NULL;
}

void bm8_enable(bool on) {
    bm8_on = ((on && (B != NULL)));
}
bool bm8_enabled(void) {
    return bm8_on;
}

// 1 行 320 バイトを 640 画素へ（1 バイト -> 同じ色の 2 画素 = 1 語）。約 1µs
/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(bm8_line)(uint16_t *slot, unsigned y) {
    const bm8_t *b = B;
    const unsigned w = ((b ? b->w : BM8_W));
    uint32_t *d = (uint32_t *)slot;
    if (((!b) || (y >= (b->h * 2u)))) {
        for (unsigned i = 0; (i < w); (i++))
            d[i] = 0u;
        return;
    }
    const uint8_t *s = ((b->front_nc + ((y >> 1) * b->w)));
    const uint32_t *p = pal_sram;
    if ((!wrap_n)) { // 普通の行（mode7.sgx）
        for (unsigned i = 0; (i < w); (i += 4u)) {
            const uint32_t word = (*(const uint32_t *)(s + i));
            d[i] = p[(word & 0xFFu)];
            d[(i + 1u)] = p[((word >> 8) & 0xFFu)];
            d[(i + 2u)] = p[((word >> 16) & 0xFFu)];
            d[(i + 3u)] = p[(word >> 24)];
        }
        return;
    }
    // 非キャッシュ PSRAM を 1 バイトずつ 320 回読むと VGA デッドライン（31.7us）を超えて
    // グリッチ（underrun / late_lines）が出るため、32bit で 1 行まとめて SRAM へ読んでから展開する
    uint32_t row_buf[BM8_W / 4u];
    const uint32_t *s32 = (const uint32_t *)s;
    for (unsigned i = 0; (i < (w / 4u)); (i += 4u)) {
        const uint32_t w0 = s32[i], w1 = s32[(i + 1u)], w2 = s32[(i + 2u)],
                       w3 = s32[(i + 3u)];
        row_buf[i] = w0;
        row_buf[(i + 1u)] = w1;
        row_buf[(i + 2u)] = w2;
        row_buf[(i + 3u)] = w3;
        __asm__ volatile(
            "" ::
                : "memory"); // GCC がフラッシュ上の memcpy へ置換するのを防ぐ
    }
    const uint8_t *rb = (const uint8_t *)row_buf;
    unsigned x = 0;
    for (unsigned k = 0; (k < wrap_n);
         (k++)) { // 循環する所（CD / mplay / vgmplay のスペクトログラム）
        const unsigned x0 = wrap[k].x, ww = wrap[k].w;
        unsigned src = ((x0 + wrap[k].off));
        for (; (x < x0); (x++))
            d[x] = p[rb[x]];
        for (unsigned j = 0; (j < ww); (j++)) {
            d[(x0 + j)] = p[rb[src]];
            if (((++src) >= (x0 + ww)))
                src = x0;
        }
        x = ((x0 + ww));
    }
    for (; (x < w); (x++))
        d[x] = p[rb[x]];
}
