// 表示用メモリの動的配置（VRAM アロケータ）。仕様は SPEC_vram_alloc.md。
//
// 【つくり】
//   [base ............................................ limit)
//    ^ 面（VMEM_PLANE）は下から             固定（VMEM_FIXED）は上から ^
//    seg[0..nseg) が [base, fixed_low) を隙間なく覆う（空き / 使用中）。fixed_low より上は固定。
// 面の確保は先頭適合。整列の前の余りは空きの区画として残す。返したら前後の空きと結合する。
// 固定は fixed_low を下げるだけ（返さない）。fixed_low の直下の区画が空いていて足りるときだけ取れる。
//
// 確保の回数は全体で数十程度、しかも画面の切り替えのときだけなので、表は静的な配列で線形に探す。
//
// 【2026-10-04、P6】同じ仕組みで PSRAM も配る（pmem_*）。アリーナ1つぶんの状態を arena_t にまとめ、
// SRAM 用（vmem_*）と PSRAM 用（pmem_*）の2つを持つ。PSRAM 側は見張りの語を書かない
// （PSRAM への CPU の書き込みには時間帯の決まりがあるため。管理表は SRAM にある）。
#include "mem/vmem.h"

#include <stdio.h>
#include <string.h>

#ifndef SGNANO_HOST_TEST
#include "pico.h" // get_core_num
#include "rtos/m33beatos.h"
#include "psram/psram.h"
__attribute__((weak)) void vmem_compact_pump(void);
// アリーナの排他（2026-11-06 の精査で足した）。vmem_* / pmem_* は大域の A を付け替えてから区画の表を書き換えるので、
// core1 のタスクどうしが同時に入ると表が壊れるか、途中で A が入れ替わって別のアリーナを触る。いまは言語のタスク
// （Python のヒープを伸ばす・Ruby のファイル・SGX の psram_alloc）と、優先度の高いアプリ・ファイラーのタスクが
// どちらも呼ぶ。入口を 1 つの再入できるミューテックスで囲む（優先度の貸し出しあり）。core0・割り込みの中・
// 割り込みを止めた中・RTOS が始まる前は囲まない（core0 が呼ぶのは起動時の固定の確保だけ。mb_self() は core1 の
// いまのタスクを返すので、core0 から使ってはいけない）
static mb_mutex_t ar_mutex;
static bool ar_mutex_ready;
static bool ar_lock(void) {
    if ((!ar_mutex_ready))
        return false;
    uint32_t primask, ipsr;
    __asm volatile("mrs %0, primask" : "=r"(primask));
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    if (((((get_core_num() != 1u) || (!mb_self())) || (primask & 1u)) ||
         (ipsr & 0x1FFu)))
        return false;
    return ((mb_mutex_lock((&ar_mutex), MB_FOREVER) ==
             MB_OK)); // BASEPRI で止めた中なら MB_ERR_ISR で戻る（囲まない）
}
static void ar_unlock(bool held) {
    if (held)
        (void)mb_mutex_unlock((&ar_mutex));
}
static void ar_lock_init(void) {
    if ((!ar_mutex_ready)) {
        mb_mutex_init((&ar_mutex), "vmem");
        ar_mutex_ready = true;
    }
}
// 外からも同じロックを取る（appmem.c の記録の表。再入できるので、中で vmem_* / pmem_* を呼んでよい）
bool vmem_lock_take(void) {
    return ar_lock();
}
void vmem_lock_give(bool held) {
    ar_unlock(held);
}
#else
static bool ar_lock(void) {
    return false;
}
static void ar_unlock(bool held) {
    (void)held;
}
static void ar_lock_init(void) {
}
bool vmem_lock_take(void) {
    return false;
}
void vmem_lock_give(bool held) {
    (void)held;
}
struct mb_mutex {
    struct mb_task *owner;
    struct mb_mutex *next_owned;
    const char *name;
};
typedef struct mb_mutex mb_mutex_t;
struct mb_task {
    mb_mutex_t *owned;
    const char *name;
};
typedef struct mb_task mb_task_t;
static mb_task_t *host_curr_task;
static inline mb_task_t *mb_self(void) {
    return host_curr_task;
}
static inline int mb_kill(mb_task_t *t, int sig) {
    (void)t;
    (void)sig;
    return 0;
}
static inline int mb_signal(int sig, void (*h)(int)) {
    (void)sig;
    (void)h;
    return 0;
}
static inline void mb_sleep_us(int64_t us) {
    (void)us;
}
#define MB_SIGUSR1 10
#endif

#ifndef SGNANO_VMEM_GUARD
#define SGNANO_VMEM_GUARD 1 // 確保の末尾に見張りの語を置く
#endif
#define GUARD_WORD 0xA5C3E1F7u
#define GUARD_BYTES (SGNANO_VMEM_GUARD ? 4u : 0u)
#define MAX_SEG_PSRAM                                                          \
    192 // PSRAM の区画の上限。 面の区画（空きと使用中の合計）。2026-10-09 に 32 -> 48、2026-10-30 に 48 -> 128（mbedTLS が小さな確保を多数する）、2026-11-03 に 128 -> 192（言語の 64KB ヒープを多数のタスクに）
#define MAX_SEG_SRAM                                                           \
    128 // SRAM の区画の上限（2026-11-13: 192 から。アプリの作業領域の記録 APPMEM_MAX 96 が SRAM で埋まっても足りる。区画の表 1 つ 20 B、SRAM 不足 #78）
#define MAX_FIXED 16 // 固定の確保の記録（表示用）
#define VMEM_SEG_COMPACT                                                       \
    0x80u // 空き区画をコンパクションのために予約（vmem_alloc は避ける）

typedef struct {
    uintptr_t start, size; // size は見張りの語を含む
    const char *name;      // NULL = 空き
    uint32_t align;
    uint8_t dir; // VMEM_PLANE（低位） / VMEM_PLANE_HIGH（高位）。空きは 0
} seg_t;

// 固定は上から積み下げるので、見張りの語はブロックの**下**に置く（後ろに置くと末尾の整列からはみ出す）
typedef struct {
    uintptr_t start, size;
    const char *name;
    uint32_t align;
} fix_t; // size は見張りを含まない

typedef struct {
    uintptr_t a_base, a_limit, fixed_low;
    seg_t *seg; // 区画の表（アリーナごとに大きさが違う）
    unsigned max_seg;
    unsigned nseg;
    fix_t fixed[MAX_FIXED];
    unsigned nfixed;
    const char *last_err;
    bool guard;      // 見張りの語を置くか（PSRAM は置かない）
    const char *tag; // ログの見出し（"mem" / "pmem"）
} arena_t;

static seg_t sram_seg[MAX_SEG_SRAM], psram_seg[MAX_SEG_PSRAM];
static arena_t ar_sram = {.seg = sram_seg,
                          .max_seg = MAX_SEG_SRAM,
                          .last_err = "",
                          .guard = SGNANO_VMEM_GUARD,
                          .tag = "mem"};
static arena_t ar_psram = {.seg = psram_seg,
                           .max_seg = MAX_SEG_PSRAM,
                           .last_err = "",
                           .guard = false,
                           .tag = "pmem"};
static arena_t *A =
    (&ar_sram); // いま扱っているアリーナ（公開関数の入口で選ぶ）

// 以下の本体は1つのアリーナについて書く（以前の static 変数の名前のまま）
#define a_base (A->a_base)
#define a_limit (A->a_limit)
#define fixed_low (A->fixed_low)
#define seg (A->seg)
#define nseg (A->nseg)
#define fixed (A->fixed)
#define nfixed (A->nfixed)
#define last_err (A->last_err)
#undef GUARD_BYTES
#define GUARD_BYTES (A->guard ? 4u : 0u)

static size_t ar_free_largest(void);
static uintptr_t align_up(uintptr_t v, uintptr_t a) {
    return ((((v + a) - 1u) & (~(a - 1u))));
}
static uintptr_t align_down(uintptr_t v, uintptr_t a) {
    return ((v & (~(a - 1u))));
}

