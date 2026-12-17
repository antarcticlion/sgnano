// 表示用メモリの動的配置（VRAM アロケータ）。仕様は SPEC_vram_alloc.md。
//
// SRAM の「.bss の終わり〜末尾」を1つのアリーナにして、次の2種類の寿命で配る。
//   VMEM_FIXED … 起動時に取って返さない。アリーナの**上**（SRAM の末尾、64KB 境界）から積み下げる。
//                大きな整列（DMA のリングなど）でも詰め物が出ない
//   VMEM_PLANE … 面を開くときに取り、閉じるときに返す。アリーナの**下**から先頭適合で取り、
//                返したら隣の空きと結合する
//
// 【決まりごと】
//   - 触るのは core0 の冷たい経路だけ（描画・割り込みから呼ばない。check_sram_funcs.py が見張る）
//   - 表示に使っている面のメモリは返さない（返すのは各モジュールの *_close が確かめる）
//   - 失敗は NULL で返す（黙って小さくしない）。理由は vmem_last_error() で読める
#ifndef SGNANO_MEM_VMEM_H
#define SGNANO_MEM_VMEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    VMEM_FIXED =
        0, // 起動時に取り、返さない。上の端から（後から取る永続状態は高位移動を使う）
    VMEM_PLANE,                       // 面。下（低位）から。返せる
    VMEM_PLANE_HIGH,                  // 面。空きの上の端（高位）から。返せる
    VMEM_HEAP_LOW = VMEM_PLANE,       // サイズを変えられるヒープを低位から
    VMEM_HEAP_HIGH = VMEM_PLANE_HIGH, // 同じく高位から
} vmem_life_t;

// アリーナを用意する。実機では起動の最初に vmem_init_default() を呼ぶ（リンカの __end__ / __HeapLimit を使う）。
// ホスト試験では任意の範囲を渡す
void vmem_init(uintptr_t base, uintptr_t limit);
void vmem_init_default(void);

// 確保。align は 2 のべき乗（4 未満は 4 にする）。name は表示用で、文字列は呼び出し側が持ち続けること。
// ヒープの置き場所は VMEM_HEAP_LOW（低位）か VMEM_HEAP_HIGH（高位）で選ぶ。
void *vmem_alloc(size_t bytes, size_t align, vmem_life_t life,
                 const char *name);
void *vmem_realloc(void *p, size_t bytes); // 伸縮。移ることがある（上の説明）
size_t vmem_block_size(
    const void *p); // データの大きさ（見張りを除く）。見つからなければ 0
// VMEM_PLANE / VMEM_PLANE_HIGH で取ったものだけ返せる。見張りの語が壊れていたら false（ログにも出す）
bool vmem_free(void *p);

size_t vmem_free_total(void); // 空きの合計（面の空き + 固定と面の間）
size_t
vmem_free_largest(void); // 最大の連続した空き（これより大きい面は取れない）
size_t vmem_arena_size(void);
size_t vmem_used(vmem_life_t life);
bool vmem_check(void); // すべての確保の見張りの語を確かめる。壊れていれば false
const char *vmem_last_error(void);
void vmem_print(void); // [mem] 一覧
// アリーナの全ブロック走査（2026-12-14、ABI 5.43 mem_walk 用）
typedef struct {
    uint32_t addr;
    uint32_t size;
    uint16_t kind;  // 0=free, 1=plane, 2=fixed
    uint16_t flags; // bit0=guard broken
    uint32_t align;
    char name[48];
} vmem_walk_entry_t;
uint32_t vmem_walk(vmem_walk_entry_t *out, uint32_t max, uint32_t *base_out,
                   uint32_t *limit_out);

// ---- SRAM のコンパクション（2026-11-03）----
// 動かせるブロックは所有者が登録する。moved() は新しい番地で呼ばれ、所有者は保存している
// ポインタをすべて更新する。表示・DMA・割り込みが触るブロックは登録しない（pinned）。
typedef void (*vmem_moved_fn)(void *new_p, void *user);
bool vmem_move_register(void *p, vmem_moved_fn moved, void *user);
// owner を明示して登録する（ファイラーの一覧は、ファイラーが終わっても動かせるようアプリのタスクを owner にする）。
// owner のタスクは vmem_compact_task_init() を済ませてあること。
bool vmem_move_register_as(void *p, vmem_moved_fn moved, void *user,
                           void *owner);
