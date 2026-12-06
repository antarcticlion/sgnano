// 常駐コードの動的ロード（SPEC_dynload.md、2026-11-28）。説明は dynload.h。
// 区画のコード（.text）はフラッシュの印つきの範囲にあり、リンクのあと scripts/dyn_pack.py が「区画の中を指す ABS32 の置き場」の
// 一覧を dyn_<名前>_rel に書いている。載せる: SRAM に取る -> 写す -> 置き場の番地を写した先へずらす -> 跳び台を写した先へ。
// 下ろす: 跳び台をフラッシュの元へ戻す -> 走っている呼び出しが抜けるまで待つ -> SRAM を返す。
// SRAM が足りなければ載せない（跳び台はフラッシュの元のまま。FB を出しているモードでは関所で待つだけで、壊れずに遅く動く）。
// 区画は自分の関数の番地を外へ渡す（例: usbpad の制御転送の完了の受け口）。載せている間に渡した番地は SRAM の写しを指すので、
// 下ろすのは「その区画を使う機器が 0 になって 3 秒たってから」だけ（SPEC_dynload.md §4.6）。
#include "mod/dynload.h"
#include <stdio.h>
#include <string.h>
#include "hardware/sync.h"
#include "pico/time.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"

#ifndef SGNANO_DYNLOAD
#define SGNANO_DYNLOAD 0
#endif
#if !SGNANO_DYNLOAD
// 区画の置き場が無い構成（XIP・文字列を RAM に置く構成）: 何もしない。区画のコードはふつうに置かれた所で動く
void dynload_poll(void) {
}
void dynload_hold(bool on) {
    (void)on;
}
bool dynload_hold_get(void) {
    return false;
}
bool dynload_all_in_flash(void) {
    return true;
}
unsigned dynload_count(void) {
    return 0;
}
bool dynload_info(unsigned i, dynload_info_t *o) {
    (void)i;
    (void)o;
    return false;
}
#else
#define DYN_REL_MAGIC 0x4C45524Eu // dyn_pack.py が書く表の頭
#define DYN_SRAM_KEEP                                                          \
    (16u *                                                                     \
     1024u) // 載せたあとも SRAM にこれだけ残るときだけ載せる（画面・音楽を先に守る）
#define DYN_IDLE_MS 3000u // 使う機器が 0 になってから下ろすまで
#define DYN_RETRY_MS 5000u // SRAM が足りなかったとき、次に試すまで

typedef struct {
    const char *name;
    const uint8_t *start, *end;  // フラッシュの区画
    const uint32_t *rel;         // [0] 印 [1] 数 [2..] 区画の頭からのずれ
    uint32_t *tramp, *tramp_end; // 跳び台（8 バイトずつ: 命令 + 飛び先の語）
    const uint32_t *tramp_count; // 跳び台の数（組み立てのとき数えたもの）
    bool (*wanted)(void);        // 使う機器があるか
    uint8_t *sram;               // 載っている番地（NULL = フラッシュのまま）
    uint32_t idle_since, retry_at;
    uint8_t
        *freeing; // 下ろし中: 跳び台はもうフラッシュ。free_at を過ぎたら返す
    uint32_t free_at;
    uint32_t loads, unloads, skipped;
    uint8_t free_waits; // 返すのを延ばした回数（監査 H2-15。上限で返す）
} dynmod_t;

// ---- 区画の一覧（ld/dynmod.cmake の SGNANO_DYNMODS と合わせる）----
#define DYN_DECL(m)                                                            \
    extern const uint8_t __dyn_##m##_start__[], __dyn_##m##_end__[];           \
    extern const uint32_t dyn_##m##_rel[], dyn_##m##_tramp_count;              \
    extern uint32_t dyn_##m##_tramp_start[], dyn_##m##_tramp_end[];
#define DYN_ENTRY(m, w)                                                        \
    {#m,                                                                       \
     __dyn_##m##_start__,                                                      \
     __dyn_##m##_end__,                                                        \
     dyn_##m##_rel,                                                            \
     dyn_##m##_tramp_start,                                                    \
     dyn_##m##_tramp_end,                                                      \
     &dyn_##m##_tramp_count,                                                   \
     w,                                                                        \
     NULL,                                                                     \
     0,                                                                        \
     0,                                                                        \
     NULL,                                                                     \
     0,                                                                        \
     0,                                                                        \
     0,                                                                        \
     0,                                                                        \
     0}