// アリーナを空にする: [base, limit) 全体を 1 つの空き区画に（固定の確保はまだ無いので fixed_low = limit）
static void ar_init(uintptr_t base, uintptr_t limit) {
    a_base = align_up(base,
                      32u); // 先頭は 32B に揃える（描画の配列の前提に合わせる）
    a_limit = limit;
    fixed_low = limit;
    nseg = 1;
    seg[0] = (seg_t){a_base, ((limit - a_base)), NULL, 0, 0};
    nfixed = 0;
    last_err = "";
}

#ifndef SGNANO_HOST_TEST
// リンカのヒープ領域（.bss の終わり〜SRAM の末尾）をそのままアリーナにする
extern char __end__, __HeapLimit;
extern char __music_ovl_start__[], __music_ovl_end__[];
// 【2026-11-13 / 2026-11-27】アリーナは VGM の合成のオーバーレイ（.music_ovl、.bss のすぐ後ろ）の番地から始め、その範囲を貸せる区画にする。
// OPL 系は 動的ローダブルモジュール（"ymfm.opl"）へ移行したため固定予約区画 1 は廃止。
void vmem_init_default(void) {
    vmem_init((uintptr_t)__music_ovl_start__, (uintptr_t)(&__HeapLimit));
    if ((!vmem_lend_setup(0, (uintptr_t)__music_ovl_start__,
                          (uintptr_t)__music_ovl_end__,
                          "music engine (idle, lendable)")))
        printf("[mem] ** could not set up the music engine area **\n");
}

// malloc がアリーナを食わないよう、sbrk を常に失敗させる（CMake の --wrap=_sbrk）。
// このプロジェクトは malloc を使っていない。使えば NULL が返るので、すぐ気づける
// 【訂正 2026-11-06】SG BASIC を組み込んでから、malloc / free / calloc の名前は src/basic/fw/sgb_fw.c が定義している
// （中身は SG BASIC の実行中だけ有効な PSRAM のヒープ sgx_heap_*）。SDK の pico_malloc の __wrap_malloc もそこへ行く。
// いまの像で malloc を呼ぶ所は無い（逆アセンブルで確かめた）が、BASIC の外から malloc を使うと NULL ではなく
// BASIC のヒープに入る。ファームの確保は vmem_* / pmem_* / app_alloc* を使う
#include <errno.h>
void *__wrap__sbrk(ptrdiff_t incr) {
    (void)incr;
    errno = ENOMEM;
    return (void *)-1;
}
#endif

// 確保の末尾に見張りの語を書く（返すときに guard_ok で確かめ、あふれを見つける。PSRAM は書かない: 書ける時間帯の決まりがあるため）
static void put_guard(uintptr_t start, uintptr_t size) {
#if SGNANO_VMEM_GUARD
    if ((!A->guard))
        return;
    uint32_t g = GUARD_WORD;
    memcpy((void *)((start + size) - GUARD_BYTES), (&g), 4);
#else
    (void)start;
    (void)size;
#endif
}

static bool guard_ok(uintptr_t start, uintptr_t size) {
#if SGNANO_VMEM_GUARD
    if ((!A->guard))
        return true;
    uint32_t g;
    memcpy((&g), (const void *)((start + size) - GUARD_BYTES), 4);
    return ((g == GUARD_WORD));
#else
    (void)start;
    (void)size;
    return true;
#endif
}

// 区画 i の位置に n 個ぶんの隙間を空ける
static bool seg_insert(unsigned i, unsigned n) {
    if (((nseg + n) > A->max_seg)) {
        last_err = "too many blocks (MAX_SEG)";
        return false;
    }
    memmove((&seg[(i + n)]), (&seg[i]), ((nseg - i) * sizeof seg[0]));
    nseg += n;
    return true;
}

// 区画の表から i を取り除く（後ろを詰める）
static void seg_remove(unsigned i) {
    memmove((&seg[i]), (&seg[(i + 1)]), (((nseg - i) - 1) * sizeof seg[0]));
    nseg--;
}

// 貸している区画（VGM の合成の範囲）を避けて置く 1 周目の印（2026-12-05）。貸したあとの範囲はふつうの空きと
// 同じなので、長く持つ小さい確保（LAN の送りの受け場・一覧の並び）がそこに入ると、曲を鳴らすときに
// 取り戻せなくなった（起動バナーの間に貸し、LAN を挿していると VGM が鳴らない）。ar_alloc が立てる
static bool avoid_lent;
static bool lent_overlap(uintptr_t s, uintptr_t e, uintptr_t *hi);
static void *alloc_plane(size_t bytes, uintptr_t align, const char *name) {
    const uintptr_t need = (((uintptr_t)bytes + GUARD_BYTES));
    for (unsigned i = 0; (i < nseg); (i++)) {
        if ((seg[i].name || (seg[i].dir & VMEM_SEG_COMPACT)))
            continue;
        uintptr_t s = align_up(seg[i].start, align);
        const uintptr_t end = ((seg[i].start + seg[i].size));
        uintptr_t hi = 0;
        while ((avoid_lent && lent_overlap(s, (s + need), (&hi))))
            s = align_up(hi, align); // 貸している範囲の後ろへずらす
        if (((s + need) > end))
            continue;
        const uintptr_t pre = ((s - seg[i].start)), post = ((end - (s + need)));
        const unsigned add = (((pre ? 1u : 0u) + (post ? 1u : 0u)));
        if ((!seg_insert(i, add)))
            return NULL;
        unsigned k = i;
        if (pre) {
            seg[(k++)] = (seg_t){((s - pre)), pre, NULL, 0, 0};
        }
        seg[(k++)] =
            (seg_t){s, need, name, (uint32_t)align, (uint8_t)VMEM_PLANE};
        if (post) {
            seg[k] = (seg_t){((s + need)), post, NULL, 0, 0};
        }
        put_guard(s, need);
        return (void *)s;
    }
    last_err = "no free block large enough";
    return NULL;
}

// 空きの上の端から取る（2026-10-24、VMEM_PLANE_HIGH）: いちばん上の、足りる空きの区画の終わりに寄せる。長く持つ小さいもの
// （外部実行ファイルのタスクの記録など）が、下の大きな空き（テキスト面を閉じた跡など）を途中で区切らないように
static void *alloc_plane_high(size_t bytes, uintptr_t align, const char *name) {
    const uintptr_t need = (((uintptr_t)bytes + GUARD_BYTES));
    for (unsigned i = nseg; ((i--) > 0);) {
        if ((seg[i].name || (seg[i].dir & VMEM_SEG_COMPACT)))
            continue;
        const uintptr_t end = ((seg[i].start + seg[i].size));
        if ((end < (seg[i].start + need)))
            continue;
        const uintptr_t s = align_down((end - need), align);
        if ((s < seg[i].start))
            continue;
        uintptr_t hi = 0;
        if ((avoid_lent && lent_overlap(s, (s + need), (&hi))))
            continue; // 貸している範囲には 1 周目では置かない
        const uintptr_t pre = ((s - seg[i].start)), post = ((end - (s + need)));
        const unsigned add = (((pre ? 1u : 0u) + (post ? 1u : 0u)));
        if ((!seg_insert(i, add)))
            return NULL;
        unsigned k = i;
        if (pre) {
            seg[(k++)] = (seg_t){((s - pre)), pre, NULL, 0, 0};
        }
        seg[(k++)] =
            (seg_t){s, need, name, (uint32_t)align, (uint8_t)VMEM_PLANE_HIGH};
        if (post) {
            seg[k] = (seg_t){((s + need)), post, NULL, 0, 0};
        }
        put_guard(s, need);
        return (void *)s;
    }
    last_err = "no free block large enough";
    return NULL;
}