bool vmem_move_unregister(const void *p);
void vmem_compact_task_init(void); // タスクの開始時: SIGUSR1 のハンドラを付ける
void vmem_compact_point(
    void); // 安全点で呼ぶ（通知を受けたタスクがここで止まる）
bool vmem_compact_request(
    size_t need); // 大きな連続空きを作る（呼び手のブロックは動かさない）
// 呼び手が「いま SRAM のポインタをローカルに持っていない」ことを約束する版。
// 呼び手のブロックも動かす（待つあいだ呼び手はこの関数の中だけ）。診断・限られた経路用。
bool vmem_compact_request_here(size_t need);
typedef enum {
    VMEM_CMP_IDLE,
    VMEM_CMP_WAIT,
    VMEM_CMP_MOVE,
    VMEM_CMP_DONE,
    VMEM_CMP_ABORT
} vmem_cmp_state_t;
vmem_cmp_state_t vmem_compact_state(void);
uint32_t
vmem_compact_mutex_skips(void); // 排他ロック保持により安全点をスキップした回数

// ---- PSRAM のアリーナ（2026-10-04、SPEC_vram_alloc.md の P6）----
// 使い方は vmem_* と同じ。FB（起動時に固定）・CD の先読み（再生のあいだだけ）・書き込み試験などを配る。
// 返る番地は非キャッシュ窓（PSRAM_NOCACHE_BASE）。見張りの語は置かない（PSRAM への CPU の書き込みは
// 時間帯の決まりがあるため）。管理表は SRAM にある。core0 の冷たい経路からだけ呼ぶこと。
void pmem_init(uintptr_t base, uintptr_t limit);
void pmem_init_default(void); // psram_init() が通ってから呼ぶ（PSRAM 全体 8MB）
void *pmem_alloc(size_t bytes, size_t align, vmem_life_t life,
                 const char *name);
// 固定サイズのバッファを高位（固定領域の直下）から取る。高位は縮小だけできる。
static inline void *pmem_alloc_high(size_t bytes, size_t align,
                                    const char *name) {
    return pmem_alloc(bytes, align, VMEM_HEAP_HIGH, name);
}
// 伸縮。高位のブロックは大きくできない（縮小だけ）。移ることがある（vmem_realloc と同じ）。
void *pmem_realloc(void *p, size_t bytes);
size_t pmem_block_size(const void *p);
bool pmem_free(void *p);
size_t pmem_free_total(void);
size_t pmem_free_largest(void);
size_t pmem_arena_size(void);
size_t pmem_used(vmem_life_t life);
bool pmem_check(void);
const char *pmem_last_error(void);
void pmem_print(void); // [pmem] 一覧
uint32_t pmem_walk(vmem_walk_entry_t *out, uint32_t max, uint32_t *base_out,
                   uint32_t *limit_out);

// アリーナの排他を外から取る（2026-11-06）。appmem.c の記録の表などで使う。再入できる。戻り値を give に渡す
// 貸せる区画（2026-11-13、SRAM 不足 #78）: VGM の合成のオーバーレイの番地の範囲。ふだんはアリーナの中の使用中の区画で、ほかの確保が
// 空き不足で失敗したときだけ貸す。music.c が曲を鳴らす間だけ取り戻す（貸していれば範囲がまるごと空いているときだけ取り戻せる）
bool vmem_lend_setup(
    unsigned k, uintptr_t lo, uintptr_t hi,
    const char *idle);               // 起動時。k = 0 本体 / 1 OPL（番地の順）
uintptr_t vmem_lend_end(unsigned k); // 区画 k の終わり（見張りの語を含む）
bool vmem_lend_claim(unsigned k,
                     const char *owner); // 取り戻す。取れなければ false
void vmem_lend_release(unsigned k);      // 貸せる区画に戻す
unsigned
vmem_lend_state(unsigned k); // 0 無し / 1 貸せる / 2 貸している / 3 使っている
void vmem_lend_hold(
    bool on); // true の間は貸さない（大きい順に試す確保の 1 周目）
size_t vmem_lend_idle_bytes(void); // いま貸せる大きさ（0 = 貸せない）
bool vmem_lock_take(void);
void vmem_lock_give(bool held);

#endif