DYN_DECL(pad)
DYN_DECL(mouse)
DYN_DECL(tablet)
DYN_DECL(ufi)
DYN_DECL(iso)
DYN_DECL(filer)
#include "input/usbufi.h"
#include "input/usbpad.h"
#include "input/usbmouse.h"
#include "input/usbtablet.h"
#include "filer/filer.h"
#include "filer/fview.h"
static bool pad_wanted(void) {
    return ((usbpad_count() != 0u));
}
static bool mouse_wanted(void) {
    return usbmouse_connected();
}
static bool tablet_wanted(void) {
    const usbtab_state_t *t = usbtab_state();
    return ((t && t->connected));
}
static bool ufi_wanted(void) {
    return ((usbufi_get() != NULL));
} // 光学・FDD のどれかがつながっている
static bool iso_wanted(
    void) { // 光学ドライブがつながっている（データの CD を読むかもしれない）
    usbufi_drive_t d;
    for (unsigned i = 0; (i < 4u); (i++))
        if ((usbufi_drive(i, (&d)) && d.optical))
            return true; // 番号は飛ぶことがある（つながっていない番号は false）
    return false;
}

// ファイラーの SRAM 側（fio.c・fpng.c・fload.c）: ファイラーのタスクが動いている間と、読み込み・PNG の解読が残っている間。
// プログラム（Ruby・SGX など）を走らせている間はファイラーのタスクが止まるので、3 秒たったら下ろして SRAM をプログラムへ回す
static bool filer_wanted(void) {
    return ((((filer_task_active() || fsrc_busy()) || fpng_active()) ||
             fload_active()));
}

static dynmod_t mods[] = {
    DYN_ENTRY(pad, pad_wanted),       DYN_ENTRY(mouse, mouse_wanted),
    DYN_ENTRY(tablet, tablet_wanted), DYN_ENTRY(ufi, ufi_wanted),
    DYN_ENTRY(iso, iso_wanted),       DYN_ENTRY(filer, filer_wanted),
};
#define N_MODS (sizeof mods / sizeof mods[0])

static volatile bool hold; // dynload_hold: 載せない（試し）
static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}
static uint32_t code_bytes(const dynmod_t *d) {
    return (uint32_t)(d->end - d->start);
}
// 【2026-12-05、監査 M2-21】表の中身も確かめる: 区画の中の位置は 4 バイト境界で区画の中、
// 外の置き場は SRAM の中の 4 バイト境界（組み立ての誤りで区画の外・フラッシュへ書かないように）
#define DYN_SRAM_LO 0x20000000u
#define DYN_SRAM_HI 0x20082000u
static bool table_ok(const dynmod_t *d) {
    if ((d->rel[0] != DYN_REL_MAGIC))
        return false;
    const uint32_t n = code_bytes(d);
    const uint32_t cnt = d->rel[1];
    if ((cnt > (n / 4u)))
        return false;
    for (uint32_t i = 0; (i < cnt); (i++)) {
        const uint32_t o = d->rel[(2 + i)];
        if ((((o & 3u) != 0u) || (o > n)) || ((n - o) < 4u))
            return false;
    }
    const uint32_t next = d->rel[(2 + cnt)];
    if ((next > 4096u))
        return false;
    for (uint32_t i = 0; (i < next); (i++)) {
        const uint32_t a = d->rel[((3 + cnt) + i)];
        if ((((a & 3u) != 0u) || (a < DYN_SRAM_LO)) || (a >= DYN_SRAM_HI))
            return false;
    }
    return true;
}

// 語が [from, from + n) の中を指していれば delta だけずらす（32 ビットの 1 回の書き込み。読み手は古い番地か新しい番地のどちらかを見る）
static void shift_word(uint32_t *w, uintptr_t from, uint32_t n,
                       intptr_t delta) {
    const uintptr_t v = (uintptr_t)(*w);
    if ((((v & (~(uintptr_t)1u)) >= from) &&
         ((v & (~(uintptr_t)1u)) < (from + n))))
        *w = (uint32_t)(v + (uintptr_t)delta);
}

// 外からの入口をずらす（載せる: フラッシュ -> SRAM、下ろす: SRAM -> フラッシュ）: 跳び台の飛び先と、表の後ろの「外の置き場」
// （区画の外の SRAM にあって区画の関数を直に指す語。--wrap が効かない TinyUSB の弱い定義の呼び出し・.data の受け口の表など。
// dyn_pack.py が集める。2026-11-28）
static void retarget(dynmod_t *d, uintptr_t from, uint32_t n, intptr_t delta) {
    for (uint32_t *t = d->tramp; ((t + 1) < d->tramp_end); (t += 2))
        shift_word((&t[1]), from, n, delta);
    const uint32_t cnt = d->rel[1];
    const uint32_t next = d->rel[(2 + cnt)];
    for (uint32_t i = 0; (i < next); (i++))
        shift_word((uint32_t *)(uintptr_t)d->rel[((3 + cnt) + i)], from, n,
                   delta);
    __dsb();
    __isb();
}