static void *alloc_fixed(size_t bytes, uintptr_t align, const char *name) {
    if ((nfixed >= MAX_FIXED)) {
        last_err = "too many fixed blocks (MAX_FIXED)";
        return NULL;
    }
    seg_t *top = (&seg[(nseg - 1)]); // fixed_low の直下の区画
    if ((top->name || (top->dir & VMEM_SEG_COMPACT))) {
        last_err = "a plane block sits right below the fixed area";
        return NULL;
    }
    if ((fixed_low < ((uintptr_t)bytes + GUARD_BYTES))) {
        last_err = "arena too small";
        return NULL;
    }
    const uintptr_t s =
        align_down((fixed_low - (uintptr_t)bytes), align); // データの先頭
    const uintptr_t low = ((s - GUARD_BYTES));             // その下に見張りの語
    if ((low < top->start)) {
        last_err = "no room for the fixed block";
        return NULL;
    }
    top->size = ((low - top->start)); // 空きの区画を縮める（0 になったら消す）
    if ((!top->size)) {
        if ((nseg == 1)) {
            top->size = 0;
            // 区画は最低1つ残す（大きさ0の空き）
        } else
            seg_remove((nseg - 1));
    }
    fixed[(nfixed++)] = (fix_t){s, (uintptr_t)bytes, name, (uint32_t)align};
    fixed_low = low;
    put_guard(low, GUARD_BYTES); // [low, s) が見張りの語
    return (void *)s;
}

// ---- 貸せる区画（2026-11-13、SRAM 不足 #78）----
// VGM の合成のオーバーレイ（リンカの .music_ovl、番地は SRAM、中身はフラッシュ）の番地の範囲を、SRAM のアリーナの中に「使用中の区画」
// （名前 LEND_IDLE）として置いておく。ほかの確保が空き不足で失敗したときだけ、その区画を空きに戻して貸す（lent）。曲を鳴らすとき
// music.c が vmem_lend_claim で取り戻し（範囲がまるごと空いていれば）、終わったら vmem_lend_release で貸せる区画に戻す
#define LEND_MAX 2 // 0 = VGM の合成の本体、1 = OPL 系（2026-11-13）
enum { LEND_NONE, LEND_IDLE_ST, LEND_LENT, LEND_CLAIMED };
static struct {
    uintptr_t lo, sz;
    uint8_t st;
    const char *idle, *owner;
} lend[LEND_MAX]; // sz は見張りの語を含む
static bool
    lend_hold; // 貸さない（大きい順に試す確保の 1 周目。vmem_lend_hold）
static bool ar_free_one(void *p);
static bool lend_carve(unsigned k, const char *name);
// 貸す。番号の大きい区画（OPL）から 1 つずつ。貸したら true
static bool lend_borrow(const char *who) {
    if (((A != (&ar_sram)) || lend_hold))
        return false;
    for (unsigned k = LEND_MAX; ((k--) > 0);) {
        if ((lend[k].st != LEND_IDLE_ST))
            continue;
        for (unsigned i = 0; (i < nseg); (i++)) {
            if (((seg[i].start != lend[k].lo) || (seg[i].name != lend[k].idle)))
                continue;
            lend[k].st =
                LEND_LENT; // 先に印（名前の付いた区画を空きに戻して隣と結ぶ）
            (void)ar_free_one((void *)lend[k].lo);
            (void)who;
            return true;
        }
    }
    return false;
}
// [s, e) が貸している区画の範囲に重なるか。重なれば *hi にその範囲の終わり
static bool lent_overlap(uintptr_t s, uintptr_t e, uintptr_t *hi) {
    for (unsigned k = 0; (k < LEND_MAX); (k++)) {
        if ((lend[k].st != LEND_LENT))
            continue;
        const uintptr_t lo = lend[k].lo, h = ((lend[k].lo + lend[k].sz));
        if (((s < h) && (e > lo))) {
            *hi = h;
            return true;
        }
    }
    return false;
}
static bool any_lent(void) {
    for (unsigned k = 0; (k < LEND_MAX); (k++))
        if ((lend[k].st == LEND_LENT))
            return true;
    return false;
}
// 貸していて範囲がまるごと空いた区画を、貸せる区画へ戻す
static void lend_rest(void) {
    if ((A != (&ar_sram)))
        return;
    for (unsigned k = 0; (k < LEND_MAX); (k++))
        if (((lend[k].st == LEND_LENT) && lend_carve(k, lend[k].idle)))
            lend[k].st = LEND_IDLE_ST;
}

// PSRAM の区画は、位置も大きさも XIP キャッシュの 1 行（8 B）にそろえる。
// キャッシュの窓（0x11...）で使う区画の端の行を隣の区画と分け合うと、行を
// 書き戻したとき、窓を通さずに（0x15...）書いた隣の頭か末尾の 4 B が古い
// 値に戻る。2026-12-11、書庫の展開中に usbfat のパスの頭 4 B が化けて出た
#define PSRAM_LINE 8u
static size_t line_up(size_t bytes) {
    if ((A != (&ar_psram)))
        return bytes;
    return (((bytes + (PSRAM_LINE - 1u)) & (~(size_t)(PSRAM_LINE - 1u))));
}

// 確保の本体（入口は AR_API。いまのアリーナは A）。life で取り方を選ぶ: 面は下から先頭適合、高位は上から、固定は fixed_low を下げる
static void *ar_alloc(size_t bytes, size_t align, vmem_life_t life,
                      const char *name) {
    if ((!a_limit)) {
        last_err = "the arena is not initialised";
        return NULL;
    }
    if ((align < 4))
        align = 4;
    if ((align & (align - 1))) {
        last_err = "align must be a power of two";
        return NULL;
    }
    if ((!bytes)) {
        last_err = "zero size";
        return NULL;
    }
    if ((bytes > 0x40000000u)) { // 端の計算があふれないように（2026-12-05、壊れた .sgx の巨大なスタック）
        last_err = "too large";
        return NULL;
    }
    if (((A == (&ar_psram)) && (align < PSRAM_LINE)))
        align = PSRAM_LINE;
    bytes = line_up(bytes);
    if ((!name))
        name = "?";
    void *p = NULL;
    if (((life != VMEM_FIXED) && (A == (&ar_sram)) && any_lent())) {
        avoid_lent = true; // 1 周目: 貸している範囲を避ける（2026-12-05）
        p = (((life == VMEM_PLANE_HIGH) ? alloc_plane_high(bytes, align, name)
                                        : alloc_plane(bytes, align, name)));
        avoid_lent = false;
    }
    if ((!p))
        p = (((life == VMEM_FIXED) ? alloc_fixed(bytes, align, name)
                                   : ((life == VMEM_PLANE_HIGH)
                                          ? alloc_plane_high(bytes, align, name)
                                          : alloc_plane(bytes, align, name))));
    if (((!p) &&
         (life !=
          VMEM_FIXED))) { // 貸せる区画（VGM の合成のオーバーレイ）を 1 つずつ貸してもう一度（2026-11-13）
        bool lent = false;
        while (((!p) && lend_borrow(name))) {
            lent = true;
            p = (((life == VMEM_PLANE_HIGH)
                      ? alloc_plane_high(bytes, align, name)
                      : alloc_plane(bytes, align, name)));
        }
        if ((!p))
            lend_rest(); // 貸しても入らなかった: 貸せる区画に戻す（知らせは出さない）
#ifndef SGNANO_HOST_TEST
        else if (lent)
            printf("[mem] lent the music engine area for %s (%u B)\n", name,
                   (unsigned)bytes); // 貸して入ったときだけ
#else
        (void)lent;
#endif
    }
#ifndef SGNANO_HOST_TEST // ホスト試験はわざと満杯にするので黙らせる
    if ((!p))
        printf(
            "[%s] cannot allocate %s: %u B (align %u, %s) -- %s; largest free %u B\n",
            A->tag, name, (unsigned)bytes, (unsigned)align,
            ((life == VMEM_FIXED) ? "fixed" : "plane"), last_err,
            (unsigned)ar_free_largest());
#endif
    return p;
}

