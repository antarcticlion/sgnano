// Core 0 サブタスク基盤（2026-11-24）
// Core 1 のタスクから起動し、Core 0 の描画・音声の空き時間（render_core0_loop のアイドル時）に
// プリエンプティブに動作するサブタスクを管理する。
//
// 優先度階層（Core 0）:
//   0x00: PIO0_IRQ_0 (vga_line_isr), UsageFault (c0_usagefault: サブタスクの STKOF 隔離)
//   0x40: DMA_IRQ_0  (fe_dma_isr: FB 取得 DMA)
//   0x80: TIMER0_IRQ_2 (snd_tick_isr: 音源 tick)
//   0xC0: SIO_IRQ_BELL (c0_bell_isr: Core 1 からの即時通知)
//   0xE0: SVCall (c0_svc: 描画ループ <-> サブタスク切替)
//   0xF0: PendSV (c0_pendsv: 割り込みからのサブタスク退避 -> 描画ループ復帰)
//
// 描画・FB 取得 DMA・S: フラッシュ書込が常に最優先。サブタスクはそれらの合間だけ走り、
// 描画要求・DMA 開始・モード切替要求・フラッシュ書込要求が来ると PendSV で即座に退避する。
#ifndef SGNANO_CORE0_C0TASK_H
#define SGNANO_CORE0_C0TASK_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define C0TASK_MAX 4u

// タスク状態（SGX_TASK_* / MB_T_* と揃える）
enum {
    C0T_FREE = 0,
    C0T_READY = 1,
    C0T_SLEEP = 3,
    C0T_DEAD = 4,
};

typedef struct c0task {
    // ---- アセンブリ（c0task_m33.S）から固定オフセットで参照（並びを変更しないこと）----
    uint32_t *sp;               // +0:  保存済み PSP
    uint32_t splim;             // +4:  PSPLIM（スタック下限）
    uint32_t dcp[6];            // +8:  RP2350 DCP 状態 (PXMD, PYMD, REFD)
    uint32_t dcp_saved;         // +32: 1 = dcp[] に保存済み
    uint32_t fault_cfsr;        // +36: サブタスク内 UsageFault 時の CFSR
    volatile uint8_t state;     // +40: C0T_*
    volatile uint8_t suspended; // +41: 1 = 一時停止
    volatile uint8_t kill_req;  // +42: 1 = 強制終了要求
    volatile uint8_t faulted;   // +43: 1 = UsageFault (STKOF 等) で異常終了
    // ---- C 側の管理情報 ----
    void (*fn)(void *);
    void *arg;
    void *user; // 上位層（SGX の struct sgx_task *）の紐付け
    uint8_t *stack;
    uint32_t stack_size;
    uint64_t wake_us;           // C0T_SLEEP の起床時刻 (TIMER0 time_us_64)
    volatile uint32_t run_us;   // 累計実行時間 (µs)
    volatile uint32_t switches; // 実行開始回数
    char name[16];
} c0task_t;

// 起動時に 1 回だけ呼ぶ（boot / render_init から: スピンロックと doorbell を確保）
void c0task_init(void);

// Core 0 の描画ループ開始直前に 1 回呼ぶ（独自ベクタ表・PendSV/SVC/UsageFault・doorbell 設定）
void c0task_core0_init(void);

// Core 1 側から呼ぶ: サブタスクの作成・制御・破棄
c0task_t *c0task_create(void (*fn)(void *), void *arg, void *user, void *stack,
                        uint32_t stack_bytes, const char *name);
void c0task_suspend(c0task_t *t);
void c0task_resume(c0task_t *t);
void c0task_kill(c0task_t *t);
bool c0task_is_dead(const c0task_t *t);
bool c0task_is_faulted(const c0task_t *t, uint32_t *cfsr_out);
void c0task_destroy(c0task_t *t); // DEAD 確認後にスロットを C0T_FREE へ戻す

// Core 1 -> Core 0 へ即時通知（doorbell。vga.c の core0_exec からも呼ぶ）
void c0task_kick(void);

// S: フラッシュ消去・書込中（sysdisk.c の qmi_op 前後）に Core 0 サブタスクを SRAM 側へ一時退避
void c0task_pause_qmi(void);
void c0task_resume_qmi(void);

// Core 0 サブタスク自身から呼ぶ API
void *c0task_current_user(void);
void c0task_yield(void);
void c0task_sleep_us(uint32_t us);
void c0task_exit_self(void);

// Core 0 -> Core 1 セマフォ起床通知（core1_bell_isr 経由で mb_sem_give_isr を呼ぶ。引数は mb_sem_t *）
void c0task_sem_give(void *sem);
void c0task_core1_bell_init(void);            // render_core1_init() から呼ぶ
void c0task_core1_bell_isr(uint32_t bell_in); // core1_bell_isr() から呼ぶ

// Core 0 の描画ループ・ISR から呼ぶ（すべて SRAM 配置）
bool c0task_run_idle(void); // 描画が暇なときに 1 スライス実行。実行したら true
void c0task_line_tick_isr(void); // vga_line_isr から毎ライン呼ぶ
void c0task_preempt_isr(void);   // fe_dma_isr から FB DMA 開始直後に呼ぶ

// 統計・タスク一覧（report.c / sgx.c の task_info 用）
extern volatile uint32_t c0task_total_run_us;

typedef struct {
    char name[16];
    uint8_t state;
    uint8_t current;
    uint8_t suspended;
    uint8_t qmi;
    uint32_t stack_size;
    const uint32_t *stack;
    uint32_t run_us;
    uint32_t switches;
} c0task_snap_t;
unsigned c0task_snapshot(c0task_snap_t *out, unsigned max);

#endif
