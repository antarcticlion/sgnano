// sgcore（2026-12-19）: 画面・音・MIDI の無いヘッドレス構成の中の口。
// 説明は docs/notes/sgcore.md
#ifndef SGCORE_H
#define SGCORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef SGCORE_UART_TX
#define SGCORE_UART_TX 44
#endif
#ifndef SGCORE_UART_RX
#define SGCORE_UART_RX 45
#endif
#ifndef SGCORE_UART_BAUD
#define SGCORE_UART_BAUD 921600
#endif

// タスクの優先度（小さいほど高い）
#define PRIO_CONSOLE 4u
#define PRIO_DISK 10u
#define PRIO_SHELL 20u

// ---- コンソール（console.c）: 1 本の UART をシェルとデバッグログで分け合う ----
void con_init(void);                 // UART・DMA。RTOS の前に呼ぶ
void con_start_task(void);           // 受け渡しのタスク
void con_shell_ready(void);          // ここからシェルの表示にする
void con_show_log(void);             // ログの表示へ（dmesg -f）
void con_shell_write(const char *s, uint32_t n); // ログの表示中は待つ
void con_panic(void);                // 以後の printf は UART へ直に出す
uint32_t con_log_first(void);        // 環に残っているログの先頭の通し番号
uint32_t con_log_read(uint32_t *pos, char *out, uint32_t max);
void con_log_clear(void);
void con_key_clear(void);
// UART を 1 つのタスクが生のバイトで使う（ZMODEM）。ほかの出力・キーは待つ
void con_raw_begin(void);
void con_raw_end(void);
int con_raw_getc(void); // -1 = 無い、-2 = 読む前に上書きされて捨てた
bool con_raw_avail(void);
void con_raw_put(const uint8_t *p, uint32_t n);
void con_raw_flush(void); // 線に出し終えるまで待つ
uint32_t con_raw_last_ms(void);
void con_remote_write(const char *s, uint32_t n); // 表示がどちらでも出す

// ---- ファイル転送（xfer.c）と遠隔コマンド（remote.c）----
bool xfer_receive(const char *dir, char *msg, unsigned n);
bool xfer_send(const char *path, char *msg, unsigned n);
#define REMOTE_MARK 0x1Eu
void remote_start_task(void);
bool remote_feed(uint8_t c);

// ---- メモリ（mem.c）: SRAM と PSRAM の置き場。PSRAM が無ければ SRAM で兼ねる ----
void mem_init(void);
void mem_add_psram(void);            // psram_probe が通ったあとで
void mem_start_lock(void); // mb_start の直前に（それまでは 1 本道なので鍵は要らない）
typedef struct {
    uint32_t total, free, largest, blocks;
} mem_stat_t;
void mem_stat(bool psram, mem_stat_t *o);
void mem_walk(bool psram,
              void (*fn)(void *user, uintptr_t addr, uint32_t bytes,
                         const char *name),
              void *user); // name が NULL なら空き

// ---- クロックと電圧（clock.c）----
void clock_peri_usb(void);
void clock_apply(void);     // S: の sgcore.cfg のとおりに（S: の用意のあと）
void clock_poll(void);      // 5 秒動いたら、その設定を良しとする
void clock_trial_end(void);
uint32_t clock_khz(void);
uint32_t clock_mv(void);
bool clock_fell_back(void); // 設定で起動できず、定格に戻した
uint32_t clock_qspi_div(uint32_t khz);
uint32_t clock_milli(const char *s);
const char *clock_bad(uint32_t khz, uint32_t mv);
void clock_parse(const char *text, uint32_t *khz, uint32_t *mv);
bool cfg_set(const char *text, const char *key, const char *val, char *out,
             uint32_t cap);
// PSRAM の CS の設定（同じ sgcore.cfg の psram = ）
#define PSRAM_CS_NONE (-1) // 使わない
#define PSRAM_CS_BAD (-2)  // 読めない・このチップに無い
#if PICO_RP2350A
#define PSRAM_CS_HAS_47 0
#define PSRAM_CS_CHOICES "gp0, gp8, gp19 or none"
#else
#define PSRAM_CS_HAS_47 1
#define PSRAM_CS_CHOICES "gp0, gp8, gp19, gp47 or none"
#endif
int psram_cs_value(const char *v);
int psram_cs_parse(const char *text);
int psram_cs_setting(void);     // この起動で読んだ値
// PSRAM の分周（psram_div = ）。0 = auto、1〜3、-1 = 読めない
#define PSRAM_DIV_CHOICES "auto, 1/1, 1/2 or 1/3"
int psram_div_value(const char *v);
int psram_div_parse(const char *text);
int psram_div_setting(void);
extern bool psram_div_fell_back; // 選んだ分周では使えず、auto にした
void psram_trial_begin(void);   // ここから 5 秒動かなければ、次は PSRAM なし
bool psram_trial_failed(void);
const char *psram_why(void);    // 使えなかった理由（使えていれば ""）
extern const char clock_cfg_template[];
#define SGCORE_CFG "S:/SystemSettings/sgcore.cfg"

// ---- PSRAM（psram_probe.c）----
bool psram_probe(void); // ID と読み書きで確かめる
extern uint8_t psram_id[3];
extern uint32_t psram_bytes;

// ---- フラッシュ（flash.c）----
void flash_park_init(void); // 参加するコアごとに。もう一方のコアを止める口
uint32_t flash_detect_size(void); // JEDEC ID から総容量を調べる（起動時に 1 回）
uint32_t flash_total_bytes(void);

// 起動理由の印（watchdog_hw->scratch[2]）
#define SGCORE_CRASH_MAGIC 0x53474352u
#define SGCORE_REBOOT_MAGIC 0x53475242u

// ---- ファイル（disk.c）----
void disk_init(void);       // RTOS の前に（S: の確かめとフォーマット）
void disk_start_task(void);
void app_wait_files(void);  // 下回りを進めて、少し待つ
void disk_sync(void);       // 書き溜めが無くなるまで待つ

// ---- 端末（term.c / rbterm_headless.c）----
bool term_ask_size(void);
void term_set_size(unsigned cols, unsigned rows);
void rbterm_init(void);

// ---- SGX / 言語実行 / GPIO・PIO（sgx_run.c / py_run.c / rb_run.c / api.c / userio_sgcore.c）----
void api_init(void);
void userio_init(void);
void userio_mculink_init(void);
bool userio_pin_ok(unsigned pin);
void sgx_init(void);
void py_init(void);
void rb_init(void);
bool rb_shell_is_child_busy(void);

extern const struct sgx_api sgcore_api; // api.c
#endif