// 解放（公開の入口）。貸していた範囲がまるごと空いたら、貸せる区画へ戻す（2026-11-13: 戻さないと、借り手が返したあとも
// 次の確保がその範囲に入り、曲を鳴らせなくなった）
static bool ar_free(void *p) {
    const bool ok = ar_free_one(p);
    lend_rest();
    return ok;
}
static bool ar_free_one(void *p) {
    const uintptr_t a = (uintptr_t)p;
    if ((!p))
        return true;
    for (unsigned i = 0; (i < nseg); (i++)) {
        if (((seg[i].start != a) || (!seg[i].name)))
            continue;
        const bool ok = guard_ok(seg[i].start, seg[i].size);
        if ((!ok))
            printf("[mem] GUARD BROKEN on free: %s at 0x%08lx (%u B)\n",
                   seg[i].name, (unsigned long)a, (unsigned)seg[i].size);
        uint8_t flags = (uint8_t)(seg[i].dir & VMEM_SEG_COMPACT);
        seg[i].name = NULL;
        seg[i].align = 0;
        seg[i].dir = flags; // コンパクションの予約は結合しても残す
        if ((((i + 1) < nseg) && (!seg[(i + 1)].name))) {
            flags |= (uint8_t)(seg[(i + 1)].dir & VMEM_SEG_COMPACT);
            seg[i].size += seg[(i + 1)].size;
            seg[i].dir = flags;
            seg_remove((i + 1));
        }
        if (((i > 0) && (!seg[(i - 1)].name))) {
            flags |= (uint8_t)(seg[(i - 1)].dir & VMEM_SEG_COMPACT);
            seg[(i - 1)].size += seg[i].size;
            seg[(i - 1)].dir = flags;
            seg_remove(i);
        }
        return ok;
    }
    printf("[mem] free of an unknown block 0x%08lx\n", (unsigned long)a);
    last_err = "unknown block";
    return false;
}

static size_t ar_block_size(const void *p) {
    const uintptr_t a = (uintptr_t)p;
    if ((!p))
        return 0;
    for (unsigned i = 0; (i < nseg); (i++))
        if (((seg[i].start == a) && seg[i].name))
            return ((seg[i].size - GUARD_BYTES));
    for (unsigned i = 0; (i < nfixed); (i++))
        if ((fixed[i].start == a))
            return fixed[i].size;
    last_err = "unknown block";
    return 0;
}

// サイズを変える。隣が空いていればその場で、無ければ同じ向き（低位／高位）の新しいブロックへ移す。
// 移ったときは古いポインタは無効。失敗したら古いブロックはそのまま。
static void *ar_realloc(void *p, size_t bytes) {
    if ((!a_limit)) {
        last_err = "the arena is not initialised";
        return NULL;
    }
    if ((!p)) {
        if ((!bytes)) {
            last_err = "zero size";
            return NULL;
        }
        return ar_alloc(bytes, 4, VMEM_PLANE, "realloc");
    }
    if ((!bytes)) {
        ar_free(p);
        return NULL;
    }
    if ((bytes > ((size_t)-1 - GUARD_BYTES))) {
        last_err = "too large";
        return NULL;
    }

    bytes = line_up(bytes);
    unsigned i;
    for ((i = 0); (i < nseg); (i++))
        if (((seg[i].start == (uintptr_t)p) && seg[i].name))
            break;
    if ((i == nseg)) {
        last_err = "unknown block";
        return NULL;
    }

    const size_t old_need = seg[i].size;
    const size_t new_need = ((bytes + GUARD_BYTES));
    const uint32_t align = ((seg[i].align ? seg[i].align : 4u));
    const uint8_t dir = ((seg[i].dir ? seg[i].dir : (uint8_t)VMEM_PLANE));
    if ((new_need == old_need))
        return p;
    if (((dir == VMEM_PLANE_HIGH) && (new_need > old_need))) {
        last_err = "a high block can only shrink";
        return NULL;
    }

    if ((new_need < old_need)) { // 末尾を空きに戻す（データの先頭は動かさない）
        const uintptr_t new_end = ((seg[i].start + new_need));
        const uintptr_t extra = ((old_need - new_need));
        const bool merge_next = ((((i + 1) < nseg) && (!seg[(i + 1)].name)));
        if (((!merge_next) && ((nseg + 1) > A->max_seg))) {
            last_err = "too many blocks (MAX_SEG)";
            return NULL;
        }
        seg[i].size = new_need;
        put_guard(seg[i].start, new_need);
        if (merge_next) {
            seg[(i + 1)].start = new_end;
            seg[(i + 1)].size += extra;
        } else {
            (void)seg_insert((i + 1), 1); // 上で区画の上限を確かめてある
            seg[(i + 1)] = (seg_t){new_end, extra, NULL, 0, 0};
        }
        return p;
    }

    const uintptr_t grow = ((new_need - old_need));
    if (((((i + 1) < nseg) && (!seg[(i + 1)].name)) &&
         (seg[(i + 1)].size >= grow))) { // 後ろ（高い側）へ
        seg[i].size = new_need;
        seg[(i + 1)].start += grow;
        seg[(i + 1)].size -= grow;
        if ((!seg[(i + 1)].size))
            seg_remove((i + 1));
        put_guard(seg[i].start, new_need);
        return p;
    }
    if (((((i > 0) && (!seg[(i - 1)].name)) && (seg[(i - 1)].size >= grow)) &&
         ((grow % align) == 0))) { // 前（低い側）へ。中身を下げる
        const uintptr_t old_start = seg[i].start;
        const uintptr_t old_data = ((old_need - GUARD_BYTES));
        if ((seg[(i - 1)].size == grow)) {
            seg_remove((i - 1));
            i--;
        } else
            seg[(i - 1)].size -= grow;
        seg[i].start = ((old_start - grow));
        seg[i].size = new_need;
        memmove((void *)(old_start - grow), (void *)old_start, old_data);
        put_guard(seg[i].start, new_need);
        return (void *)seg[i].start;
    }

    // 隣が空いていない: 同じ向きの新しいブロックへ写して移す（低い側のヒープだけ）。
    const char *name = seg[i].name;
    void *q = ar_alloc(bytes, align, dir, name);
    if ((!q))
        return NULL;
    memcpy(q, p, (old_need - GUARD_BYTES));
    ar_free(p);
    return q;
}

static size_t ar_free_total(void) {
    size_t n = 0;
    for (unsigned i = 0; (i < nseg); (i++))
        if ((!seg[i].name))
            n += seg[i].size;
    return n;
}

static size_t ar_free_largest(void) {
    size_t m = 0;
    for (unsigned i = 0; (i < nseg); (i++))
        if (((!seg[i].name) && (seg[i].size > m)))
            m = seg[i].size;
    return m;
}

static size_t ar_arena_size(void) {
    return (size_t)(a_limit - a_base);
}

// 取り方ごとの使用量（表示用）
static size_t ar_used(vmem_life_t life) {
    size_t n = 0;
    if ((life == VMEM_FIXED))
        return (size_t)(a_limit - fixed_low); // 整列の余りと見張りも含む
    else {
        for (unsigned i = 0; (i < nseg); (i++))
            if (seg[i].name)
                n += seg[i].size;
    }
    return n;
}

// 区画の表と見張りの語を全部確かめる（Ctrl-A の一覧・試験から）
static bool ar_check(void) {
    bool ok = true;
    for (unsigned i = 0; (i < nseg); (i++))
        if ((seg[i].name && (!guard_ok(seg[i].start, seg[i].size)))) {
            printf("[mem] GUARD BROKEN: %s at 0x%08lx\n", seg[i].name,
                   (unsigned long)seg[i].start);
            ok = false;
        }
    for (unsigned i = 0; (i < nfixed); (i++))
        if ((!guard_ok((fixed[i].start - GUARD_BYTES), GUARD_BYTES))) {
            printf("[mem] GUARD BROKEN: %s at 0x%08lx\n", fixed[i].name,
                   (unsigned long)fixed[i].start);
            ok = false;
        }
    return ok;
}

static const char *ar_last_error(void) {
    return last_err;
}