static void load(dynmod_t *d) {
    const uint32_t n = code_bytes(d);
    if ((!table_ok(d))) {
        d->skipped++;
        return;
    } // 後処理が表を書いていない（組み立ての誤り）
    // 載せたあとも最大の空きが DYN_SRAM_KEEP 以上残るときだけ載せる（画面・音楽を先に守る）。
    // 【2026-12-05】以前は「いまの最大の空き >= 大きさ + KEEP」で見ていて、最大の空きでない穴に
    // 入る小さい区画（iso 3KB・filer 6KB）まで断っていた（Python・SGX のあと載り直せず、フラッシュの
    // ままになった）。実際に取ってから、残りの最大の空きで決める
    if ((vmem_free_largest() < DYN_SRAM_KEEP)) {
        d->skipped++;
        d->retry_at = (((now_ms() + DYN_RETRY_MS)) | 1u); // 0 は「待たない」の印
        return;
    }
    vmem_lend_hold(
        true); // VGM の合成の貸せる区画は借りない（曲を鳴らせなくなる）
    uint8_t *p = vmem_alloc(n, 8, VMEM_PLANE_HIGH, d->name);
    vmem_lend_hold(false);
    if ((p && (vmem_free_largest() < DYN_SRAM_KEEP))) {
        vmem_free(p); // 最大の空きを削ってしまう: 返す
        p = NULL;
    }
    if ((!p)) {
        d->skipped++;
        d->retry_at = (((now_ms() + DYN_RETRY_MS)) | 1u); // 0 は「待たない」の印
        return;
    }
    memcpy(p, d->start, n);
    const intptr_t delta = (((intptr_t)p - (intptr_t)d->start));
    const uint32_t cnt = d->rel[1];
    for (uint32_t i = 0; (i < cnt); (i++)) {
        uint32_t *w = (uint32_t *)(void *)(p + d->rel[(2 + i)]);
        *w = (uint32_t)((intptr_t)(*w) + delta);
    }
    __dsb();
    __isb();
    d->sram = p;
    retarget(d, (uintptr_t)d->start, n,
             delta); // これから外からの呼び出しは SRAM の写しへ
    d->loads++;
    printf(
        "[dyn] %s loaded in SRAM (%p, %lu B, %lu relocations, %lu outside pointers)\n",
        d->name, (void *)p, (unsigned long)n, (unsigned long)cnt,
        (unsigned long)d->rel[(2 + cnt)]);
}

// 下ろす 1 段目: 外からの入口をフラッシュへ戻す。SRAM は、写しの中を走っている呼び出し（ほかのタスク）が抜けるまで
// （DYN_FREE_MS）待ってから返す（2 段目、dynload_poll）。アプリ時間から呼ぶので、ここでは眠らない
#define DYN_FREE_MS 200u
static void unload(dynmod_t *d) {
    const uint32_t n = code_bytes(d);
    const intptr_t delta = (((intptr_t)d->start - (intptr_t)d->sram));
    retarget(d, (uintptr_t)d->sram, n, delta);
    d->freeing = d->sram;
    d->free_at = ((now_ms() + DYN_FREE_MS));
    d->sram = NULL;
    d->unloads++;
    printf("[dyn] %s unloaded (back to flash)\n", d->name);
}

// 【2026-12-04、監査 H2-15】SRAM の写しを返す前に、ほかのタスクがまだその中を走っていないか
// （切り替えで止まっている続き・呼び出しの戻り先がその範囲にないか）を、各タスクのスタックの
// 使っている部分を見て確かめる。DYN HOLD（SGX の起動）では使っている区画もすぐ下ろすので、
// 200ms を越えて区画の中で待っている呼び出し（CD の立ち上がり・SCSI の時間切れなど）が戻る先を
// 失って HardFault になりえた。見つかれば返すのを延ばす（範囲の値がたまたまあるだけでも延ばす: 安全側）。
#define DYN_SCAN_TASKS 48u
static bool code_in_use(uintptr_t lo, uint32_t n) {
    const uintptr_t hi = ((lo + n));
    struct {
        const uint32_t *sp, *top;
    } st[DYN_SCAN_TASKS];
    unsigned k = 0;
    const mb_task_t *self = mb_self();
    // タスクの鎖は割り込みを止めて写す（たどる間に消されると鎖の先が壊れる）。スタックは止めずに読む
    // （消されたタスクのスタックを読んでも RAM の中なので止まらない）
    const uint32_t irq = save_and_disable_interrupts();
    bool overflow = false;
    for (const mb_task_t *t = mb_task_first(); t; (t = t->all_next)) {
        if ((((t == self) || (t->state == MB_T_DEAD)) || (!t->stack)))
            continue;
        if ((k >= DYN_SCAN_TASKS)) {
            overflow = true;
            break;
        }
        st[k].sp = t->sp;
        st[k].top =
            (const uint32_t *)((uintptr_t)t->stack + (uintptr_t)t->stack_size);
        k++;
    }
    restore_interrupts(irq);
    if (overflow)
        return true; // 数えきれない: 安全側
    for (unsigned i = 0; (i < k); (i++)) {
        const uint32_t *p = st[i].sp, *e = st[i].top;
        if ((((!p) || (p >= e)) ||
             (((uintptr_t)e - (uintptr_t)p) > (512u * 1024u))))
            continue;
        for (; (p < e); (p++)) {
            const uintptr_t v = ((uintptr_t)(*p) & (~(uintptr_t)1u));
            if (((v >= lo) && (v < hi)))
                return true;
        }
    }
    return false;
}

