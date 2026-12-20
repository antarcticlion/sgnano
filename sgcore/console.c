// 1 本のシリアルをシェルとデバッグログで分け合う（2026-12-19）。
// - 受け取り: DMA が 8KB の環へ入れ続ける。フラッシュを消す 45ms の間も落とさ
//   ない
// - 送り: 4KB の環から DMA。ログ（printf）は別の 16KB の環に入り、UART へ出す
//   のはログの表示にしている間だけ。シェルの画面にログが混ざらない
// - Ctrl-[ でデバッグログへ、Ctrl-] でシェルへ（2026-12-19、ユーザー指示）。
//   ログは端末の代替画面に出すので、戻るとシェルの画面がそのまま残っている。
//   Ctrl-[ は ESC と同じ 1 バイト（0x1B）で、矢印キーなどの列の頭でもある。列は
//   続けて届くので、ESC のあと 50ms 何も来なければ Ctrl-[ とみなす
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "input/uartcon.h"
#include "pico/stdio/driver.h"
#include "pico/stdlib.h"
#include "ruby/rbchild.h"

// GP44/45 は UART0、GP26/27 は UART1（UART_AUX の並び）
#define UART_HW ((SGCORE_UART_TX == 26) ? uart1 : uart0)
#define RX_BITS 13u
#define RX_SIZE (1u << RX_BITS)
#define RX_LAP 0x08000000u // DMA の 1 回の数。RX_SIZE の倍数で、自分で始め直す
#define TX_SIZE 4096u
#define LOG_SIZE 16384u
#define KEY_SIZE 512u
#define KEY_TO_SHELL 0x1D // Ctrl-]
#define KEY_TO_LOG 0x1B   // Ctrl-[（= ESC）
#define ESC_ALONE_US 50000u
#define LOG_TAIL 3000u  // ログに切り替えたとき、さかのぼって出す量

static uint8_t rx_ring[RX_SIZE] __attribute__((aligned(RX_SIZE)));
static uint8_t tx_ring[TX_SIZE];
static char log_ring[LOG_SIZE];
static uint8_t key_ring[KEY_SIZE];
static int rx_ch, tx_ch;
static uint32_t rx_tail; // 読んだ数（RX_LAP で一周する通し番号）
static volatile uint32_t tx_head, tx_tail, tx_len; // 通し番号。tx_len = 送り中
static volatile uint32_t log_head, log_base;       // log_base = 消した所
static uint32_t log_shown;                         // UART へ出した所まで
static volatile uint32_t key_head, key_tail;
static volatile bool panic_mode;
static bool log_paused, shell_up;
static volatile bool view_log = true, want_log;
static spin_lock_t *lk;
static mb_task_t task;
static uint64_t stack[256];
static mb_mutex_t tx_mx;
static mb_mutex_t raw_mx; // 生で使うのは 1 度に 1 つのタスク
static volatile bool raw_want, raw_on; // raw_on はコンソールのタスクが立てる
static uint64_t raw_t0;
static uint32_t raw_ms;
volatile uint32_t uartcon_rx_drops, uartcon_key_drops, uartcon_line_drops;

// ---- 送り ----
// 送り終わった分を進め、残りがあれば次の DMA を始める。lk を持って呼ぶ
static void tx_kick(void) {
    if (dma_channel_is_busy((uint)tx_ch)) {
        // 途中まで出た分も空ける。区切り（最大 4KB）の終わりまで待つと、
        // 作る仕事と送る仕事が交互になって、線の半分の速さしか出ない
        const uint32_t left =
            ((dma_channel_hw_addr((uint)tx_ch)->transfer_count & 0x0FFFFFFFu));
        if ((left < tx_len)) {
            tx_tail += (tx_len - left);
            tx_len = left;
        }
        return;
    }
    tx_tail += tx_len;
    tx_len = 0;
    const uint32_t n = ((tx_head - tx_tail));
    if ((!n))
        return;
    const uint32_t at = ((tx_tail % TX_SIZE));
    tx_len = (((n < (TX_SIZE - at)) ? n : (TX_SIZE - at)));
    dma_channel_transfer_from_buffer_now((uint)tx_ch, (tx_ring + at), tx_len);
}
// 入るだけ入れて、入れた数を返す
static uint32_t tx_put(const char *s, uint32_t n) {
    const uint32_t irq = spin_lock_blocking(lk);
    tx_kick();
    const uint32_t room = ((TX_SIZE - (tx_head - tx_tail)));
    if ((n > room))
        n = room;
    for (uint32_t i = 0; (i < n); (i++))
        tx_ring[((tx_head + i) % TX_SIZE)] = (uint8_t)s[i];
    tx_head += n;
    tx_kick();
    spin_unlock(lk, irq);
    return n;
}
static void tx_all(const char *s, uint32_t n) {
    while (n) {
        const uint32_t k = tx_put(s, n);
        s += k;
        n -= k;
        if (n)
            (void)mb_sleep_us(2000);
    }
}
static void tx_str(const char *s) {
    tx_all(s, (uint32_t)strlen(s));
}

