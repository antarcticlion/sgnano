// アプリの作業領域。説明は appmem.h。
#include "mem/appmem.h"
#include "mem/vmem.h"

#include <stdio.h>
#include <string.h>

// アプリが取ったものの記録（返し忘れの掃除と一覧のため）。アリーナ側の区画の上限（MAX_SEG）より小さくする。
// 【2026-10-09】16 -> 32: ファイラーのコピーで、一覧・下書き・exFAT のキャッシュ・ボリューム 2 つ・環・書き込みの作業領域で 20 を超えた
#define APPMEM_MAX 96
typedef struct {
    void *p;
    size_t bytes;
    const char *name;
    bool psram;
} app_blk_t;
static app_blk_t app_blk[APPMEM_MAX];

// 記録の表は、アリーナと同じロックの中で触る（2026-11-06 の精査で足した）。空きの欄を探してから確保して書くまでの間に
// 別のタスク（ファイラー・シェル・言語・SGX・CD のスペクトログラム）が入ると、同じ欄を 2 つが使った
static void *take_unlocked(size_t bytes, size_t align, const char *name,
                           bool psram, bool high);
static void *take(size_t bytes, size_t align, const char *name, bool psram,
                  bool high) {
    const bool held = vmem_lock_take();
    void *p = take_unlocked(bytes, align, name, psram, high);
    vmem_lock_give(held);
    return p;
}
static void *take_unlocked(size_t bytes, size_t align, const char *name,
                           bool psram, bool high) {
    unsigned slot = APPMEM_MAX;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++))
        if ((!app_blk[i].p)) {
            slot = i;
            break;
        }
    if ((slot == APPMEM_MAX)) {
        printf("[app] cannot allocate %s: the app already holds %u blocks\n",
               (name ? name : "?"), (unsigned)APPMEM_MAX);
        return NULL;
    }
    void *p =
        ((psram ? pmem_alloc(bytes, align,
                             (high ? VMEM_HEAP_HIGH : VMEM_HEAP_LOW), name)
                : vmem_alloc(bytes, align,
                             (high ? VMEM_PLANE_HIGH : VMEM_PLANE), name)));
    if ((!p))
        return NULL; // 理由は [mem] / [pmem] のログに出ている
    app_blk[slot] = (app_blk_t){p, bytes, ((name ? name : "?")), psram};
    return p;
}

static bool give_unlocked(void *p, bool psram);
static bool give(void *p, bool psram) {
    if ((!p))
        return true;
    const bool held = vmem_lock_take();
    const bool ok = give_unlocked(p, psram);
    vmem_lock_give(held);
    return ok;
}
static bool give_unlocked(void *p, bool psram) {
    if ((!p))
        return true;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++)) {
        if ((app_blk[i].p != p))
            continue;
        // 【2026-11-06】取った所と返す口が違っても、表の記録どおりに返す。SRAM が細いと PSRAM から取る作業場
        // （exFAT・NTFS の書き込み・fs の流し読み。積み残し 74）を、呼び手が app_free で返していて、断られて漏れていた
        // （NTFS への書き込みのたびに 44KB と表の欄 1 つ。ブロックストアの試しで見つけた）
        (void)psram;
        const bool ok = ((app_blk[i].psram ? pmem_free(p) : vmem_free(p)));
        app_blk[i] = (app_blk_t){0};
        return ok;
    }
    printf("[app] free of a block the app does not hold: %p\n", p);
    return false;
}

void *app_alloc(size_t bytes, size_t align, const char *name) {
    return take(bytes, align, name, false, false);
}
bool app_free(void *p) {
    return give(p, false);
}
void *app_alloc_high(size_t bytes, size_t align, const char *name) {
    return take(bytes, align, name, false, true);
}
__attribute__((weak)) bool app_sram_reclaim(void) {
    return false;
}
// SRAM のアリーナの最大の連続した空き（2026-11-05）。usbfat・fscore・exfat・ntfs が、作業場を SRAM に
// 取るか PSRAM へ逃がすかを決めるのに使う。フル構成では 32KB すら取れないことがある。
size_t app_sram_largest(void) {
    return vmem_free_largest();
}
void *app_alloc_psram(size_t bytes, size_t align, const char *name) {
    return take(bytes, align, name, true, false);
}
void *app_alloc_psram_high(size_t bytes, size_t align, const char *name) {
    return take(bytes, align, name, true, true);
}
void *app_alloc_psram_any(size_t bytes, size_t align, const char *name) {
    void *p = app_alloc_psram_high(bytes, align, name);
    return ((p ? p : app_alloc_psram(bytes, align, name)));
}
bool app_free_psram(void *p) {
    return give(p, true);
}

// コンパクションが動かしたブロックの記録を直す（コンパクションのタスクがアリーナのロックの中で呼ぶ。再入できる）
bool app_move(const void *old_p, void *new_p) {
    const bool held = vmem_lock_take();
    bool ok = false;
    for (unsigned i = 0; ((i < APPMEM_MAX) && (!ok)); (i++))
        if ((app_blk[i].p == old_p)) {
            app_blk[i].p = new_p;
            ok = true;
        }
    vmem_lock_give(held);
    return ok;
}

unsigned app_free_all(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++))
        if (app_blk[i].p) {
            give(app_blk[i].p, app_blk[i].psram);
            n++;
        }
    return n;
}

unsigned app_mem_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++))
        if (app_blk[i].p)
            n++;
    return n;
}

size_t app_mem_bytes(bool psram) {
    size_t n = 0;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++))
        if ((app_blk[i].p && (app_blk[i].psram == psram)))
            n += app_blk[i].bytes;
    return n;
}

// テスト用アプリのキーでしか動かない関数はフラッシュに置く（FB を表示しない場面だけ。2026-10-09、
// SRAM が足りずテスト用アプリのローレゾ面が開けなくなったため）
#define FLASH_COLD __attribute__((section(".text.flashcold.appmem"), noinline))

FLASH_COLD void app_mem_print(void) {
    printf("[app] work areas: %u blocks, SRAM %u B, PSRAM %u B\n",
           app_mem_count(), (unsigned)app_mem_bytes(false),
           (unsigned)app_mem_bytes(true));
    for (unsigned i = 0; (i < APPMEM_MAX); (i++))
        if (app_blk[i].p)
            printf("[app]  %s %p %7u B  %s\n",
                   (app_blk[i].psram ? "PSRAM" : "SRAM "), app_blk[i].p,
                   (unsigned)app_blk[i].bytes, app_blk[i].name);
}

FLASH_COLD uint32_t app_mem_walk(vmem_walk_entry_t *out, uint32_t max) {
    uint32_t total = 0;
    for (unsigned i = 0; (i < APPMEM_MAX); (i++)) {
        if ((!app_blk[i].p))
            continue;
        if ((out && (total < max))) {
            vmem_walk_entry_t *e = (&out[total]);
            memset(e, 0, sizeof *e);
            e->addr = (uint32_t)(uintptr_t)app_blk[i].p;
            e->size = (uint32_t)app_blk[i].bytes;
            e->kind = (uint16_t)(app_blk[i].psram ? 4u : 3u);
            snprintf(e->name, sizeof e->name, "%s",
                     (app_blk[i].name ? app_blk[i].name : "(app)"));
        }
        total++;
    }
    return total;
}
