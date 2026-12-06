// コンソールの UART の受け取りのタスク（2026-10-23、ユーザーの指示）。
//
// 以前はアプリのループが 1 周ごとに getchar で UART の FIFO（32 バイト）を読んでいた。ループの 1 周は最長でほぼ 1 フレーム（約 16ms）あり、
// 921600 baud では FIFO が 0.35ms で埋まるので、32 バイトを越える行（遠隔コマンドの REN など）が一気に届くと後ろが落ちて答えが返らなかった。
//
// - 受け取りの割り込み（uartraw.c、優先度 0x60）がいつも FIFO を受け取りの環（512 バイト）へ移し、このタスクを起こす
// - このタスク（優先度 6: アプリ 8 より先、シーケンサー 4 より後）が環を読んで分ける:
//   0x1E で始まり改行で終わる行 = 遠隔コマンド -> 行の待ち行列（sgremote.c が取る）、それ以外 = キー -> キーの環（ansikey.c が読む）
// - ZMODEM の間（uartraw_on）は、割り込みが ZMODEM の環へ書き、このタスクは休む
// タスクと割り込みはアプリ時間の外にも走るので SRAM に置く（フラッシュの関数を呼ばない）
#include "input/uartcon.h"
#include "input/uartraw.h"
#include "rtos/m33beatos.h"
#include "pico.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#include <string.h>

#define MAGIC 0x1E
#define KEY_RING                                                               \
    512u // 2 のべき乗（長行ペースト・連続送信での取りこぼし防止、2026-11-26）
#define LINES                                                                  \
    4u // 行の待ち行列（遠隔コマンドは 1 つずつ答えを待つので、ふつう 1 つで足りる）
#define PARTIAL_US                                                             \
    2000000u // 行の途中で 2 秒来なければ捨てる（以前の sgremote.c と同じ）

volatile uint32_t uartcon_rx_drops, uartcon_key_drops, uartcon_line_drops;

static mb_task_t con_tcb;
static uint32_t con_stack[192]
    __attribute__((aligned(8))); // 768 バイト（行の組み立ては静的な変数で）

static uint8_t key_ring[KEY_RING];
static volatile uint32_t key_head,
    key_tail; // 書くのはタスク、読むのはアプリのタスク（どちらも core1）

static char line_buf[LINES][UARTCON_LINE_MAX];
static bool line_over[LINES];
static volatile uint32_t line_head, line_tail;

// 組み立て中の行
static char cur[UARTCON_LINE_MAX];
static unsigned cur_len;
static bool in_cmd, cur_over, skip_lf;
static uint32_t cur_t0;

static void __not_in_flash_func(put_key)(uint8_t c) {
    const uint32_t nh = (((key_head + 1u) & (KEY_RING - 1u)));
    if ((nh == key_tail)) {
        uartcon_key_drops++;
        return;
    }
    key_ring[key_head] = c;
    __dmb();
    key_head = nh;
}

static void __not_in_flash_func(publish)(void) {
    if (((line_head - line_tail) >= LINES)) {
        uartcon_line_drops++;
        return;
    }
    const uint32_t i = ((line_head % LINES));
    unsigned n = cur_len;
    while ((n && ((cur[(n - 1u)] == ' ') || (cur[(n - 1u)] == '\t'))))
        n--;
    if (((!n) && (!cur_over)))
        return; // 空の行は捨てる
    if (cur_over)
        n = 0;
    for (unsigned k = 0; (k < n); (k++))
        line_buf[i][k] = cur[k];
    line_buf[i][n] = 0;
    line_over[i] = cur_over;
    __dmb();
    line_head++;
}

static void __not_in_flash_func(feed)(int c) {
    if ((!in_cmd)) {
        if (skip_lf) {
            skip_lf = false;
            if ((c == '\n'))
                return;
        }
        if ((c == MAGIC)) {
            in_cmd = true;
            cur_len = 0;
            cur_over = false;
            cur_t0 = time_us_32();
            return;
        }
        put_key((uint8_t)c);
        return;
    }
    if (((c == '\n') || (c == '\r'))) {
        in_cmd = false;
        if ((c == '\r'))
            skip_lf = true;
        publish();
        return;
    }
    if ((c == MAGIC)) {
        cur_len = 0;
        cur_over = false;
        cur_t0 = time_us_32();
        return;
    } // 頭からやり直し
    if ((c == 0))
        return;
    if (((cur_len + 1u) < sizeof cur))
        cur[(cur_len++)] = (char)c;
    else
        cur_over = true;
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(con_task)(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take(
            (&uartraw_con_sem),
            100000); // 割り込みが起こす。100ms ごとにも見る（行の途中の時間切れ）
        mb_prof_count();
        if (uartraw_on)
            continue; // ZMODEM の間は休む（割り込みは ZMODEM の環へ書いている）
        int c;
        while (((c = uartraw_con_getc()) >= 0))
            feed(c);
        if ((in_cmd && ((time_us_32() - cur_t0) > PARTIAL_US))) {
            in_cmd = false;
            cur_len = 0;
            cur_over = false;
        }
    }
}

void uartcon_task_init(void) {
    uartraw_console_start(); // 受け取りの割り込みを入れる（core1 で呼ぶので core1 につながる。SDK の関数なのでタスクの中では呼ばない）
    mb_task_create((&con_tcb), "uart", con_task, NULL, con_stack,
                   sizeof con_stack, 12); // 優先度 12（2026-11-20 まで 6）
}

int uartcon_getkey(uint32_t wait_us) {
    const uint32_t t0 = time_us_32();
    for (;;) {
        if ((key_tail != key_head)) {
            const int c = key_ring[key_tail];
            __dmb();
            key_tail = (((key_tail + 1u) & (KEY_RING - 1u)));
            return c;
        }
        if (((time_us_32() - t0) >= wait_us))
            return -1;
        (void)mb_sleep_us(
            100); // エスケープ列の続きを待つ間はタスクに譲る（UART のタスクが走れるように）
    }
}

bool uartcon_take_line(char *out, unsigned n, bool *overflow) {
    if (((line_tail == line_head) || (!n)))
        return false;
    const uint32_t i = ((line_tail % LINES));
    unsigned k = 0;
    for (; (((k + 1u) < n) && line_buf[i][k]); (k++))
        out[k] = line_buf[i][k];
    out[k] = 0;
    *overflow = line_over[i];
    __dmb();
    line_tail++;
    return true;
}

// ZMODEM の終わり（uartraw_on がまだ true の間）に呼ぶ。組み立て中の行と待ち行列を捨てる。
// これをしないと、ZMODEM の前に途中だった行や、ZMODEM 中に捨てた PING の一部が残り、
// 終わったあとの遠隔コマンドが読めないことがある（2026-10-29）
void uartcon_reset(void) {
    line_head = ((line_tail = 0));
    key_head = ((key_tail = 0));
    cur_len = 0;
    in_cmd = false;
    cur_over = false;
    skip_lf = false;
}
