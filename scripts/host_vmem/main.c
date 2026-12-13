// src/mem/vmem.c をホストでそのままコンパイルして、乱数の確保・解放を繰り返して検査する。
// scripts/test_vmem.py から使う。
#include <stdio.h>
#include <stdlib.h>
#include "../../src/mem/vmem.c"
#include "../../src/mem/appmem.c"
// 2026-10-04: アリーナは arena_t にまとまった。試験は SRAM 側のアリーナの内部を直接見る
#define a_base    (ar_sram.a_base)
#define fixed_low (ar_sram.fixed_low)
#define seg       (ar_sram.seg)
#define nseg      (ar_sram.nseg)

#define ARENA (256u * 1024u)
static uint8_t arena[ARENA + 4096] __attribute__((aligned(4096)));
static uint32_t rs = 1;
static uint32_t rnd(void) { rs = rs * 1103515245u + 12345u; return rs >> 8; }

typedef struct { uint8_t *p; size_t n; uint8_t fill; bool fixed; } blk_t;
static blk_t blk[64];
static unsigned nb;
static unsigned errors;
#define FAIL(...) do { printf("NG: " __VA_ARGS__); printf("\n"); errors++; } while (0)

static void cmp_moved(void *p, void *user) { *(void **)user = p; }

static void check_bytes(const char *what, const uint8_t *p, size_t n, uint8_t v) {
    for (size_t i = 0; i < n; i++)
        if (p[i] != v) { FAIL("%s: byte %u is 0x%02x, want 0x%02x", what, (unsigned)i, p[i], v); return; }
}

static void check_all(const char *when) {
    // 区画が [a_base, fixed_low) を隙間なく覆う
    uintptr_t at = a_base;
    for (unsigned i = 0; i < nseg; i++) {
        if (seg[i].start != at) FAIL("%s: gap/overlap at seg %u", when, i);
        at = seg[i].start + seg[i].size;
        if (i && !seg[i].name && !seg[i - 1].name) FAIL("%s: two free segs not merged at %u", when, i);
    }
    if (at != fixed_low) FAIL("%s: segs end at %lx, fixed_low %lx", when, (unsigned long)at, (unsigned long)fixed_low);
    for (unsigned k = 0; k < nb; k++) {
        for (size_t j = 0; j < blk[k].n; j++)
            if (blk[k].p[j] != blk[k].fill) { FAIL("%s: data broken in block %u", when, k); break; }
    }
    if (!vmem_check()) FAIL("%s: guard broken", when);
}