static uint32_t ar_walk(vmem_walk_entry_t *out, uint32_t max,
                        uint32_t *base_out, uint32_t *limit_out) {
    if (base_out)
        *base_out = (uint32_t)a_base;
    if (limit_out)
        *limit_out = (uint32_t)a_limit;
    uint32_t total = 0;
    for (unsigned i = 0; (i < nseg); (i++)) {
        if ((out && (total < max))) {
            vmem_walk_entry_t *e = (&out[total]);
            memset(e, 0, sizeof *e);
            e->addr = (uint32_t)seg[i].start;
            e->size = (uint32_t)seg[i].size;
            e->kind = (uint16_t)(seg[i].name ? 1u : 0u);
            if ((seg[i].name && (!guard_ok(seg[i].start, seg[i].size))))
                e->flags = 1u;
            snprintf(e->name, sizeof e->name, "%s",
                     (seg[i].name ? seg[i].name : "(free)"));
        }
        total++;
    }
    for (unsigned i = nfixed; ((i--) > 0);) {
        if ((out && (total < max))) {
            vmem_walk_entry_t *e = (&out[total]);
            memset(e, 0, sizeof *e);
            e->addr = (uint32_t)fixed[i].start;
            e->size = (uint32_t)fixed[i].size;
            e->kind = 2u;
            e->align = (uint32_t)fixed[i].align;
            if ((!guard_ok((fixed[i].start - GUARD_BYTES), GUARD_BYTES)))
                e->flags = 1u;
            snprintf(e->name, sizeof e->name, "%s",
                     (fixed[i].name ? fixed[i].name : "(fixed)"));
        }
        total++;
    }
    return total;
}

static void ar_print(void) {
    printf(
        "[%s] arena 0x%08lx..0x%08lx (%u B): planes %u B, fixed %u B, free %u B (largest %u B)\n",
        A->tag, (unsigned long)a_base, (unsigned long)a_limit,
        (unsigned)ar_arena_size(), (unsigned)ar_used(VMEM_PLANE),
        (unsigned)ar_used(VMEM_FIXED), (unsigned)ar_free_total(),
        (unsigned)ar_free_largest());
    for (unsigned i = 0; (i < nseg); (i++))
        printf("[%s]  plane 0x%08lx %7u B  %s%s\n", A->tag,
               (unsigned long)seg[i].start, (unsigned)seg[i].size,
               (seg[i].name ? seg[i].name : "(free)"),
               ((seg[i].name && (!guard_ok(seg[i].start, seg[i].size)))
                    ? "  GUARD BROKEN"
                    : ""));
    for (unsigned i = nfixed; ((i--) > 0);)
        printf("[%s]  fixed 0x%08lx %7u B  %s (align %u)%s\n", A->tag,
               (unsigned long)fixed[i].start, (unsigned)fixed[i].size,
               fixed[i].name, (unsigned)fixed[i].align,
               (guard_ok((fixed[i].start - GUARD_BYTES), GUARD_BYTES)
                    ? ""
                    : "  GUARD BROKEN"));
}

// ---- 公開: SRAM（vmem_*）と PSRAM（pmem_*）----
// 公開の入口: アリーナを選び、ar_lock の中で本体を呼ぶ（2026-11-06 に排他を足した。上の ar_lock）
#define AR_LOCKED(T, expr)                                                     \
    do {                                                                       \
        const bool held_ = ar_lock();                                          \
        T r_ = (expr);                                                         \
        ar_unlock(held_);                                                      \
        return r_;                                                             \
    } while (0)
#define AR_LOCKED_V(expr)                                                      \
    do {                                                                       \
        const bool held_ = ar_lock();                                          \
        expr;                                                                  \
        ar_unlock(held_);                                                      \
    } while (0)
#define AR_API(pfx, arena)                                                     \
    void pfx##_init(uintptr_t base, uintptr_t limit) {                         \
        ar_lock_init();                                                        \
        AR_LOCKED_V((A = &arena, ar_init(base, limit)));                       \
    }                                                                          \
    void *pfx##_alloc(size_t bytes, size_t align, vmem_life_t life,            \
                      const char *name) {                                      \
        AR_LOCKED(void *, (A = &arena, ar_alloc(bytes, align, life, name)));   \
    }                                                                          \
    void *pfx##_realloc(void *p, size_t bytes) {                               \
        AR_LOCKED(void *, (A = &arena, ar_realloc(p, bytes)));                 \
    }                                                                          \
    size_t pfx##_block_size(const void *p) {                                   \
        AR_LOCKED(size_t, (A = &arena, ar_block_size(p)));                     \
    }                                                                          \
    bool pfx##_free(void *p) {                                                 \
        AR_LOCKED(bool, (A = &arena, ar_free(p)));                             \
    }                                                                          \
    size_t pfx##_free_total(void) {                                            \
        AR_LOCKED(size_t, (A = &arena, ar_free_total()));                      \
    }                                                                          \
    size_t pfx##_free_largest(void) {                                          \
        AR_LOCKED(size_t, (A = &arena, ar_free_largest()));                    \
    }                                                                          \
    size_t pfx##_arena_size(void) {                                            \
        AR_LOCKED(size_t, (A = &arena, ar_arena_size()));                      \
    }                                                                          \
    size_t pfx##_used(vmem_life_t life) {                                      \
        AR_LOCKED(size_t, (A = &arena, ar_used(life)));                        \
    }                                                                          \
    bool pfx##_check(void) {                                                   \
        AR_LOCKED(bool, (A = &arena, ar_check()));                             \
    }                                                                          \
    const char *pfx##_last_error(void) {                                       \
        AR_LOCKED(const char *, (A = &arena, ar_last_error()));                \
    }                                                                          \
    void pfx##_print(void) {                                                   \
        AR_LOCKED_V((A = &arena, ar_print()));                                 \
    }                                                                          \
    uint32_t pfx##_walk(vmem_walk_entry_t *out, uint32_t max,                  \
                        uint32_t *base_out, uint32_t *limit_out) {             \
        AR_LOCKED(uint32_t,                                                    \
                  (A = &arena, ar_walk(out, max, base_out, limit_out)));       \
    }
AR_API(vmem, ar_sram)
AR_API(pmem, ar_psram)

// 貸せる区画を作る（起動時、vmem_init のすぐあと。[lo, hi) はアリーナの頭の空きの先頭にあること。番号の順に並べる）
static bool lend_setup(unsigned k, uintptr_t lo, uintptr_t hi,
                       const char *idle) {
    A = (&ar_sram);
    if (((k >= LEND_MAX) || (hi <= lo)))
        return false;
    unsigned i = 0;
    while (((i < nseg) && seg[i].name))
        i++; // 頭の空き（前の区画のすぐ後ろ）
    if (((i == nseg) || (seg[i].start != lo)))
        return false;
    const uintptr_t sz = align_up(((hi - lo) + GUARD_BYTES), 32u);
    if (((seg[i].size <= sz) || (!seg_insert(i, 1))))
        return false;
    seg[i] = (seg_t){lo, sz, idle, 32u, (uint8_t)VMEM_PLANE};
    seg[(i + 1)].start = ((lo + sz));
    seg[(i + 1)].size -= sz;
    put_guard(lo, sz);
    lend[k].lo = lo;
    lend[k].sz = sz;
    lend[k].st = LEND_IDLE_ST;
    lend[k].idle = idle;
    lend[k].owner = NULL;
    return true;
}
bool vmem_lend_setup(unsigned k, uintptr_t lo, uintptr_t hi, const char *idle) {
    AR_LOCKED(bool, lend_setup(k, lo, hi, idle));
}
// 区画 k の番地の終わり（見張りの語を含む。次の区画はここから）
uintptr_t vmem_lend_end(unsigned k) {
    return (((k < LEND_MAX) ? (lend[k].lo + lend[k].sz) : 0u));
}

// 範囲がまるごと空いていれば、名前 name の区画として切り出す
static bool lend_carve(unsigned k, const char *name) {
    for (unsigned i = 0; (i < nseg); (i++)) {
        if ((seg[i].name || (seg[i].dir & VMEM_SEG_COMPACT)))
            continue;
        const uintptr_t s = seg[i].start, e = ((s + seg[i].size)),
                        lo = lend[k].lo, sz = lend[k].sz;
        if (((s > lo) || (e < (lo + sz))))
            continue;
        const uintptr_t pre = ((lo - s)), post = ((e - (lo + sz)));
        if ((!seg_insert(i, ((pre ? 1u : 0u) + (post ? 1u : 0u)))))
            return false;
        unsigned j = i;
        if (pre)
            seg[(j++)] = (seg_t){s, pre, NULL, 0, 0};
        seg[(j++)] = (seg_t){lo, sz, name, 32u, (uint8_t)VMEM_PLANE};
        if (post)
            seg[j] = (seg_t){((lo + sz)), post, NULL, 0, 0};
        put_guard(lo, sz);
        return true;
    }
    return false;
}
// 取り戻す: 貸せる区画のまま（idle）ならそのまま、貸していれば範囲がまるごと空いているときだけ切り出す
static bool lend_claim(unsigned k, const char *owner) {
    A = (&ar_sram);
    if ((k >= LEND_MAX))
        return false;
    if ((lend[k].st == LEND_IDLE_ST)) {
        for (unsigned i = 0; (i < nseg); (i++))
            if (((seg[i].start == lend[k].lo) &&
                 (seg[i].name == lend[k].idle))) {
                seg[i].name = owner;
                lend[k].st = LEND_CLAIMED;
                lend[k].owner = owner;
                return true;
            }
        return false;
    }
    if ((lend[k].st != LEND_LENT))
        return false;
    if (lend_carve(k, owner)) {
        lend[k].st = LEND_CLAIMED;
        lend[k].owner = owner;
        return true;
    }
    last_err = "the lendable area is in use";
    return false;
}
bool vmem_lend_claim(unsigned k, const char *owner) {
    AR_LOCKED(bool, lend_claim(k, owner));
}

