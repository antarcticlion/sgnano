// ビットマップ面（2026-10-23、画面モード 7）。説明は bitmap8.h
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
    uint8_t vram
        [BM8_W *
         BM8_H]; // パレットは pal_sram（SRAM の写し）だけを使う（2026-11-10: 未読の pal2 1KB を削除）
    uint8_t *vram_nc; // vram の表示用（キャッシュ経由なら非キャッシュの別名）
    uint8_t *front;   // 表示している面（CPU が書く。vram か page）
    uint8_t *
        front_nc; // 表示（VGA）が読む面（キャッシュ経由なら非キャッシュの別名）
    uint8_t *page; // 2 枚目の面（NULL = 1 枚だけ）
    uint8_t *page_nc;
    bool page_psram, page_cached;
} bm8_t;
static bm8_t *B; // アリーナ（VMEM_PLANE）。足りなければ PSRAM
static bool B_psram, B_cached;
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

bool bm8_is_open(void) {
    return ((B != NULL));
}
uint8_t *bm8_vram(void) {
    return ((B ? B->front : NULL));
}

void bm8_set_cached_psram(bool on) {
    prefer_cached = on;
}

void bm8_flush(unsigned x, unsigned y, unsigned w, unsigned h) {
    if ((((!B) || (!B_cached)) || (!B->front)))
        return;
    if (((x >= BM8_W) || (y >= BM8_H)))
        return;
    if (((x + w) > BM8_W))
        w = ((BM8_W - x));
    if (((y + h) > BM8_H))
        h = ((BM8_H - y));
    for (unsigned r = 0; (r < h); (r++)) {
        const uintptr_t a = (((uintptr_t)((B->front + ((y + r) * BM8_W)) + x) &
                              (~(uintptr_t)31u)));
        const uintptr_t b =
            ((((uintptr_t)(((B->front + ((y + r) * BM8_W)) + x) + w) + 31u) &
              (~(uintptr_t)31u)));
        xip_cache_clean_range((a - XIP_BASE), (b - a));
    }
}

void bm8_flush_back(void) {
    if (((!B) || (!B->page)))
        return;
    const bool back_is_page = ((B->front == B->vram));
    const bool cached = ((back_is_page ? B->page_cached : B_cached));
    if ((!cached))
        return;
    const uint8_t *back = ((back_is_page ? B->page : B->vram));
    const uintptr_t a = (((uintptr_t)back & (~(uintptr_t)31u)));
    const uintptr_t b =
        ((((uintptr_t)(back + (BM8_W * BM8_H)) + 31u) & (~(uintptr_t)31u)));
    xip_cache_clean_range((a - XIP_BASE), (b - a));
}

void bm8_present_from(const uint8_t *src) {
    if (((!B) || (!src)))
        return;
    uint8_t *dst = ((B->front_nc ? B->front_nc : B->front));
    if (dst)
        memcpy(dst, src, (BM8_W * BM8_H));
}

uint8_t *bm8_back_page(void) {
    if ((!B))
        return NULL;
    if ((!B->page)) {
        // 2 枚目の面は音楽のオーバーレイ（56KB）を借りない（VGM/OPL2 と共存させる）
        vmem_lend_hold(true);
        B->page = vmem_alloc((BM8_W * BM8_H), 32, VMEM_PLANE, "bitmap page");
        vmem_lend_hold(false);
        if (B->page) {
            B->page_psram = false;
            B->page_cached = false;
        } else {
            void *p = pmem_alloc((BM8_W * BM8_H), 32, VMEM_PLANE,
                                 "bitmap page (PSRAM)");
            if (p) {
                B->page_psram = true;
                B->page_cached = B_cached;
                B->page = ((B_cached ? cached_ptr(p) : (uint8_t *)p));
            }
        }
        if ((!B->page))
            return NULL;
        B->page_nc = ((B->page_cached ? uncached_ptr(B->page) : B->page));
        memcpy(B->page, B->vram, (BM8_W * BM8_H)); // 最初は表示面と同じ中身
        if (B->page_cached) {
            const uintptr_t a = (uintptr_t)B->page, b = ((a + (BM8_W * BM8_H)));
            xip_cache_clean_range((a - XIP_BASE), (b - a));
        }
    }
    return (((B->front == B->vram) ? B->page : B->vram));
}

