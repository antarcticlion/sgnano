// GPIO と PIO2 のユーザー向けの口（2026-11-11、ABI 5.0）。説明は docs/sgx_abi.md §5.26。
// ファームの都合（PIO0 = 映像、PIO1 = 音源 0〜3、PIO2 = ユーザー）で、ユーザーが触れる PIO は PIO2 だけ。
// PIO2 は 1 つのプログラムが占有する。プログラムが終わると SM・命令メモリ・FIFO を片づける。
#ifndef SGNANO_GPIO_USERIO_H
#define SGNANO_GPIO_USERIO_H

#include <stdbool.h>
#include <stdint.h>

// ---- GPIO（SIO）。ピンは 0〜47 ----
// 空きピンは基板で違う: C ボードは GP34〜41（GPIO A0〜A7。42/43 = MIDI、44/45 = コンソール、46/47 = ADC）、
// F ボードは GP18〜43 を開放（44/45 = コンソール、46/47 = バックパック I2C）。
// C ボードは GP34〜41（42/43 = MIDI、46/47 = ADC、32/33 = バックパック I2C）。
// ファームが使っているピンは触らないこと。
int userio_gpio_init(unsigned pin); // SIO の入力、プル無し
int userio_gpio_set_dir(unsigned pin, bool out);
int userio_gpio_set_pull(unsigned pin, int pull);          // SGX_GPIO_PULL_*
int userio_gpio_set_function(unsigned pin, unsigned func); // SGX_GPIO_FUNC_*
void userio_gpio_put(unsigned pin, bool value);
bool userio_gpio_get(unsigned pin);

// ---- PIO2 ----
int userio_pio2_available(void); // このプログラムが使える（1）か
int userio_pio2_load(
    const uint16_t *insns,
    unsigned count); // 命令を載せる。戻り値は位置（0〜31）か -SGX_E*
int userio_pio2_insn(
    unsigned index, unsigned insn); // 載せる前の命令を 1 語ずつ置く（BASIC 用）
int userio_pio2_load_staged(
    unsigned count); // userio_pio2_insn で置いた命令を載せる
int userio_pio2_gpio_init(unsigned pin); // ピンを PIO2 の入力にする（16〜47）
int userio_pio2_sm_claim(unsigned sm);   // SM をこのプログラムのものにする
int userio_pio2_sm_unclaim(unsigned sm);
int userio_pio2_sm_config(unsigned sm, unsigned offset, unsigned clkdiv_int,
                          unsigned clkdiv_frac8, unsigned wrap_top,
                          unsigned wrap_bottom, unsigned fifo_join);
int userio_pio2_sm_pins(unsigned sm, unsigned out_base, unsigned out_count,
                        unsigned set_base, unsigned set_count, unsigned in_base,
                        unsigned sideset_base, unsigned sideset_count,
                        unsigned sideset_opt, unsigned sideset_pindirs,
                        unsigned jmp_pin);
int userio_pio2_sm_shift(unsigned sm, unsigned out_dir, unsigned out_auto,
                         unsigned out_thresh, unsigned in_dir, unsigned in_auto,
                         unsigned in_thresh);
int userio_pio2_sm_clkdiv(unsigned sm, unsigned div_int, unsigned frac8);
int userio_pio2_sm_enable(unsigned sm, bool on);
void userio_pio2_sm_restart(unsigned sm);
void userio_pio2_sm_clear_fifos(unsigned sm);
void userio_pio2_sm_exec(unsigned sm, unsigned insn);
int userio_pio2_sm_put(unsigned sm,
                       uint32_t value); // 1 = 入れた、0 = TX FIFO が一杯
int userio_pio2_sm_get(unsigned sm,
                       uint32_t *value); // 1 = 取れた、0 = RX FIFO が空
unsigned userio_pio2_sm_tx_level(unsigned sm);
unsigned userio_pio2_sm_rx_level(unsigned sm);
bool userio_pio2_sm_tx_full(unsigned sm);
bool userio_pio2_sm_rx_empty(unsigned sm);
int userio_pio2_sm_set_pins(unsigned sm, unsigned base, uint32_t values,
                            unsigned count);
int userio_pio2_sm_set_pindirs(unsigned sm, unsigned base, uint32_t dirs,
                               unsigned count);
void userio_pio2_sm_drain_tx(unsigned sm);
uint32_t userio_pio2_irq_flags(void);
void userio_pio2_irq_clear(uint32_t mask);

// ---- 複数 PIO 選択（2026-12-20、ABI 5.50。sgcore では PIO0〜2 のすべてが使える）----
uint32_t userio_pio_available_mask(void); // bit0=PIO0, bit1=PIO1, bit2=PIO2
int userio_pio_select(int pio_idx); // 0..2 を選択（負なら現在の番号を返す）
int userio_pio_set_gpio_base(unsigned pio_idx, unsigned base); // 0 または 16

// ---- MCULINK（2026-12-20、ABI 5.51）----
struct sgx_mculink_cfg;
struct sgx_mculink_stats;
bool userio_pin_ok(unsigned pin);
void userio_mculink_init(void);
int userio_mculink_open(const struct sgx_mculink_cfg *cfg);
int userio_mculink_close(int handle);
int userio_mculink_poll(int handle);
int userio_mculink_send(int handle, const void *data, uint32_t len);
int userio_mculink_recv(int handle, void *buf, uint32_t max_len);
int userio_mculink_state(int handle);
int userio_mculink_mtu(int handle);
int userio_mculink_tx_space(int handle);
int userio_mculink_stats(int handle, struct sgx_mculink_stats *out);
void userio_mculink_release(int owner);

// いまの持ち主の番号（SGX のプログラム番号。Ruby / Python のように SGX の外で走るものは -2）
int userio_current_owner(void);
// プログラムが終わるとき（sgx.c の prog_cleanup、Ruby/Python の実行の終わり）に、その持ち主の PIO2 を片づける
void userio_pio2_release(int owner);

#endif