void con_shell_write(const char *s, uint32_t n) {
    while (n) {
        // ログを見ている間は、シェルの出力はここで待つ（捨てない）
        while ((view_log || raw_want))
            (void)mb_sleep_us(10000);
        mb_mutex_lock_always((&tx_mx));
        if (((!view_log) && (!raw_want))) {
            const uint32_t k = tx_put(s, n);
            s += k;
            n -= k;
        }
        (void)mb_mutex_unlock((&tx_mx));
        if (n)
            (void)mb_sleep_us(2000);
    }
}

// ---- ログ（printf の行き先）----
static void log_out(const char *s, int n) {
    if (panic_mode) {
        for (int i = 0; (i < n); (i++))
            uart_putc_raw(UART_HW, s[i]);
        return;
    }
    const uint32_t irq = spin_lock_blocking(lk);
    for (int i = 0; (i < n); (i++))
        log_ring[((log_head + (uint32_t)i) % LOG_SIZE)] = s[i];
    log_head += (uint32_t)n;
    spin_unlock(lk, irq);
}
static stdio_driver_t log_driver = {.out_chars = log_out};

uint32_t con_log_first(void) {
    const uint32_t h = log_head, b = log_base;
    return ((((h - b) > LOG_SIZE) ? (h - LOG_SIZE) : b));
}
uint32_t con_log_read(uint32_t *pos, char *out, uint32_t max) {
    const uint32_t irq = spin_lock_blocking(lk);
    const uint32_t first = con_log_first();
    if (((int32_t)((*pos) - first) < 0))
        *pos = first; // 追い越された分は飛ばす
    uint32_t n = ((log_head - (*pos)));
    if ((n > max))
        n = max;
    for (uint32_t i = 0; (i < n); (i++))
        out[i] = log_ring[(((*pos) + i) % LOG_SIZE)];
    *pos += n;
    spin_unlock(lk, irq);
    return n;
}
void con_log_clear(void) {
    log_base = log_head;
}

// ログを UART へ。改行は CR LF に直す
static void log_pump(void) {
    char b[128], o[256];
    for (unsigned guard = 0; (guard < 16u); (guard++)) {
        // 送りの環に空きができてから読む（待つ間もキーを見られるように）
        if (((TX_SIZE - (tx_head - tx_tail)) < sizeof o))
            return;
        const uint32_t n = con_log_read((&log_shown), b, sizeof b);
        if ((!n))
            return;
        uint32_t k = 0;
        for (uint32_t i = 0; (i < n); (i++)) {
            if ((b[i] == '\r'))
                continue;
            if ((b[i] == '\n'))
                o[(k++)] = '\r';
            o[(k++)] = b[i];
        }
        tx_all(o, k);
    }
}

static void enter_log(void) {
    mb_mutex_lock_always((&tx_mx)); // シェルの 1 回の書き込みの切れ目で替える
    view_log = true;
    (void)mb_mutex_unlock((&tx_mx));
    log_paused = false;
    tx_str("\x1b[?1049h\x1b[2J\x1b[H\x1b[7m debug log - Ctrl-] : shell, "
           "Space : pause, c : clear \x1b[0m\r\n");
    log_shown = con_log_first();
    if (((log_head - log_shown) > LOG_TAIL)) { // 終わりの方だけ、行の頭から
        log_shown = ((log_head - LOG_TAIL));
        char c;
        while ((con_log_read((&log_shown), (&c), 1) && (c != '\n')))
            ;
    }
}
static void leave_log(void) {
    tx_str("\x1b[0m\x1b[?1049l");
    view_log = false;
}
void con_shell_ready(void) {
    shell_up = true;
    while (view_log) // ここまでの起動のログを出し切ってから、タスクが替える
        (void)mb_sleep_us(2000);
}
void con_show_log(void) {
    want_log = true;
}

// ---- 受け取り ----
static void key_push(uint8_t c) {
    if (((key_head - key_tail) >= KEY_SIZE)) {
        uartcon_key_drops++;
        return;
    }
    key_ring[(key_head % KEY_SIZE)] = c;
    __dmb();
    key_head++;
}
static void log_key(uint8_t c) {
    if (((c == ' ') || (c == 's'))) {
        log_paused = (!log_paused);
        tx_str((log_paused ? "\x1b[7m paused - Space : go on \x1b[0m"
                           : "\r\x1b[K"));
    } else if ((c == 'c')) {
        con_log_clear();
        tx_str("\x1b[2J\x1b[H");
    } else if (((c == 'q') || (c == 0x03)))
        leave_log();
}
// ESC を 1 つ預かっている（まだ、単独か列の頭かが分からない）
static bool esc_held;
static uint64_t esc_at;
static uint8_t esc_skip; // ログの表示中に捨てている列: 1 = 2 字目、2 = 続き