void dynload_hold(bool on) {
    hold = on;
}
bool dynload_hold_get(void) {
    return hold;
}
bool dynload_all_in_flash(void) {
    for (unsigned i = 0; (i < N_MODS); (i++)) {
        const dynmod_t *d = (&mods[i]);
        if ((d->sram || d->freeing))
            return false; // 載っている / 下ろして返却待ち
    }
    return true;
}

// 【2026-11-28】アプリ時間から 100ms ごと（以前は USB のタスクから 1ms ごと）。「使う機器があるか」の関数（usbpad_count など）は
// 区画の中にあり、載っていなければフラッシュにあるので、FB を出しているモードで USB のタスクが 1ms ごとに関所で待っていた。
// アプリ時間は FB の取得の無い間なので、関所は開いている
#define DYN_POLL_MS 100u
void dynload_poll(void) {
    const uint32_t t = now_ms();
    static uint32_t last;
    if (((t - last) < DYN_POLL_MS))
        return;
    last = t;
    for (unsigned i = 0; (i < N_MODS); (i++)) {
        dynmod_t *d = (&mods[i]);
        if ((d->freeing && ((int32_t)(t - d->free_at) >= 0))) {
            // まだ中を走っている: 延ばす。値がたまたま範囲にあるだけでも延ばすので、
            // 10 秒（50 回）で打ち切って返す（SGX の起動が待ち続けないように）
            if (((d->free_waits < 50u) &&
                 code_in_use((uintptr_t)d->freeing, code_bytes(d)))) {
                if ((!d->free_waits))
                    printf("[dyn] %s: a task may still be running in the SRAM copy -- freeing it later\n",
                           d->name);
                d->free_waits++;
                d->free_at = ((t + DYN_FREE_MS));
            } else {
                if ((d->free_waits >= 50u))
                    printf("[dyn] %s: a task still seems to use the SRAM copy -- freeing it anyway\n",
                           d->name);
                d->free_waits = 0;
                vmem_free(d->freeing);
                d->freeing = NULL;
            }
        }
        if (d->freeing)
            continue; // 返し終わるまで載せ直さない
        if (hold) {
            if (d->sram)
                unload(d);
            continue;
        } // 試し: すぐ下ろし、載せない
        const bool want = d->wanted();
        if (want) {
            d->idle_since = 0;
            // retry_at == 0 は「待たない」（起動から 24.85 日を越えると t - 0 が負になり、
            // 一度も失敗していない区画が載らなくなっていた。監査・低）
            if (((!d->sram) &&
                 ((!d->retry_at) || ((int32_t)(t - d->retry_at) >= 0))))
                load(d);
        } else if (d->sram) {
            if ((!d->idle_since))
                d->idle_since = ((t ? t : 1u));
            else if (((t - d->idle_since) >= DYN_IDLE_MS))
                unload(d);
        }
    }
}

unsigned dynload_count(void) {
    return N_MODS;
}
bool dynload_info(unsigned i, dynload_info_t *o) {
    if (((i >= N_MODS) || (!o)))
        return false;
    const dynmod_t *d = (&mods[i]);
    o->name = d->name;
    o->code_bytes = code_bytes(d);
    o->relocs = ((table_ok(d) ? d->rel[1] : 0u));
    o->tramps = (*d->tramp_count);
    o->in_sram = ((d->sram != NULL));
    o->sram = d->sram;
    o->loads = d->loads;
    o->unloads = d->unloads;
    o->skipped = d->skipped;
    return true;
}
#endif // SGNANO_DYNLOAD