// 返す: 貸せる区画に戻す
static void lend_release(unsigned k) {
    A = (&ar_sram);
    if (((k >= LEND_MAX) || (lend[k].st != LEND_CLAIMED)))
        return;
    for (unsigned i = 0; (i < nseg); (i++))
        if (((seg[i].start == lend[k].lo) && (seg[i].name == lend[k].owner))) {
            seg[i].name = lend[k].idle;
            lend[k].st = LEND_IDLE_ST;
            lend[k].owner = NULL;
            return;
        }
}
void vmem_lend_release(unsigned k) {
    AR_LOCKED_V(lend_release(k));
}
// いまの様子: 0 = 無し、1 = 貸せる（idle）、2 = 貸している、3 = 取り戻して使っている
unsigned vmem_lend_state(unsigned k) {
    return (((k < LEND_MAX) ? lend[k].st : 0u));
}
// 貸すのを止める・戻す（大きさを大きい順に試して開く面: 1 周目は貸さずに全部試し、どれも入らなければ貸す。2026-11-13: 貸してでも
// いちばん大きい形を取ると、ローレゾ面だけのモード 6 でも VGM を鳴らせなくなった）
void vmem_lend_hold(bool on) {
    lend_hold = on;
}
// いま貸せる大きさ（貸せる区画のまま = idle のときだけ。0 = 貸せない）
size_t vmem_lend_idle_bytes(void) {
    size_t n = 0;
    for (unsigned k = 0; (k < LEND_MAX); (k++))
        if ((lend[k].st == LEND_IDLE_ST))
            n += lend[k].sz;
    return n;
}

// ---- SRAM のコンパクション（2026-11-03）----
// 所有者が登録したブロックだけを動かす。各タスクは安全点で vmem_compact_point() を呼び、
// 共有の状態（WAIT）を見て ack する。信号は使わない（PSRAM スタックのタスクで信号の復帰が
// 壊れることがあったため。2026-11-03）。全員が止まってから動かす。
#define VMEM_MOVE_MAX 32u
#define VMEM_WAITER_MAX 16u
#define VMEM_CMP_STEPS 64u

typedef struct {
    void *p;
    vmem_moved_fn moved;
    void *user;
    mb_task_t *owner;
    bool used;
} vmem_move_t;
typedef struct {
    mb_task_t *task;
    volatile bool acked;
    bool used;
} vmem_waiter_t;
typedef struct {
    unsigned bi, fi;
    uintptr_t dst;
} cmp_move_t;

static vmem_move_t vmov[VMEM_MOVE_MAX];
static vmem_waiter_t vwait[VMEM_WAITER_MAX];
static volatile vmem_cmp_state_t cmp_state;
static volatile uint32_t cmp_acked, cmp_expected;
static volatile uint32_t cmp_point_mutex_skipped;
static mb_task_t *cmp_manager, *cmp_caller;
static bool
    cmp_caller_safe; // 呼び手はポインタを持っていない（呼び手のブロックも動かす）
static uint8_t *cmp_bounce;
static uint32_t cmp_bounce_size;
#ifndef SGNANO_HOST_TEST
static mb_task_t cmp_tcb;
static mb_sem_t cmp_wake;
static uint8_t *cmp_stack;
static bool cmp_task_up;
static volatile bool cmp_finished, cmp_result, cmp_busy;
static uint32_t cmp_need;
#endif

static vmem_move_t *move_find(const void *p) {
    for (unsigned i = 0; (i < VMEM_MOVE_MAX); (i++))
        if ((vmov[i].used && (vmov[i].p == p)))
            return (&vmov[i]);
    return NULL;
}
static bool move_is_movable(const void *p) {
    const vmem_move_t *m = move_find(p);
    // マネージャのブロックは動かさない。呼び手のブロックは、呼び手が安全だと約束したときだけ動かす。
    return ((m && ((cmp_manager == NULL) ||
                   ((m->owner != cmp_manager) &&
                    ((m->owner != cmp_caller) || cmp_caller_safe)))));
}
static vmem_move_t *move_slot(void) {
    for (unsigned i = 0; (i < VMEM_MOVE_MAX); (i++))
        if ((!vmov[i].used))
            return (&vmov[i]);
    return NULL;
}
static vmem_waiter_t *waiter_find(const mb_task_t *t) {
    for (unsigned i = 0; (i < VMEM_WAITER_MAX); (i++))
        if ((vwait[i].used && (vwait[i].task == t)))
            return (&vwait[i]);
    return NULL;
}
static vmem_waiter_t *waiter_add(mb_task_t *t) {
    vmem_waiter_t *w = waiter_find(t);
    if (w)
        return w;
    for (unsigned i = 0; (i < VMEM_WAITER_MAX); (i++)) {
        if (vwait[i].used)
            continue;
        vwait[i].task = t;
        vwait[i].acked = false;
        vwait[i].used = true;
        return (&vwait[i]);
    }
    return NULL;
}
void vmem_compact_task_init(void) {
    (void)waiter_add(mb_self()); // このタスクも安全点で止まる
}

static bool vmem_move_register_as_unlocked(void *p, vmem_moved_fn moved,
                                           void *user, void *owner) {
    A = (&ar_sram);
    if (((!p) || (!moved)))
        return false;
    unsigned i;
    for ((i = 0); (i < nseg); (i++))
        if ((((seg[i].start == (uintptr_t)p) && seg[i].name) &&
             (!(seg[i].dir & VMEM_SEG_COMPACT))))
            break;
    if ((i == nseg))
        return false;
    mb_task_t *const o = ((owner ? (mb_task_t *)owner : mb_self()));
    vmem_move_t *m = move_find(p);
    if ((!m)) {
        m = move_slot();
        if ((!m))
            return false;
        m->p = p;
        m->used = true;
    }
    m->moved = moved;
    m->user = user;
    m->owner = o;
    if ((o && (!waiter_add(o))))
        return false;
    return true;
}
bool vmem_move_register_as(void *p, vmem_moved_fn moved, void *user,
                           void *owner) {
    const bool held = ar_lock();
    const bool r = vmem_move_register_as_unlocked(p, moved, user, owner);
    ar_unlock(held);
    return r;
}

bool vmem_move_register(void *p, vmem_moved_fn moved, void *user) {
    return vmem_move_register_as(p, moved, user, NULL);
}

static void vmem_move_clear_task_unlocked(const mb_task_t *t) {
    for (unsigned i = 0; (i < VMEM_MOVE_MAX); (i++))
        if ((vmov[i].used && (vmov[i].owner == t))) {
            vmov[i].used = false;
            vmov[i].p = NULL;
            vmov[i].moved = NULL;
            vmov[i].user = NULL;
            vmov[i].owner = NULL;
        }
    for (unsigned i = 0; (i < VMEM_WAITER_MAX); (i++))
        if ((vwait[i].used && (vwait[i].task == t))) {
            vwait[i].used = false;
            vwait[i].task = NULL;
            vwait[i].acked = false;
        }
}
void vmem_move_clear_task(const mb_task_t *t) {
    const bool held = ar_lock();
    vmem_move_clear_task_unlocked(t);
    ar_unlock(held);
}