static void on_byte(uint8_t c) {
    if ((!shell_up)) { // 起動中: 端末の大きさの答えなどもここへ来る
        key_push(c);
        return;
    }
    if (remote_feed(c)) // PC の道具からの行
        return;
    if ((c == KEY_TO_LOG)) { // 押し続けの連打は 1 回に数える
        esc_held = true;
        esc_at = mb_now_us();
        esc_skip = 0;
        return;
    }
    if (esc_held) { // 続きが来たので、列の頭だった
        esc_held = false;
        if (view_log)
            esc_skip = 1;
        else
            key_push(KEY_TO_LOG);
    }
    if ((c == KEY_TO_SHELL)) {
        esc_skip = 0;
        if (view_log)
            leave_log();
    } else if ((!view_log)) {
        if (rb_shell_is_child_busy()) {
            if ((c == 0x03)) {
                rb_shell_post_stop();
                return;
            }
            if ((c == 0x1A)) {
                rb_shell_post_susp();
                return;
            }
        }
        key_push(c);
    } else if (esc_skip) { // 矢印キーなどの字を、ログの操作と取り違えない
        if (((esc_skip == 1u) && ((c == '[') || (c == 'O'))))
            esc_skip = 2;
        else if (((esc_skip == 1u) || ((c >= '@') && (c <= '~'))))
            esc_skip = 0;
    } else
        log_key(c);
}
// 届いた分をすべて見たあとに呼ぶ（S: へ書く間の遅れを、単独と取り違えない）
static void esc_poll(void) {
    if (((!esc_held) || ((mb_now_us() - esc_at) < ESC_ALONE_US)))
        return;
    esc_held = false;
    if ((!view_log))
        enter_log();
}
// 受け取りの環から 1 字。-1 = まだ無い、-2 = 読む前に上書きされた（捨てた）。
// 上書きに気づかないと、別の周の字が混じる。ZMODEM は小包ごとに検査の値を
// 持つが位置は持たないので、境目が合うと誤った中身が通る（2026-12-20 に実機で
// 32KB が 31KB 先の中身になった）。届いた数は DMA の残りの数から分かる
static uint32_t rx_lag(void) {
    const uint32_t left =
        ((dma_channel_hw_addr((uint)rx_ch)->transfer_count & 0x0FFFFFFFu));
    const uint32_t lag = ((((RX_LAP - left) - rx_tail) & (RX_LAP - 1u)));
    return (((lag > (RX_LAP / 2u)) ? 0u : lag)); // 書き先の番地のほうが先に進む
}
static bool rx_any(void) {
    // 環の頭は DMA の書き先の番地から（大きさは 2 のべき乗に整列）
    const uint32_t w = (((uint32_t)dma_channel_hw_addr((uint)rx_ch)->write_addr -
                         (uint32_t)(uintptr_t)rx_ring));
    return (((((w ^ rx_tail) % RX_SIZE) != 0) || (rx_lag() >= RX_SIZE)));
}
static int rx_take(void) {
    if ((!rx_any()))
        return -1;
    const uint8_t c = rx_ring[(rx_tail % RX_SIZE)];
    __dmb();
    const uint32_t lag = rx_lag(); // 読んだあとで見る（読む間の上書きも）
    if ((lag >= RX_SIZE)) {
        rx_tail = (((rx_tail + lag) % RX_LAP));
        uartcon_rx_drops += lag;
        return -2;
    }
    rx_tail = (((rx_tail + 1u) % RX_LAP));
    return c;
}
static void rx_pump(void) {
    for (int c; ((c = rx_take()) != -1);)
        if ((c >= 0))
            on_byte((uint8_t)c);
}

static void con_task(void *arg) {
    (void)arg;
    bool first = true;
    for (;;) {
        if (raw_want) { // 受け取りの環を渡して、終わるまで手を出さない
            raw_on = true;
            while (raw_want) {
                clock_poll();
                (void)mb_sleep_us(2000);
            }
            raw_on = false;
        }
        rx_pump();
        esc_poll();
        if (want_log) {
            want_log = false;
            if ((!view_log))
                enter_log();
        }
        if ((view_log && (!log_paused)))
            log_pump();
        if (((first && shell_up) && (log_shown == log_head))) {
            first = false; // 起動のログは端末に残したまま、シェルへ
            view_log = false;
        }
        const uint32_t irq = spin_lock_blocking(lk);
        tx_kick();
        spin_unlock(lk, irq);
        clock_poll();
        (void)mb_sleep_us(2000);
    }
}