int main(void) {
    vmem_init((uintptr_t)arena + 8, (uintptr_t)arena + ARENA);   // わざと 32B に揃っていない先頭
    if (a_base & 31) FAIL("base not aligned");
    // 固定を先に数個（大きな整列を含む）
    static const size_t fsz[] = { 4096, 24576, 1024 };
    static const size_t fal[] = { 4096, 128, 128 };
    for (unsigned i = 0; i < 3; i++) {
        uint8_t *p = vmem_alloc(fsz[i], fal[i], VMEM_FIXED, "fixed");
        if (!p || ((uintptr_t)p & (fal[i] - 1))) FAIL("fixed %u align/alloc", i);
        memset(p, 0x10 + i, fsz[i]);
        blk[nb++] = (blk_t){ p, fsz[i], (uint8_t)(0x10 + i), true };
    }
    const size_t fixed_waste = (uintptr_t)arena + ARENA - fixed_low - (4096 + 24576 + 1024 + 3 * GUARD_BYTES);  // 見張りの語ぶんは無駄に数えない
    // 最初の 4KB 整列のブロックは、4KB 境界の末尾にぴったり載る（.bss の先頭の崖が出ない理由）。
    // 2つ目以降は、見張りの語（ブロックの下の4B）のぶん整列の余りが出る（1個あたり最大で 整列-4 B）
    printf("fixed: 3 blocks, first at top-%u, alignment waste %u B\n",
           (unsigned)((uintptr_t)arena + ARENA - (uintptr_t)blk[0].p), (unsigned)fixed_waste);
    if ((uintptr_t)blk[0].p != (uintptr_t)arena + ARENA - 4096) FAIL("the 4KB block is not at the top");
    if (fixed_waste >= 128 + 128) FAIL("too much alignment waste on the fixed side");
    check_all("after fixed");
    const size_t free0 = vmem_free_total();

    unsigned allocs = 0, frees = 0, fails = 0;
    for (unsigned it = 0; it < 20000; it++) {
        if (nb < 14 && (rnd() % 3) != 0) {      // 実際の使い方（同時に十数個）に近づける
            const size_t n = 1 + rnd() % 30000;
            const size_t al = (size_t)1 << (rnd() % 7 + 2);   // 4..256
            uint8_t *p = vmem_alloc(n, al, (rnd() % 4) == 0 ? VMEM_PLANE_HIGH : VMEM_PLANE, "plane");   // 上の端から取るものも混ぜる（2026-10-24）
            if (!p) { fails++; continue; }
            if ((uintptr_t)p & (al - 1)) FAIL("plane align");
            if ((uintptr_t)p < a_base || (uintptr_t)p + n > fixed_low) FAIL("plane out of range");
            const uint8_t f = (uint8_t)rnd();
            memset(p, f, n);
            blk[nb++] = (blk_t){ p, n, f, false };
            allocs++;
        } else {
            unsigned k = rnd() % nb;
            if (blk[k].fixed) continue;
            if (!vmem_free(blk[k].p)) FAIL("free returned false");
            blk[k] = blk[--nb];
            frees++;
        }
        if ((it & 255) == 0) check_all("loop");
        if (errors > 10) break;
    }
    // 面を全部返す -> 空きは元どおり1区画
    for (unsigned k = 0; k < nb; ) { if (!blk[k].fixed) { vmem_free(blk[k].p); blk[k] = blk[--nb]; } else k++; }
    check_all("after freeing all");
    if (nseg != 1 || seg[0].name || vmem_free_total() != free0) FAIL("not back to a single free block");
    // 上の端から取る（VMEM_PLANE_HIGH、2026-10-24）: 小さいものを上に取れば、下の大きな空きは区切られない。
    // 実機の形: テキスト面（約 52KB）を下に開いたまま外部実行ファイルのタスクの記録を取り、テキスト面を閉じたあと 64KB を 2 つ取る
    {
        uint8_t *text = vmem_alloc(53100, 4, VMEM_PLANE, "text");
        uint8_t *rec = vmem_alloc(300, 8, VMEM_PLANE_HIGH, "task record");
        if (!text || !rec) FAIL("high: allocation failed");
        else {
            if ((uint8_t *)fixed_low - (rec + 300 + GUARD_BYTES) >= 8 || rec < text + 53100) FAIL("high: the record is not at the top of the free space");   // 整列（8）の余りまで
            vmem_free(text);
            uint8_t *b1 = vmem_alloc(65028, 32, VMEM_PLANE, "bitmap"), *b2 = vmem_alloc(64000, 32, VMEM_PLANE, "back");
            if (!b1 || !b2) FAIL("high: the low free space was split (two 64KB blocks do not fit)");
            if (b1) vmem_free(b1);
            if (b2) vmem_free(b2);
            vmem_free(rec);
            check_all("after the high test");
            if (nseg != 1 || vmem_free_total() != free0) FAIL("high: not back to a single free block");
            printf("high: a small block at the top keeps the low free space whole\n");
        }
    }
    // realloc（SRAM 側。見張りの語を含む経路も確かめる）
    {
        uint8_t *rl = vmem_alloc(1000, 8, VMEM_PLANE, "realloc low");
        if (!rl) FAIL("realloc low: allocation");
        else {
            memset(rl, 0x44, 1000);
            uint8_t *r2 = vmem_realloc(rl, 2000);
            if (!r2 || r2 != rl || vmem_block_size(r2) != 2000) FAIL("realloc low: grow in place");
            else check_bytes("realloc low grow", r2, 1000, 0x44);
            r2 = vmem_realloc(r2, 500);
            if (!r2 || vmem_block_size(r2) != 500) FAIL("realloc low: shrink");
            else check_bytes("realloc low shrink", r2, 500, 0x44);
            vmem_free(r2);
        }
        uint8_t *rh = vmem_alloc(1000, 8, VMEM_PLANE_HIGH, "realloc high");
        if (!rh) FAIL("realloc high: allocation");
        else {
            memset(rh, 0x55, 1000);
            uint8_t *r2 = vmem_realloc(rh, 2000);
            if (r2) FAIL("realloc high: grow was allowed");
            else {
                if (vmem_block_size(rh) != 1000) FAIL("realloc high: failed grow changed the size");
                check_bytes("realloc high: failed grow", rh, 1000, 0x55);
            }
            r2 = vmem_realloc(rh, 500);
            if (!r2 || vmem_block_size(r2) != 500) FAIL("realloc high: shrink");
            else check_bytes("realloc high shrink", r2, 500, 0x55);
            vmem_free(r2 ? r2 : rh);
        }
        if (vmem_free_total() != free0) FAIL("realloc: free total did not return");
        printf("realloc: SRAM low/high grow/shrink, free %u B, errors %u\n", (unsigned)vmem_free_total(), errors);
    }
    // 見張りの語を壊すと見つける
    uint8_t *p = vmem_alloc(100, 4, VMEM_PLANE, "victim");
    p[100] ^= 0xFF;                                   // 末尾の見張りの語を1バイト壊す（面）
    if (vmem_check()) FAIL("guard corruption not detected");
    p[100] ^= 0xFF;
    vmem_free(p);
    // 固定の見張りの語（ブロックの下）を壊しても見つける
    uint8_t *f0 = blk[0].p;
    f0[-1] ^= 0xFF;
    if (vmem_check()) FAIL("fixed guard corruption not detected");
    f0[-1] ^= 0xFF;
    // 大きすぎる要求は NULL
    if (vmem_alloc(ARENA, 4, VMEM_PLANE, "huge")) FAIL("huge allocation succeeded");
    printf("plane: %u allocs, %u frees, %u refused (full), errors %u\n", allocs, frees, fails, errors);

    // ---- PSRAM 側のアリーナ（P6）: 別の領域で同じ API が動き、見張りの語を書かず、SRAM 側と干渉しない ----
    {
        static uint8_t ps[64u * 1024u] __attribute__((aligned(4096)));
        memset(ps, 0x5A, sizeof ps);
        const size_t sram_free = vmem_free_total();
        pmem_init((uintptr_t)ps, (uintptr_t)ps + sizeof ps);
        uint8_t *fb = pmem_alloc(30000, 32, VMEM_FIXED, "fb");          // 固定は上から
        uint8_t *cd = pmem_alloc(20000, 32, VMEM_PLANE, "cd");          // 面は下から
        if (!fb || !cd) FAIL("pmem allocation failed");
        else {
            if (fb + 30000 > ps + sizeof ps || cd < ps) FAIL("pmem block out of range");
            if (cd + 20000 > fb) FAIL("pmem blocks overlap");
            // 見張りの語を書いていない: 確保の前後は元のまま
            if (cd[20000] != 0x5A || fb[-1] != 0x5A) FAIL("pmem wrote a guard word");
            if (!pmem_free(cd)) FAIL("pmem free failed");
            if (pmem_alloc(sizeof ps, 4, VMEM_PLANE, "huge")) FAIL("pmem huge allocation succeeded");
            if (pmem_free_largest() < 20000) FAIL("pmem free space not merged back");
        }
        // 端数の大きさ・4 B 境界を頼んでも、隣と 8 B の行を分け合わない
        {
            uint8_t *q[6] = {0};
            static const unsigned sz[6] = {1, 13, 4100, 20, 7, 1435};
            for (unsigned k = 0; k < 6; k++) {
                q[k] = pmem_alloc(sz[k], 4, (k & 1) ? VMEM_PLANE_HIGH : VMEM_PLANE, "line");
                if (!q[k] || ((uintptr_t)q[k] & 7)) FAIL("pmem block is not on a cache line");
                if (pmem_block_size(q[k]) & 7) FAIL("pmem block size is not whole cache lines");
            }
            q[4] = pmem_realloc(q[4], 29);
            if (!q[4] || ((uintptr_t)q[4] & 7) || (pmem_block_size(q[4]) & 7)) FAIL("pmem realloc broke the cache line rule");
            for (unsigned k = 0; k < 6; k++) pmem_free(q[k]);
        }
        if (vmem_free_total() != sram_free) FAIL("pmem changed the SRAM arena");
        printf("pmem: fixed at +%u, plane at +%u, free %u B, errors %u\n",
               (unsigned)(fb ? fb - ps : 0), (unsigned)(cd ? cd - ps : 0), (unsigned)pmem_free_total(), errors);
    }
    // ---- PSRAM のヒープ: 低位/高位の選択とサイズ変更（2026-10-29）----
    {
        static uint8_t hp[64u * 1024u] __attribute__((aligned(4096)));
        pmem_init((uintptr_t)hp, (uintptr_t)hp + sizeof hp);
        const size_t h0 = pmem_free_total();
        uint8_t *lo = pmem_alloc(8192, 32, VMEM_HEAP_LOW, "heap low");
        uint8_t *hi = pmem_alloc(4096, 32, VMEM_HEAP_HIGH, "heap high");
        if (!lo || !hi) FAIL("heap: allocation failed");
        else {
            if (lo != hp) FAIL("heap: low is not at the bottom");
            if ((uintptr_t)hi + 4096u != (uintptr_t)hp + sizeof hp) FAIL("heap: high is not at the top");
            if (pmem_block_size(lo) != 8192 || pmem_block_size(hi) != 4096) FAIL("heap: initial size");
            memset(lo, 0x11, 8192); memset(hi, 0x22, 4096);

            uint8_t *lo2 = pmem_realloc(lo, 12000);
            if (!lo2 || lo2 != lo || pmem_block_size(lo2) != 12000) FAIL("heap: low grow in place");
            else check_bytes("heap: low grow", lo2, 8192, 0x11);

            uint8_t *hi2 = hi ? pmem_realloc(hi, 8000) : NULL;
            if (hi2) FAIL("heap: high grow was allowed");
            else {
                if (pmem_block_size(hi) != 4096) FAIL("heap: failed high grow changed the size");
                check_bytes("heap: failed high grow", hi, 4096, 0x22);
            }

            uint8_t *lo3 = lo2 ? pmem_realloc(lo2, 5000) : NULL;
            if (!lo3 || lo3 != lo2 || pmem_block_size(lo3) != 5000) FAIL("heap: low shrink");
            else check_bytes("heap: low shrink", lo3, 5000, 0x11);

            uint8_t *hi3 = pmem_realloc(hi, 3000);
            if (!hi3 || hi3 != hi || pmem_block_size(hi3) != 3000) FAIL("heap: high shrink");
            else check_bytes("heap: high shrink", hi3, 3000, 0x22);

            uint8_t *block = pmem_alloc(100, 4, VMEM_HEAP_LOW, "block");
            if (!block) FAIL("heap: blocker allocation failed");
            else {
                memset(block, 0x33, 100);
                uint8_t *lo4 = lo3 ? pmem_realloc(lo3, 20000) : NULL;
                if (!lo4 || lo4 == lo3) FAIL("heap: low move did not move");
                else {
                    if (pmem_block_size(lo4) != 20000) FAIL("heap: low move size");
                    check_bytes("heap: low move", lo4, 5000, 0x11);
                    if ((uintptr_t)lo4 < (uintptr_t)hp || (uintptr_t)lo4 + 20000u > (uintptr_t)hp + sizeof hp)
                        FAIL("heap: low move range");
                    pmem_free(lo4);
                }
                if (!lo4 && lo3) pmem_free(lo3);       // 移せなかったときは古いブロックが残る
                // 入りきらない拡大: NULL を返し、元のブロックと中身はそのまま
                if (pmem_realloc(block, sizeof hp)) FAIL("heap: oversized realloc succeeded");
                else if (pmem_block_size(block) != 104) FAIL("heap: failed realloc changed the size");
                else check_bytes("heap: failed realloc data", block, 100, 0x33);
                pmem_free(block);
            }
            if (hi3) pmem_free(hi3);
            if (pmem_free_total() != h0) FAIL("heap: free total did not return to the start (%u != %u)", (unsigned)pmem_free_total(), (unsigned)h0);
            printf("heap: low/high placement, grow/shrink/move, free %u B, errors %u\n",
                   (unsigned)pmem_free_total(), errors);
        }
    }
    // ---- 言語インスタンス 2 つ: 可変ヒープは低位、固定バッファは高位（2026-10-29）----
    {
        static uint8_t li[2u * 1024u * 1024u] __attribute__((aligned(4096)));
        pmem_init((uintptr_t)li, (uintptr_t)li + sizeof li);
        const size_t l0 = pmem_free_total();
        uint8_t *fb = pmem_alloc(600000, 32, VMEM_HEAP_HIGH, "instance fb");
        uint8_t *heap[2] = { 0 }, *stack[2] = { 0 }, *term[2] = { 0 };
        for (unsigned i = 0; i < 2; i++) {
            heap[i] = pmem_alloc(256u * 1024u, 8, VMEM_HEAP_LOW, "instance heap");
            stack[i] = pmem_alloc(32u * 1024u, 8, VMEM_HEAP_HIGH, "instance stack");
            term[i] = pmem_alloc(13552, 4, VMEM_HEAP_HIGH, "instance terminal");
            if (!heap[i] || !stack[i] || !term[i]) FAIL("instances: allocation failed");
            else {
                memset(heap[i], 0x10 + i, 256u * 1024u);
                memset(stack[i], 0x20 + i, 32u * 1024u);
                memset(term[i], 0x30 + i, 13552);
            }
        }
        if (fb && heap[0] && heap[1] && stack[0] && term[0]) {
            if (heap[0] != li || heap[1] <= heap[0]) FAIL("instances: heaps are not low/contiguous");
            const uintptr_t low_end = (uintptr_t)heap[1] + 256u * 1024u;
            if ((uintptr_t)stack[0] < low_end || (uintptr_t)stack[1] < low_end ||
                (uintptr_t)term[0] < low_end || (uintptr_t)term[1] < low_end) FAIL("instances: fixed buffers are not high");
            // 可変ヒープだけを広げる。後ろに別インスタンスのヒープがあるので、新しい低位ブロックへ移る。
            uint8_t *h0 = pmem_realloc(heap[0], 384u * 1024u);
            if (!h0 || h0 == heap[0] || pmem_block_size(h0) != 384u * 1024u) FAIL("instances: heap grow");
            else { check_bytes("instances: heap grow", h0, 256u * 1024u, 0x10); heap[0] = h0; }
            // 高位の固定バッファは縮小だけできる
            uint8_t *st = pmem_realloc(stack[1], 30000);
            if (!st || st != stack[1] || pmem_block_size(st) != 30000) FAIL("instances: high shrink");
            else check_bytes("instances: high shrink", st, 30000, 0x21);
        }
        for (unsigned i = 0; i < 2; i++) { if (heap[i]) pmem_free(heap[i]); if (stack[i]) pmem_free(stack[i]); if (term[i]) pmem_free(term[i]); }
        if (fb) pmem_free(fb);
        if (pmem_free_total() != l0) FAIL("instances: free total did not return");
        printf("instances: 2 x (low heap + high fixed buffers), free %u B, errors %u\n", (unsigned)pmem_free_total(), errors);
    }
    // ---- 固定は起動時だけ: 高位ブロックが fixed_low の直下にあると、後からの固定確保は失敗する（2026-10-29）----
    {
        static uint8_t lf[64u * 1024u] __attribute__((aligned(4096)));
        pmem_init((uintptr_t)lf, (uintptr_t)lf + sizeof lf);
        const size_t f0 = pmem_free_total();
        uint8_t *top = pmem_alloc(4096, 32, VMEM_HEAP_HIGH, "top high");
        if (!top) FAIL("late fixed: high allocation");
        else {
            if (pmem_alloc(100, 8, VMEM_FIXED, "late fixed")) FAIL("late fixed: fixed allocation after a high block succeeded");
            uint8_t *late = pmem_alloc(100, 8, VMEM_HEAP_HIGH, "late high");
            if (!late) FAIL("late fixed: high allocation after a high block failed");
            else {
                if ((uintptr_t)late + 100u > (uintptr_t)top) FAIL("late fixed: late high overlaps the top block");
                pmem_free(late);
            }
            pmem_free(top);
        }
        if (pmem_free_total() != f0) FAIL("late fixed: free total did not return");
        printf("late fixed: fixed is boot-only; late state uses high, free %u B, errors %u\n",
               (unsigned)pmem_free_total(), errors);
    }
    // ---- アプリの作業領域（appmem、2026-10-04）----
    {
        static uint8_t sr[32u * 1024u] __attribute__((aligned(4096)));
        static uint8_t ps[64u * 1024u] __attribute__((aligned(4096)));
        vmem_init((uintptr_t)sr, (uintptr_t)sr + sizeof sr);
        pmem_init((uintptr_t)ps, (uintptr_t)ps + sizeof ps);
        const size_t s0 = vmem_free_total(), p0 = pmem_free_total();
        uint8_t *a = app_alloc(1000, 4, "a"), *b = app_alloc(3000, 32, "b");
        uint8_t *c = app_alloc_psram(20000, 32, "c");
        if (!a || !b || !c) FAIL("app_alloc failed");
        if (((uintptr_t)b & 31u) || ((uintptr_t)c & 31u)) FAIL("app_alloc alignment");
        if (!(a >= sr && a < sr + sizeof sr) || !(c >= ps && c < ps + sizeof ps)) FAIL("app_alloc from the wrong arena");
        if (app_mem_count() != 3 || app_mem_bytes(false) != 4000 || app_mem_bytes(true) != 20000) FAIL("app_mem bookkeeping");
        // 【2026-11-06】取った側と違う関数で返しても、記録どおりの所へ返す（SRAM が細いと PSRAM から取る作業場を app_free で返す呼び手がある）
        if (!app_free_psram(a)) FAIL("app_free_psram did not return an SRAM block to SRAM");
        if (app_free((void *)(sr + 8))) FAIL("app_free accepted a block the app does not hold");
        if (!app_free(b)) FAIL("app_free failed");
        if (app_mem_count() != 1) FAIL("app_mem_count after free");
        if (vmem_free_total() != s0) FAIL("SRAM blocks were not returned to SRAM");
        if (app_free_all() != 1 || app_mem_count() != 0) FAIL("app_free_all");
        if (vmem_free_total() != s0 || pmem_free_total() != p0) FAIL("app blocks were not returned to the arenas");
        // 記録の上限（APPMEM_MAX、2026-11-03 に 96）を超えたら NULL
        void *many[APPMEM_MAX + 1]; unsigned got = 0;
        for (unsigned i = 0; i <= APPMEM_MAX; i++) { many[i] = app_alloc(16, 4, "m"); if (many[i]) got++; }
        if (got != APPMEM_MAX) FAIL("app_alloc limit: got %u, want %u", got, (unsigned)APPMEM_MAX);
        app_free_all();
        if (vmem_free_total() != s0) FAIL("app_free_all after the limit test");
        printf("appmem: alloc/free/free_all/limit, errors %u\n", errors);
    }
    // ---- SRAM コンパクション（2026-11-03）----
    {
        static uint8_t sr[32u * 1024u] __attribute__((aligned(4096)));
        static uint8_t ps[64u * 1024u] __attribute__((aligned(4096)));
        vmem_init((uintptr_t)sr, (uintptr_t)sr + sizeof sr);
        pmem_init((uintptr_t)ps, (uintptr_t)ps + sizeof ps);
        uint8_t *a = vmem_alloc(1024, 4, VMEM_PLANE, "cmp a");
        uint8_t *b = vmem_alloc(512, 4, VMEM_PLANE, "cmp b");
        uint8_t *c = vmem_alloc(1024, 4, VMEM_PLANE, "cmp c");
        uint8_t *d = vmem_alloc(1024, 4, VMEM_PLANE, "cmp d");
        uint8_t *e = vmem_alloc(28u * 1024u, 4, VMEM_PLANE, "cmp e");
        if (!a || !b || !c || !d || !e) FAIL("compaction: setup allocation");
        memset(b, 0x5A, 512);
        vmem_free(a);
        vmem_free(c);
        static void *moved_p;
        moved_p = b;
        if (!vmem_move_register(b, cmp_moved, &moved_p)) FAIL("compaction: register");
        const size_t before = vmem_free_largest();
        if (before >= 1800u) FAIL("compaction: setup largest free too large (%u)", (unsigned)before);
        if (!vmem_compact_request(1800u)) FAIL("compaction: request failed");
        if (moved_p == b) FAIL("compaction: block did not move");
        for (unsigned i = 0; i < 512u; i++) if (((uint8_t *)moved_p)[i] != 0x5A) { FAIL("compaction: data changed at %u", i); break; }
        if (vmem_free_largest() < 1800u) FAIL("compaction: largest free after = %u", (unsigned)vmem_free_largest());
        if (vmem_compact_state() != VMEM_CMP_IDLE) FAIL("compaction: state did not return to idle");
        if (!vmem_move_unregister(moved_p)) FAIL("compaction: unregister moved block");
        vmem_free(moved_p);
        vmem_free(d);
        vmem_free(e);
        printf("compaction: moved one block, free largest %u B, errors %u\n", (unsigned)vmem_free_largest(), errors);
    }
    // ---- 2 ブロックを続けて詰める ----
    {
        static uint8_t sr[32u * 1024u] __attribute__((aligned(4096)));
        static uint8_t ps[64u * 1024u] __attribute__((aligned(4096)));
        vmem_init((uintptr_t)sr, (uintptr_t)sr + sizeof sr);
        pmem_init((uintptr_t)ps, (uintptr_t)ps + sizeof ps);
        uint8_t *g1 = vmem_alloc(1024, 4, VMEM_PLANE, "g1");
        uint8_t *b1 = vmem_alloc(512, 4, VMEM_PLANE, "b1");
        uint8_t *g2 = vmem_alloc(1024, 4, VMEM_PLANE, "g2");
        uint8_t *b2 = vmem_alloc(512, 4, VMEM_PLANE, "b2");
        uint8_t *f = vmem_alloc(1024, 4, VMEM_PLANE, "f");
        uint8_t *e = vmem_alloc(26u * 1024u, 4, VMEM_PLANE, "e");
        if (!g1 || !b1 || !g2 || !b2 || !f || !e) FAIL("compaction 2: setup allocation");
        memset(b1, 0xA1, 512);
        memset(b2, 0xB2, 512);
        vmem_free(g1); vmem_free(g2); vmem_free(f);
        static void *p1, *p2;
        p1 = b1; p2 = b2;
        if (!vmem_move_register(b1, cmp_moved, &p1) || !vmem_move_register(b2, cmp_moved, &p2)) FAIL("compaction 2: register");
        if (!vmem_compact_request(2800u)) FAIL("compaction 2: request failed");
        if (p1 == b1 || p2 == b2) FAIL("compaction 2: a block did not move");
        for (unsigned i = 0; i < 512u; i++) {
            if (((uint8_t *)p1)[i] != 0xA1) { FAIL("compaction 2: b1 data at %u", i); break; }
            if (((uint8_t *)p2)[i] != 0xB2) { FAIL("compaction 2: b2 data at %u", i); break; }
        }
        if (vmem_free_largest() < 2800u) FAIL("compaction 2: largest free after = %u", (unsigned)vmem_free_largest());
        vmem_move_unregister(p1); vmem_move_unregister(p2);
        vmem_free(p1); vmem_free(p2); vmem_free(e);
        printf("compaction 2: moved two blocks, free largest %u B, errors %u\n", (unsigned)vmem_free_largest(), errors);
    }
    // ---- 続いた 3 ブロックを、両側の空きへ詰める（間に空きが無い列）----
    {
        static uint8_t sr[32u * 1024u] __attribute__((aligned(4096)));
        static uint8_t ps[64u * 1024u] __attribute__((aligned(4096)));
        vmem_init((uintptr_t)sr, (uintptr_t)sr + sizeof sr);
        pmem_init((uintptr_t)ps, (uintptr_t)ps + sizeof ps);
        uint8_t *a  = vmem_alloc(1024, 4, VMEM_PLANE, "r a");
        uint8_t *b1 = vmem_alloc(512, 4, VMEM_PLANE, "r b1");
        uint8_t *b2 = vmem_alloc(512, 4, VMEM_PLANE, "r b2");
        uint8_t *b3 = vmem_alloc(512, 4, VMEM_PLANE, "r b3");
        uint8_t *c  = vmem_alloc(1024, 4, VMEM_PLANE, "r c");
        uint8_t *e  = vmem_alloc(27u * 1024u + 512u, 4, VMEM_PLANE, "r e");
        if (!a || !b1 || !b2 || !b3 || !c || !e) FAIL("compaction run: setup allocation");
        memset(b1, 0xA1, 512); memset(b2, 0xB2, 512); memset(b3, 0xC3, 512);
        vmem_free(a); vmem_free(c);
        static void *p1, *p2, *p3;
        p1 = b1; p2 = b2; p3 = b3;
        if (!vmem_move_register(b1, cmp_moved, &p1) ||
            !vmem_move_register(b2, cmp_moved, &p2) ||
            !vmem_move_register(b3, cmp_moved, &p3)) FAIL("compaction run: register");
        if (vmem_free_largest() >= 2000u) FAIL("compaction run: setup largest free = %u", (unsigned)vmem_free_largest());
        if (!vmem_compact_request(2000u)) FAIL("compaction run: request failed");
        if (p1 == b1 || p2 == b2 || p3 == b3) FAIL("compaction run: not all blocks moved");
        for (unsigned i = 0; i < 512u; i++) {
            if (((uint8_t *)p1)[i] != 0xA1) { FAIL("compaction run: b1 at %u", i); break; }
            if (((uint8_t *)p2)[i] != 0xB2) { FAIL("compaction run: b2 at %u", i); break; }
            if (((uint8_t *)p3)[i] != 0xC3) { FAIL("compaction run: b3 at %u", i); break; }
        }
        if (vmem_free_largest() < 2000u) FAIL("compaction run: largest free after = %u", (unsigned)vmem_free_largest());
        vmem_move_unregister(p1); vmem_move_unregister(p2); vmem_move_unregister(p3);
        vmem_free(p1); vmem_free(p2); vmem_free(p3); vmem_free(e);
        printf("compaction run: moved three contiguous blocks, free largest %u B, errors %u\n",
               (unsigned)vmem_free_largest(), errors);
    }
    {   // 貸せる区画（2026-11-13、VGM の合成のオーバーレイ）: 新しいアリーナの先頭 48KB を貸せる区画にする
        vmem_init((uintptr_t)arena, (uintptr_t)arena + 128u * 1024u);
        const uintptr_t lo = (uintptr_t)arena, hi = lo + 48u * 1024u;
        if (!vmem_lend_setup(0, lo, hi, "lend0") || vmem_lend_state(0) != 1u) FAIL("lend: setup");
        const uintptr_t lo1 = vmem_lend_end(0), hi1 = lo1 + 8u * 1024u;          // 2 つ目（OPL に当たる）を本体のすぐ後ろに
        if (!vmem_lend_setup(1, lo1, hi1, "lend1") || vmem_lend_state(1) != 1u) FAIL("lend: setup 1");
        const size_t f0 = vmem_free_total();
        if (f0 >= 72u * 1024u) FAIL("lend: the lendable area is counted as free (%u)", (unsigned)f0);
        void *a = vmem_alloc(32u * 1024u, 4, VMEM_PLANE, "lend a");          // 空きに入る: 貸さない
        if (!a || (uintptr_t)a < vmem_lend_end(1) || vmem_lend_state(0) != 1u) FAIL("lend: a normal allocation used the lendable area");
        if (!vmem_lend_claim(0, "music") || vmem_lend_state(0) != 3u) FAIL("lend: claim while idle");
        void *b = vmem_alloc(60u * 1024u, 4, VMEM_PLANE, "lend b");          // 使っている間は貸さない
        if (b || vmem_lend_state(0) != 3u) FAIL("lend: lent while claimed");
        vmem_lend_release(0);
        if (vmem_lend_state(0) != 1u) FAIL("lend: release");
        vmem_free(a); a = NULL;
        void *c = vmem_alloc(76u * 1024u, 4, VMEM_PLANE, "lend c");          // 空き約 72KB に入らない: 後ろの区画（1）だけ貸して入る
        if (!c || vmem_lend_state(1) != 2u || vmem_lend_state(0) != 1u) FAIL("lend: did not lend only the last area (%u %u)", vmem_lend_state(0), vmem_lend_state(1));
        vmem_free(c);
        if (vmem_lend_state(1) != 1u) FAIL("lend: area 1 not back to idle");
        {   // 貸している間の小さい確保は、ほかに空きがあれば貸した範囲を避ける（2026-12-05: 起動バナーの間に貸し、
            // あとから LAN の受け場が貸した範囲の残りに入って、VGM が鳴らなくなった）
            const size_t room = vmem_free_largest();                             // 貸せる区画の外の空き（約 72KB）
            void *x = vmem_alloc(room - 4096u, 4, VMEM_PLANE, "lend fill");     // 外の空きを 4KB 弱だけ残す
            void *y = vmem_alloc(6u * 1024u, 4, VMEM_PLANE, "lend borrower");   // 入らない: 区画 1（8KB）を貸して入る
            if (!x || !y || vmem_lend_state(1) != 2u) FAIL("lend: setup of the small-allocation case (%u)", vmem_lend_state(1));
            void *sm = vmem_alloc(1024u, 4, VMEM_PLANE, "lend small");           // 外の 4KB 弱に入れる
            void *sh = vmem_alloc(1024u, 4, VMEM_PLANE_HIGH, "lend small high");
            if (!sm || !sh) FAIL("lend: small allocations while lent");
            if (((uintptr_t)sm >= lo1 && (uintptr_t)sm < hi1) || ((uintptr_t)sh >= lo1 && (uintptr_t)sh < hi1))
                FAIL("lend: a small allocation went into the lent area while other space was free");
            vmem_free(y);
            if (vmem_lend_state(1) != 1u) FAIL("lend: area 1 not back to idle after the borrower freed it");
            vmem_free(sm); vmem_free(sh); vmem_free(x);
        }
        b = vmem_alloc(100u * 1024u, 4, VMEM_PLANE, "lend b");               // 両方を貸して入る
        if (!b || vmem_lend_state(0) != 2u || vmem_lend_state(1) != 2u) FAIL("lend: did not lend both when full");
        if (vmem_lend_claim(0, "music")) FAIL("lend: claimed while the area is in use");
        vmem_free(b);
        if (vmem_lend_state(0) != 1u) FAIL("lend: not back to idle after the borrower freed it");
        void *big = vmem_alloc(200u * 1024u, 4, VMEM_PLANE, "lend big");   // 貸しても入らない: 貸せる区画のまま
        if (big || vmem_lend_state(0) != 1u) FAIL("lend: left lent after a failed allocation");
        if (!vmem_lend_claim(0, "music") || vmem_lend_state(0) != 3u) FAIL("lend: claim back after the borrower freed it");
        memset((void *)lo, 0x5A, hi - lo);                                     // 中身を書いても見張りは壊れない
        if (!vmem_check()) FAIL("lend: guard broken after writing the area");
        vmem_lend_release(0);
        if (vmem_free_total() != f0) FAIL("lend: free total did not return (%u, want %u)", (unsigned)vmem_free_total(), (unsigned)f0);
        printf("lend: idle / claim / lend when full / claim back, errors %u\n", errors);
    }
    {   // コンパクション安全点でのミューテックス保持時スキップとデッドロック防止（2026-11-23）
        mb_task_t t1 = { .owned = NULL, .name = "task1" };
        mb_mutex_t m1 = { .owner = &t1, .next_owned = NULL, .name = "test_mtx" };
        host_curr_task = &t1;
        vmem_compact_task_init();   // t1 を waiter に登録

        // ミューテックスを保持していない場合、cmp_state が WAIT / MOVE でなければスルー
        const uint32_t skips0 = vmem_compact_mutex_skips();
        vmem_compact_point();
        if (vmem_compact_mutex_skips() != skips0) FAIL("compact mutex: skip incremented when state idle");

        // ミューテックスを保持中に cmp_state が WAIT のとき、安全点をスキップすること
        cmp_state = VMEM_CMP_WAIT;
        t1.owned = &m1;   // ミューテックスを保持
        vmem_compact_point();
        if (vmem_compact_mutex_skips() != skips0 + 1u) FAIL("compact mutex: point not skipped while holding mutex");
        vmem_waiter_t *w = waiter_find(&t1);
        if (!w || w->acked) FAIL("compact mutex: task acked while holding mutex");

        // ミューテックス保持中に compact_request すると拒絶されること
        if (vmem_compact_request(1000u)) FAIL("compact mutex: request succeeded while caller holds mutex");

        // ミューテックスを解放
        t1.owned = NULL;
        cmp_state = VMEM_CMP_IDLE;
        host_curr_task = NULL;
        printf("compact mutex: holding mutex skips safe point and refuses request, errors %u\n", errors);
    }
    return errors ? 1 : 0;
}