static bool vmem_move_unregister_unlocked(const void *p) {
    vmem_move_t *m = move_find(p);
    if ((!m))
        return false;
    m->used = false;
    m->p = NULL;
    m->moved = NULL;
    m->user = NULL;
    m->owner = NULL;
    return true;
}
bool vmem_move_unregister(const void *p) {
    const bool held = ar_lock();
    const bool r = vmem_move_unregister_unlocked(p);
    ar_unlock(held);
    return r;
}

void vmem_compact_point(void) {
    if (((cmp_state != VMEM_CMP_WAIT) && (cmp_state != VMEM_CMP_MOVE)))
        return;
    const mb_task_t *const self = mb_self();
    if ((((!self) || (self == cmp_manager)) || (self == cmp_caller)))
        return; // 呼び手・コンパクタ自身は止めない
    // 排他ロック（ミューテックス）を保持している間は安全点ではない。
    // ロックを保持したままスリープすると、コンパクタタスクや他タスクがそのロックを取得できず
    // 循環待ち（永久デッドロック）に陥るため、待機せず直ちに戻る（スキップ）。
    if ((self->owned != NULL)) {
        __sync_add_and_fetch((&cmp_point_mutex_skipped), 1u);
        return;
    }
    vmem_waiter_t *w = waiter_find(self);
    if (((!w) || w->acked))
        return;
    w->acked = true;
    __sync_add_and_fetch((&cmp_acked), 1u);
    while (((cmp_state == VMEM_CMP_WAIT) || (cmp_state == VMEM_CMP_MOVE)))
        mb_sleep_us(1000);
}

vmem_cmp_state_t vmem_compact_state(void) {
    return cmp_state;
}
uint32_t vmem_compact_mutex_skips(void) {
    return cmp_point_mutex_skipped;
}

static void compact_clear_reserved(void) {
    for (unsigned i = 0; (i < nseg); (i++))
        if ((!seg[i].name))
            seg[i].dir &= (uint8_t)(~VMEM_SEG_COMPACT);
}

// コンパクションの計画: 空き F の隣の可動ブロックの列を F へ移し、列の向こう側の
// 空き G と F を 1 つに合わせる。1 個ずつ動かしても、F の大きさはその都度 F のまま
// （空いた B の所が F に加わる）なので、各ブロックが F に収まれば列全体を移せる。
// 最後に G と合わさって F + G の空きになる。dir = -1 は左の列、+1 は右の列。
typedef struct {
    unsigned fi; // 移し先の空きの区画
    int dir;
    unsigned run;       // F と G のあいだの可動ブロックの数
    uint32_t potential; // 合わせたあとの大きさ（F + G）
} cmp_plan_t;

static bool compact_apply_move(const cmp_move_t *m);

static bool compact_plan_find(cmp_plan_t *best) {
    bool found = false;
    for (unsigned fi = 0; (fi < nseg); (fi++)) {
        if (seg[fi].name)
            continue;
        const uint32_t f = (uint32_t)seg[fi].size;
        for (int dir = -1; (dir <= 1); (dir += 2)) {
            unsigned run = 0, j = fi;
            uint32_t g = 0;
            for (;;) {
                unsigned bi;
                if ((dir < 0)) {
                    if ((!j))
                        break;
                    bi = ((j - 1u));
                } else {
                    if (((j + 1u) >= nseg))
                        break;
                    bi = ((j + 1u));
                }
                if ((!seg[bi].name)) {
                    g = (uint32_t)seg[bi].size;
                    break;
                }
                if ((!move_is_movable((void *)seg[bi].start)))
                    break;
                const uint32_t b = (uint32_t)(seg[bi].size - GUARD_BYTES);
                if (((!b) || (b > f)))
                    break; // F に収まらない: この列は移せない
                run++;
                j = bi;
            }
            if (((!run) || (!g)))
                continue;
            if (((!found) || ((f + g) > best->potential))) {
                best->fi = fi;
                best->dir = dir;
                best->run = run;
                best->potential = ((f + g));
                found = true;
            }
        }
    }
    return found;
}

// 計画を実行する。動かすたびに空きの区画は列の側へ移るので、その都度引き直す。
static bool compact_plan_run(const cmp_plan_t *p) {
    if (((p->fi >= nseg) || (!p->run)))
        return false;
    uintptr_t fstart = seg[p->fi].start;
    for (unsigned k = 0; (k < p->run); (k++)) {
        int fi = -1;
        for (unsigned i = 0; (i < nseg); (i++))
            if (((!seg[i].name) && (seg[i].start == fstart))) {
                fi = (int)i;
                break;
            }
        if ((fi < 0))
            return false;
        unsigned bi;
        if ((p->dir < 0)) {
            if ((!fi))
                return false;
            bi = (((unsigned)fi - 1u));
        } else {
            bi = (((unsigned)fi + 1u));
            if ((bi >= nseg))
                return false;
        }
        if (((!seg[bi].name) || (!move_is_movable((void *)seg[bi].start))))
            return false;
        const uint32_t f = (uint32_t)seg[fi].size;
        const uint32_t b = (uint32_t)(seg[bi].size - GUARD_BYTES);
        if (((!b) || (b > f)))
            return false;
        const uint32_t al = ((seg[bi].align ? seg[bi].align : 4u));
        const uintptr_t src = seg[bi].start;
        uintptr_t dst;
        if ((p->dir < 0)) {
            dst = align_down(((seg[fi].start + seg[fi].size) - b), al);
            if ((dst < seg[fi].start))
                return false;
        } else {
            dst = align_up(seg[fi].start, al);
            if (((dst + b) > (seg[fi].start + seg[fi].size)))
                return false;
        }
        cmp_move_t m = {0};
        m.bi = bi;
        m.fi = (unsigned)fi;
        m.dst = dst;
        if ((!compact_apply_move((&m))))
            return false;
        const uintptr_t probe = (((p->dir < 0) ? src : ((src + b) - 1u)));
        int nf = -1;
        for (unsigned i = 0; (i < nseg); (i++))
            if ((((!seg[i].name) && (probe >= seg[i].start)) &&
                 (probe < (seg[i].start + seg[i].size)))) {
                nf = (int)i;
                break;
            }
        if ((nf < 0))
            return false;
        fstart = seg[nf].start;
    }
    return true;
}

static bool compact_apply_move(const cmp_move_t *m) {
    if (((m->bi >= nseg) || (m->fi >= nseg)))
        return false;
    if (((!seg[m->bi].name) || seg[m->fi].name))
        return false;
    const uintptr_t src = seg[m->bi].start;
    const uint32_t bsz = seg[m->bi].size;
    const uint32_t bal = ((seg[m->bi].align ? seg[m->bi].align : 4u));
    const uint8_t bdir = (uint8_t)(seg[m->bi].dir & (~VMEM_SEG_COMPACT));
    const char *bname = seg[m->bi].name;
    const uintptr_t fs = seg[m->fi].start, fe = ((fs + seg[m->fi].size));
    const uintptr_t dst = m->dst;
    if (((dst < fs) || ((dst + bsz) > fe)))
        return false;
    const unsigned pieces =
        (((((dst > fs) ? 1u : 0u) + 1u) + (((dst + bsz) < fe) ? 1u : 0u)));
    if ((((nseg + pieces) - 1u) > A->max_seg)) {
        last_err = "too many blocks (MAX_SEG)";
        return false;
    }
    if (((dst < (src + bsz)) && (src < (dst + bsz)))) {
        if (((!cmp_bounce) || (cmp_bounce_size < bsz))) {
            last_err = "no bounce buffer";
            return false;
        }
        memcpy(cmp_bounce, (const void *)src, bsz);
        memcpy((void *)dst, cmp_bounce, bsz);
    } else {
        memmove((void *)dst, (const void *)src, bsz);
    }
    put_guard(dst, bsz);
    seg_remove(m->fi);
    unsigned k = m->fi;
    if ((dst > fs)) {
        (void)seg_insert(k, 1);
        seg[(k++)] =
            (seg_t){fs, ((dst - fs)), NULL, 0, (uint8_t)VMEM_SEG_COMPACT};
    }
    (void)seg_insert(k, 1);
    seg[(k++)] = (seg_t){dst, bsz, bname, bal, bdir};
    if (((dst + bsz) < fe)) {
        (void)seg_insert(k, 1);
        seg[k] = (seg_t){((dst + bsz)), ((fe - (dst + bsz))), NULL, 0,
                         (uint8_t)VMEM_SEG_COMPACT};
    }
    ar_free((void *)src);
    vmem_move_t *mv = move_find((void *)src);
    if (mv) {
        mv->p = (void *)dst;
        if (mv->moved)
            mv->moved((void *)dst, mv->user);
    }
    return true;
}