// ---- 生で使う ----
void con_raw_begin(void) {
    mb_mutex_lock_always((&raw_mx));
    mb_mutex_lock_always((&tx_mx)); // シェルの 1 回の書き込みの切れ目で
    raw_want = true;
    (void)mb_mutex_unlock((&tx_mx));
    while ((!raw_on))
        (void)mb_sleep_us(500);
    raw_t0 = mb_now_us();
}
void con_raw_end(void) {
    raw_ms = (uint32_t)((mb_now_us() - raw_t0) / 1000u);
    raw_want = false;
    while (raw_on)
        (void)mb_sleep_us(500);
    (void)mb_mutex_unlock((&raw_mx));
}
uint32_t con_raw_last_ms(void) {
    return raw_ms;
}
bool con_raw_avail(void) {
    return rx_any();
}
int con_raw_getc(void) {
    return rx_take();
}
void con_raw_put(const uint8_t *p, uint32_t n) {
    tx_all((const char *)p, n);
}
void con_raw_flush(void) {
    for (;;) {
        const uint32_t irq = spin_lock_blocking(lk);
        tx_kick();
        const bool left = ((tx_head != tx_tail));
        spin_unlock(lk, irq);
        if ((!left))
            break;
        (void)mb_sleep_us(200);
    }
    uart_tx_wait_blocking(UART_HW); // FIFO の残り（32 字、0.4ms まで）
}
void con_remote_write(const char *s, uint32_t n) {
    mb_mutex_lock_always((&tx_mx));
    tx_all(s, n);
    (void)mb_mutex_unlock((&tx_mx));
}

// ansikey.c が読む口。wait_us まで待つ
int uartcon_getkey(uint32_t wait_us) {
    const uint64_t until = ((mb_now_us() + wait_us));
    while ((key_head == key_tail)) {
        if ((mb_now_us() >= until))
            return -1;
        (void)mb_sleep_us(500);
    }
    const int c = key_ring[(key_tail % KEY_SIZE)];
    __dmb();
    key_tail++;
    return c;
}
void con_key_clear(void) {
    key_tail = key_head;
}

void con_init(void) {
    uart_init(UART_HW, SGCORE_UART_BAUD);
    gpio_set_function(SGCORE_UART_TX, UART_FUNCSEL_NUM(UART_HW, SGCORE_UART_TX));
    gpio_set_function(SGCORE_UART_RX, UART_FUNCSEL_NUM(UART_HW, SGCORE_UART_RX));
    gpio_pull_up(SGCORE_UART_RX); // 線がつながっていないときに字が来ないように
    lk = spin_lock_init((uint)spin_lock_claim_unused(true));
    rx_ch = dma_claim_unused_channel(true);
    tx_ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)rx_ch);
    channel_config_set_transfer_data_size((&c), DMA_SIZE_8);
    channel_config_set_read_increment((&c), false);
    channel_config_set_write_increment((&c), true);
    channel_config_set_ring((&c), true, RX_BITS);
    channel_config_set_dreq((&c), uart_get_dreq(UART_HW, false));
    dma_channel_configure((uint)rx_ch, (&c), rx_ring,
                          (&uart_get_hw(UART_HW)->dr),
                          dma_encode_transfer_count_with_self_trigger(RX_LAP),
                          true);
    c = dma_channel_get_default_config((uint)tx_ch);
    channel_config_set_transfer_data_size((&c), DMA_SIZE_8);
    channel_config_set_read_increment((&c), true);
    channel_config_set_write_increment((&c), false);
    channel_config_set_dreq((&c), uart_get_dreq(UART_HW, true));
    dma_channel_configure((uint)tx_ch, (&c), (&uart_get_hw(UART_HW)->dr),
                          tx_ring, 0, false);
    stdio_set_driver_enabled((&log_driver), true);
}
void con_start_task(void) {
    mb_mutex_init((&tx_mx), "console");
    mb_mutex_init((&raw_mx), "raw console");
    (void)mb_task_create((&task), "console", con_task, NULL, stack,
                         sizeof stack, PRIO_CONSOLE);
}
void con_panic(void) {
    panic_mode = true;
    dma_channel_abort((uint)tx_ch);
    // 止まる前のログの終わりも出す（何をしていたかが分かるように）
    uint32_t p = ((log_head - con_log_first()));
    p = ((log_head - ((p > 1500u) ? 1500u : p)));
    uart_puts(UART_HW, "\r\n\x1b[0m---- sgcore stopped. last log: ----\r\n");
    for (; (p != log_head); (p++)) {
        if ((log_ring[(p % LOG_SIZE)] == '\n'))
            uart_putc_raw(UART_HW, '\r');
        uart_putc_raw(UART_HW, log_ring[(p % LOG_SIZE)]);
    }
}