bool bm8_page_flip(void) {
    if (((!B) || (!B->page)))
        return false;
    B->front = (((B->front == B->vram) ? B->page : B->vram));
    B->front_nc = (((B->front == B->vram) ? B->vram_nc : B->page_nc));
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
    if (((!w) || (x >= BM8_W)))
        return;
    if ((w > (BM8_W - x)))
        w = ((BM8_W - x));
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

const char *bm8_open(void) {
    if (B)
        return NULL;
    bm8_wrap_clear();
    if ((!prefer_psram)) {
        // SGX_MODE_BM_CACHED（prefer_cached）では音楽オーバーレイ（56KB）を借りず、
        // 空いていなければキャッシュ付き PSRAM へ落とす（VGM/OPL2 再生と共存させる）
        if (prefer_cached)
            vmem_lend_hold(true);
        B = vmem_alloc(sizeof *B, 32, VMEM_PLANE, "bitmap 320x200x8");
        if (prefer_cached)
            vmem_lend_hold(false);
        if (B) {
            B_psram = false;
            B_cached = false;
        }
    }
    if ((!B)) { // SRAM が分断されて 64KB が取れないとき、または CD（下の prefer_psram）
        void *p =
            pmem_alloc(sizeof *B, 32, VMEM_PLANE, "bitmap 320x200x8 (PSRAM)");
        if ((!p))
            return "not enough memory for the 320x200 bitmap (64KB of SRAM)";
        B_psram = true;
        B_cached = prefer_cached;
        B = ((B_cached ? (bm8_t *)cached_ptr(p) : (bm8_t *)p));
        printf("[bm8] bitmap in PSRAM%s\n",
               (B_cached ? " (cached window, flushed by the app)"
                         : " (SRAM is left for the CD audio buffers)"));
    }
    prefer_psram = false;
    prefer_cached = false; // 1 回だけ
    B->vram_nc = ((B_cached ? uncached_ptr(B->vram) : B->vram));
    B->front = B->vram;
    B->front_nc = B->vram_nc;
    B->page = NULL;
    B->page_nc = NULL;
    B->page_psram = false;
    B->page_cached = false;
    memset(B->vram, 0, sizeof B->vram);
    if (B_cached) {
        const uintptr_t a = (uintptr_t)B->vram, b = ((a + sizeof B->vram));
        xip_cache_clean_range((a - XIP_BASE), (b - a));
    }
    bm8_palette_default();
    return NULL;
}

void bm8_set_prefer_psram(bool on) {
    prefer_psram = on;
}

const char *bm8_close(void) {
    if ((!B))
        return NULL;
    if (bm8_on)
        return "the bitmap is shown (turn it off first)";
    if (B->page) {
        if (B->page_psram)
            pmem_free((B->page_cached ? uncached_ptr(B->page) : B->page));
        else
            vmem_free(B->page);
    }
    // 条件式の型をそろえる（GCC 14 は uint8_t * と bm8_t * の混在を誤りにする。2026-11-19）
    if (B_psram)
        pmem_free((B_cached ? uncached_ptr(B) : (uint8_t *)B));
    else
        vmem_free(B);
    B = NULL;
    B_psram = ((B_cached = false));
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
    uint32_t *d = (uint32_t *)slot;
    if (((!b) || (y >= BM8_LINES))) {
        for (unsigned i = 0; (i < BM8_W); (i++))
            d[i] = 0u;
        return;
    }
    const uint8_t *s = ((b->front_nc + ((y >> 1) * BM8_W)));
    const uint32_t *p = pal_sram;
    if ((!wrap_n)) { // 普通の行（mode7.sgx）
        for (unsigned i = 0; (i < BM8_W); (i += 4u)) {
            const uint32_t w = (*(const uint32_t *)(s + i));
            d[i] = p[(w & 0xFFu)];
            d[(i + 1u)] = p[((w >> 8) & 0xFFu)];
            d[(i + 2u)] = p[((w >> 16) & 0xFFu)];
            d[(i + 3u)] = p[(w >> 24)];
        }
        return;
    }
    // 非キャッシュ PSRAM を 1 バイトずつ 320 回読むと VGA デッドライン（31.7us）を超えて
    // グリッチ（underrun / late_lines）が出るため、32bit で 1 行まとめて SRAM へ読んでから展開する
    uint32_t row_buf[BM8_W / 4u];
    const uint32_t *s32 = (const uint32_t *)s;
    for (unsigned i = 0; (i < (BM8_W / 4u)); (i += 4u)) {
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
        const unsigned x0 = wrap[k].x, w = wrap[k].w;
        unsigned src = ((x0 + wrap[k].off));
        for (; (x < x0); (x++))
            d[x] = p[rb[x]];
        for (unsigned j = 0; (j < w); (j++)) {
            d[(x0 + j)] = p[rb[src]];
            if (((++src) >= (x0 + w)))
                src = x0;
        }
        x = ((x0 + w));
    }
    for (; (x < BM8_W); (x++))
        d[x] = p[rb[x]];
}