static bool compact_run_unlocked(size_t need, mb_task_t *manager,
                                 mb_task_t *caller, bool *held);
// 区画の表はロックの中で触る。ほかのタスクが安全点で止まるのを待つ間だけロックを外す（止まる前に確保を
// 終えられるように。持ったまま待つと、確保の中のタスクが安全点に来られず 300ms で打ち切りになる）
static bool compact_run(size_t need, mb_task_t *manager, mb_task_t *caller) {
    bool held = ar_lock();
    const bool ok = compact_run_unlocked(need, manager, caller, (&held));
    ar_unlock(held);
    return ok;
}
static bool compact_run_unlocked(size_t need, mb_task_t *manager,
                                 mb_task_t *caller, bool *held) {
    A = (&ar_sram);
    if ((!need))
        return true;
    if ((cmp_state != VMEM_CMP_IDLE))
        return false;
    if ((ar_free_largest() >= need))
        return true;
    cmp_manager = manager;
    cmp_caller = caller;

    unsigned nm = 0;
    uint32_t maxb = 0;
    for (unsigned i = 0; (i < VMEM_MOVE_MAX); (i++)) {
        if (((!vmov[i].used) || (!vmov[i].p)))
            continue;
        const size_t b = ar_block_size(vmov[i].p);
        if ((!b))
            continue;
        nm++;
        if ((b > maxb))
            maxb = (uint32_t)b;
    }
    if ((!nm))
        return false;

    for (unsigned i = 0; (i < nseg); (i++))
        if ((!seg[i].name))
            seg[i].dir |= (uint8_t)VMEM_SEG_COMPACT;

    if (maxb) {
        A = (&ar_psram);
        cmp_bounce = ar_alloc(maxb, 8, VMEM_PLANE, "compact bounce");
        A = (&ar_sram);
        if ((!cmp_bounce)) {
            compact_clear_reserved();
            return false;
        }
        cmp_bounce_size = maxb;
    }

    cmp_acked = 0;
    cmp_expected = 0;
    for (unsigned i = 0; (i < VMEM_WAITER_MAX); (i++)) {
        if ((!vwait[i].used))
            continue;
        vwait[i].acked = false;
        if ((((!vwait[i].task) || (vwait[i].task == manager)) ||
             (vwait[i].task == caller)))
            continue;
        cmp_expected++;
    }
    cmp_state =
        VMEM_CMP_WAIT; // 各タスクは安全点でこれを見て ack する（信号は使わない）
    ar_unlock((*held));
    for (unsigned i = 0; ((i < 300u) && (cmp_acked < cmp_expected)); (i++))
        mb_sleep_us(1000);
    *held = ar_lock();
    A = (&ar_sram); // 外している間にほかのタスクが A を替えた
    if ((cmp_acked < cmp_expected)) {
        cmp_state = VMEM_CMP_ABORT;
        goto done;
    }

    cmp_state = VMEM_CMP_MOVE;
    {
        bool ok = true;
        unsigned moved = 0;
        while (((ar_free_largest() < need) && (moved < VMEM_CMP_STEPS))) {
            cmp_plan_t plan = {0};
            if (((!compact_plan_find((&plan))) ||
                 (!compact_plan_run((&plan))))) {
                ok = false;
                break;
            }
            moved += plan.run;
        }
        cmp_state = (((ok && (ar_free_largest() >= need)) ? VMEM_CMP_DONE
                                                          : VMEM_CMP_ABORT));
    }

done:
    compact_clear_reserved();
    if (cmp_bounce) {
        A = (&ar_psram);
        (void)ar_free(cmp_bounce);
        A = (&ar_sram);
        cmp_bounce = NULL;
    }
    cmp_bounce_size = 0;
    cmp_manager = NULL;
    cmp_caller = NULL;
    cmp_acked = ((cmp_expected = 0));
    const bool ok = ((cmp_state == VMEM_CMP_DONE));
    cmp_state = VMEM_CMP_IDLE;
    return ok;
}

#ifndef SGNANO_HOST_TEST
static void compact_task_main(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take((&cmp_wake), MB_FOREVER);
        const bool ok = compact_run(cmp_need, mb_self(), cmp_caller);
        cmp_result = ok;
        __sync_synchronize();
        cmp_finished = true;
    }
}

static bool compact_task_start(void) {
    if (cmp_task_up)
        return true;
    A = (&ar_psram);
    uint8_t *u = ar_alloc(4096, 8, VMEM_HEAP_HIGH, "compact task");
    A = (&ar_sram);
    if ((!u))
        return false;
    cmp_stack =
        (uint8_t *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    mb_sem_init((&cmp_wake), 0, 1);
    if ((mb_task_create((&cmp_tcb), "compact", compact_task_main, NULL,
                        cmp_stack, 4096, 12) != MB_OK)) {
        A = (&ar_psram);
        (void)ar_free(u);
        A = (&ar_sram);
        cmp_stack = NULL;
        return false;
    }
    cmp_task_up = true;
    return true;
}
#endif

static bool compact_request(size_t need, bool caller_safe) {
    if ((!need))
        return true;
    const mb_task_t *const self = mb_self();
    // 呼び出し元がミューテックスを保持したままコンパクションを要求した場合、
    // 他タスクの安全点到達をブロックするか、コンパクタタスクと競合してデッドロックするため拒絶する
    if ((self && (self->owned != NULL))) {
#ifndef SGNANO_HOST_TEST
        printf("[mem] compact_request: refused, caller holds mutex '%s'\n",
               (self->owned->name ? self->owned->name : "unnamed"));
#endif
        return false;
    }
#ifndef SGNANO_HOST_TEST
    if ((cmp_busy || (cmp_state != VMEM_CMP_IDLE)))
        return false;
    cmp_busy = true;
    cmp_caller_safe = caller_safe;
    cmp_need = (uint32_t)need;
    cmp_caller = mb_self();
    cmp_finished = false;
    if ((!compact_task_start())) {
        cmp_busy = false;
        cmp_caller_safe = false;
        return false;
    }
    mb_sem_give((&cmp_wake));
    while ((!cmp_finished)) {
        if (vmem_compact_pump)
            vmem_compact_pump();
        mb_sleep_us(1000);
    }
    cmp_busy = false;
    cmp_caller_safe = false;
    printf("[mem] compact %u: %s, largest %u B\n", (unsigned)need,
           (cmp_result ? "ok" : "abort"), (unsigned)vmem_free_largest());
    return cmp_result;
#else
    (void)caller_safe;
    return compact_run(need, NULL, NULL);
#endif
}

bool vmem_compact_request(size_t need) {
    return compact_request(need, false);
}
bool vmem_compact_request_here(size_t need) {
    return compact_request(need, true);
}

// 汎用の名前のマクロをここで外す（ホスト試験はこのファイルを丸ごと取り込むため、外に漏らさない）
#undef a_base
#undef a_limit
#undef fixed_low
#undef seg
#undef nseg
#undef fixed
#undef nfixed
#undef last_err

#ifndef SGNANO_HOST_TEST
#include "psram/psram.h"
// PSRAM 全体（非キャッシュ窓）をアリーナにする。psram_init() が通ってから呼ぶ
// 【2026-10-24】外部実行ファイル（SGX）は再配置できるので、決めた置き場は要らない（アリーナから取る。src/sgx/sgx.c）
#define PMEM_TOP_RESERVE 0u
void pmem_init_default(void) {
    pmem_init(PSRAM_NOCACHE_BASE,
              ((PSRAM_NOCACHE_BASE + PSRAM_SIZE_BYTES) - PMEM_TOP_RESERVE));
}
#endif
