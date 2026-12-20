// GPIO と PIO2 のユーザー向けの口（2026-11-11、ABI 5.0）。説明は userio.h と docs/sgx_abi.md §5.26。
// PIO2 は 1 つのプログラムが占有する。SGX のプログラムが終わると sgx.c の prog_cleanup が
// userio_pio2_release() を呼び、SM・命令メモリ・FIFO を片づける。
#include "gpio/userio.h"
#include "sgx/sgx.h"
#include "sgx_api.h"

#include "audio/audio.h"
#include "board/board.h"
#include "midi/midi.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/platform_defs.h"

#include <string.h>

#define PIO2_GPIO_BASE 16u
#define PIO2_PIN_MIN PIO2_GPIO_BASE
#define PIO2_PIN_MAX (NUM_BANK0_GPIOS - 1u)
#define PIO2_SM_MAX 4u
#define PIO2_INSNS 32u

static PIO const PIO2 = pio2;

static int owner = -1;   // この PIO2 を持っている SGX のプログラム番号
static uint32_t sm_mask; // このプログラムが取った SM（bit 0〜3）
static pio_sm_config cfg[PIO2_SM_MAX];
static bool cfg_ready[PIO2_SM_MAX];
static uint16_t staged[PIO2_INSNS]; // BASIC など、配列を渡せない言語用の置き場
static unsigned staged_n;
static uint64_t
    user_pio_pins; // userio_pio2_gpio_init で PIO2 に渡したピン（片づけで戻す）

// ファームが使っているピンは触らせない（2026-11-13 精査: 以前は 0〜47 のどれでも動かせ、GP0 = PSRAM の CS や
// 映像・音・コンソールのピンを書き換えると、表示も PSRAM も止まった）。基板ごとの割り付けは CLAUDE.md のピンの表
static bool fw_pin(unsigned pin) {
    if ((pin <= 17u))
        return true; // PSRAM CS・RGB・HSYNC・VSYNC
    if (((pin == 44u) || (pin == 45u)))
        return true; // コンソールの UART0
    if (board_is_f()) {
        // F ボード: GP18〜43 はユーザーに開放。GP46/47 はバックパックの I2C。
        if (((pin == 46u) || (pin == 47u)))
            return true;
        return false;
    }
    // C ボード
    const unsigned v = audio_voice_count();
    const unsigned a_end =
        ((18u + (3u * ((v < 4u) ? v : 4u)))); // PT8211 ボイス 0..3（GP18〜29）
    if ((pin < a_end))
        return true;
    if (((pin >= 30u) && (pin <= 33u)))
        return true; // KEY・RESERVED
    if ((((pin == 42u) || (pin == 43u)) && midi_available()))
        return true; // MIDI
    if (((pin == 46u) || (pin == 47u)))
        return true; // ADC L/R（音の入力）
    return false;
}
static bool pin_ok(unsigned pin) {
    return (((pin < NUM_BANK0_GPIOS) && (!fw_pin(pin))));
}
bool userio_pin_ok(unsigned pin) {
    return pin_ok(pin);
}
static bool pio2_pin_ok(unsigned pin) {
    return (((pin >= PIO2_PIN_MIN) && (pin <= PIO2_PIN_MAX)));
} // PIO の設定の範囲（駆動は pin_ok で見る）

static bool range_ok(unsigned base, unsigned count) {
    if ((!count))
        return true;
    return ((((count <= 32u) && pio2_pin_ok(base)) &&
             ((base + count) <= (PIO2_GPIO_BASE + 32u))));
}

int userio_current_owner(void) {
    const int id = sgx_current_program_id();
    return (
        ((id >= 0)
             ? id
             : -2)); // -2 = SGX の外（ファイラーから走らせた Ruby / Python）
}

static int claim_current(void) {
    const int id = userio_current_owner();
    if ((owner == id))
        return 0;
    if ((owner != -1))
        return -SGX_EBUSY; // ほかのプログラム・インタープリタが使っている
    if ((audio_voice_count() > 4u))
        return -SGX_EBUSY; // 5 声以上では音源が PIO2 を使う
#if PICO_PIO_USE_GPIO_BASE
    if ((pio_set_gpio_base(PIO2, PIO2_GPIO_BASE) != PICO_OK))
        return -SGX_EIO;
#endif
    owner = id;
    sm_mask = 0;
    staged_n = 0;
    memset(cfg_ready, 0, sizeof cfg_ready);
    return 0;
}

static bool owned_sm(
    unsigned
        sm) { // 取ったのがいまのプログラムでなければ触らせない（2026-11-13 精査）
    return (
        ((((sm < PIO2_SM_MAX) && (sm_mask & (1u << sm))) && (owner != -1)) &&
         (owner == userio_current_owner())));
}

static void cfg_reset(unsigned sm) {
    pio_sm_config c = pio_get_default_sm_config();
    // PIO2 の GPIOBASE は 16。使わないピンも 16 にしておく（0〜15 を指す設定は PIO が受け付けない）
    sm_config_set_out_pins((&c), PIO2_GPIO_BASE, 0);
    sm_config_set_set_pins((&c), PIO2_GPIO_BASE, 0);
    sm_config_set_in_pins((&c), PIO2_GPIO_BASE);
    sm_config_set_sideset((&c), 0, false, false);
    sm_config_set_sideset_pins((&c), PIO2_GPIO_BASE);
    sm_config_set_jmp_pin((&c), PIO2_GPIO_BASE);
    cfg[sm] = c;
    cfg_ready[sm] = true;
}

static int cfg_apply(unsigned sm) {
    const int rc = pio_sm_set_config(PIO2, sm, (&cfg[sm]));
    return (((rc == PICO_OK) ? 0
                             : ((rc == PICO_ERROR_BAD_ALIGNMENT) ? -SGX_EINVAL
                                                                 : -SGX_EIO)));
}

// ---- GPIO ----
int userio_gpio_init(unsigned pin) {
    if ((!pin_ok(pin)))
        return -SGX_EINVAL;
    gpio_init(pin);
    return 0;
}

int userio_gpio_set_dir(unsigned pin, bool out) {
    if ((!pin_ok(pin)))
        return -SGX_EINVAL;
    gpio_set_dir(pin, (out ? GPIO_OUT : GPIO_IN));
    return 0;
}

int userio_gpio_set_pull(unsigned pin, int pull) {
    if ((((!pin_ok(pin)) || (pull < 0)) || (pull > 2)))
        return -SGX_EINVAL;
    if ((pull == 0))
        gpio_disable_pulls(pin);
    else if ((pull == 1))
        gpio_pull_up(pin);
    else
        gpio_pull_down(pin);
    return 0;
}

int userio_gpio_set_function(unsigned pin, unsigned func) {
    if (((!pin_ok(pin)) ||
         ((func > 11u) && (func != (unsigned)GPIO_FUNC_NULL))))
        return -SGX_EINVAL;
    gpio_set_function(pin, (gpio_function_t)func);
    return 0;
}

void userio_gpio_put(unsigned pin, bool value) {
    if (pin_ok(pin))
        gpio_put(pin, value);
}

bool userio_gpio_get(unsigned pin) {
    return (((pin < NUM_BANK0_GPIOS) &&
             gpio_get(pin))); // 読むだけならファームのピンでもよい
}

// ---- PIO2 ----
uint32_t userio_pio_available_mask(void) {
    return ((audio_voice_count() > 4u) ? 0u : 0x4u);
}
int userio_pio_select(int pio_idx) {
    if ((pio_idx < 0))
        return 2;
    return ((pio_idx == 2) ? 2 : -SGX_ENODEV);
}
int userio_pio_set_gpio_base(unsigned pio_idx, unsigned base) {
    if (((pio_idx != 2u) || (base != PIO2_GPIO_BASE)))
        return -SGX_EINVAL;
    return 0;
}
int userio_pio2_available(void) {
    if ((audio_voice_count() > 4u))
        return 0;
    const int id = userio_current_owner();
    return (((owner == -1) || (owner == id)));
}

int userio_pio2_load(const uint16_t *insns, unsigned count) {
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((((!insns) || (count < 1u)) || (count > PIO2_INSNS)))
        return -SGX_EINVAL;
    pio_program_t p = {
        .instructions = insns,
        .length = (uint8_t)count,
        .origin = -1,
        .pio_version = PICO_PIO_VERSION,
#if PICO_PIO_VERSION > 0
        .used_gpio_ranges = 0,
#endif
    };
    if ((!pio_can_add_program(PIO2, (&p))))
        return -SGX_ENOMEM;
    const int off = pio_add_program(PIO2, (&p));
    return (((off < 0) ? -SGX_ENOMEM : off));
}

int userio_pio2_insn(unsigned index, unsigned insn) {
    const int rc = claim_current();
    if (rc)
        return rc;
    if (((index >= PIO2_INSNS) || (insn > 0xFFFFu)))
        return -SGX_EINVAL;
    staged[index] = (uint16_t)insn;
    if (((index + 1u) > staged_n))
        staged_n = ((index + 1u));
    return 0;
}

int userio_pio2_load_staged(unsigned count) {
    const int rc = claim_current();
    if (rc)
        return rc;
    if (((count < 1u) || (count > staged_n)))
        return -SGX_EINVAL;
    return userio_pio2_load(staged, count);
}

int userio_pio2_gpio_init(unsigned pin) {
    const int rc = claim_current();
    if (rc)
        return rc;
    if (((!pio2_pin_ok(pin)) || (!pin_ok(pin))))
        return -SGX_EINVAL;
    gpio_init(pin);
    pio_gpio_init(PIO2, pin);
    user_pio_pins |= ((1ull << pin));
    return 0;
}

int userio_pio2_sm_claim(unsigned sm) {
    if ((sm >= PIO2_SM_MAX))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if (owned_sm(sm))
        return 0;
    if (pio_sm_is_claimed(PIO2, sm))
        return -SGX_EBUSY;
    pio_sm_claim(PIO2, sm);
    sm_mask |= ((1u << sm));
    cfg_ready[sm] = false;
    return 0;
}

int userio_pio2_sm_unclaim(unsigned sm) {
    if ((sm >= PIO2_SM_MAX))
        return -SGX_EINVAL;
    const int id = userio_current_owner();
    if (((owner != id) || (!owned_sm(sm))))
        return -SGX_EINVAL;
    pio_sm_set_enabled(PIO2, sm, false);
    pio_sm_clear_fifos(PIO2, sm);
    pio_sm_unclaim(PIO2, sm);
    sm_mask &= (~(1u << sm));
    cfg_ready[sm] = false;
    return 0;
}

int userio_pio2_sm_config(unsigned sm, unsigned offset, unsigned clkdiv_int,
                          unsigned clkdiv_frac8, unsigned wrap_top,
                          unsigned wrap_bottom, unsigned fifo_join) {
    if ((((((((((sm >= PIO2_SM_MAX) || (offset >= PIO2_INSNS)) ||
               (clkdiv_int > 0xFFFFu)) ||
              (clkdiv_frac8 > 0xFFu)) ||
             ((clkdiv_int == 0u) && (clkdiv_frac8 != 0u))) ||
            (wrap_top >= PIO2_INSNS)) ||
           (wrap_bottom >= PIO2_INSNS)) ||
          (wrap_top < wrap_bottom)) ||
         (fifo_join > (unsigned)PIO_FIFO_JOIN_RX)))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    cfg_reset(sm);
    sm_config_set_clkdiv_int_frac8((&cfg[sm]), clkdiv_int,
                                   (uint8_t)clkdiv_frac8);
    sm_config_set_wrap((&cfg[sm]), wrap_bottom, wrap_top);
    sm_config_set_fifo_join((&cfg[sm]), (enum pio_fifo_join)fifo_join);
    const int irc = pio_sm_init(PIO2, sm, offset, (&cfg[sm]));
    return (
        ((irc == PICO_OK)
             ? 0
             : ((irc == PICO_ERROR_BAD_ALIGNMENT) ? -SGX_EINVAL : -SGX_EIO)));
}

int userio_pio2_sm_pins(unsigned sm, unsigned out_base, unsigned out_count,
                        unsigned set_base, unsigned set_count, unsigned in_base,
                        unsigned sideset_base, unsigned sideset_count,
                        unsigned sideset_opt, unsigned sideset_pindirs,
                        unsigned jmp_pin) {
    if (((((((((sm >= PIO2_SM_MAX) || (!range_ok(out_base, out_count))) ||
              (!range_ok(set_base, set_count))) ||
             (!pio2_pin_ok(in_base))) ||
            (sideset_count > 5u)) ||
           (sideset_count &&
            ((!pio2_pin_ok(sideset_base)) ||
             ((sideset_base + sideset_count) > (PIO2_GPIO_BASE + 32u))))) ||
          (sideset_opt && (!sideset_count))) ||
         (!pio2_pin_ok(jmp_pin))))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    if ((!cfg_ready[sm]))
        cfg_reset(sm);
    sm_config_set_out_pins((&cfg[sm]), (out_count ? out_base : PIO2_GPIO_BASE),
                           out_count);
    sm_config_set_set_pins((&cfg[sm]), (set_count ? set_base : PIO2_GPIO_BASE),
                           set_count);
    sm_config_set_in_pins((&cfg[sm]), in_base);
    sm_config_set_sideset((&cfg[sm]), sideset_count, (sideset_opt != 0u),
                          (sideset_pindirs != 0u));
    sm_config_set_sideset_pins((&cfg[sm]),
                               (sideset_count ? sideset_base : PIO2_GPIO_BASE));
    sm_config_set_jmp_pin((&cfg[sm]), jmp_pin);
    return cfg_apply(sm);
}

int userio_pio2_sm_shift(unsigned sm, unsigned out_dir, unsigned out_auto,
                         unsigned out_thresh, unsigned in_dir, unsigned in_auto,
                         unsigned in_thresh) {
    if ((((((((sm >= PIO2_SM_MAX) || (out_dir > 1u)) || (in_dir > 1u)) ||
            (out_thresh < 1u)) ||
           (out_thresh > 32u)) ||
          (in_thresh < 1u)) ||
         (in_thresh > 32u)))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    if ((!cfg_ready[sm]))
        cfg_reset(sm);
    sm_config_set_out_shift((&cfg[sm]), (out_dir == 0u), (out_auto != 0u),
                            out_thresh);
    sm_config_set_in_shift((&cfg[sm]), (in_dir == 0u), (in_auto != 0u),
                           in_thresh);
    return cfg_apply(sm);
}

int userio_pio2_sm_clkdiv(unsigned sm, unsigned div_int, unsigned frac8) {
    if (((((sm >= PIO2_SM_MAX) || (div_int > 0xFFFFu)) || (frac8 > 0xFFu)) ||
         ((div_int == 0u) && (frac8 != 0u))))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    if ((!cfg_ready[sm]))
        cfg_reset(sm);
    sm_config_set_clkdiv_int_frac8((&cfg[sm]), div_int, (uint8_t)frac8);
    return cfg_apply(sm);
}

int userio_pio2_sm_enable(unsigned sm, bool on) {
    if ((sm >= PIO2_SM_MAX))
        return -SGX_EINVAL;
    const int rc = claim_current();
    if (rc)
        return rc;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    pio_sm_set_enabled(PIO2, sm, on);
    return 0;
}

void userio_pio2_sm_restart(unsigned sm) {
    if (((sm < PIO2_SM_MAX) && owned_sm(sm)))
        pio_sm_restart(PIO2, sm);
}

void userio_pio2_sm_clear_fifos(unsigned sm) {
    if (((sm < PIO2_SM_MAX) && owned_sm(sm)))
        pio_sm_clear_fifos(PIO2, sm);
}

void userio_pio2_sm_exec(unsigned sm, unsigned insn) {
    if (((sm < PIO2_SM_MAX) && owned_sm(sm)))
        pio_sm_exec(PIO2, sm, (uint16_t)insn);
}

int userio_pio2_sm_put(unsigned sm, uint32_t value) {
    if (((sm >= PIO2_SM_MAX) || (!owned_sm(sm))))
        return -SGX_EINVAL;
    if (pio_sm_is_tx_fifo_full(PIO2, sm))
        return 0;
    pio_sm_put(PIO2, sm, value);
    return 1;
}

int userio_pio2_sm_get(unsigned sm, uint32_t *value) {
    if ((((sm >= PIO2_SM_MAX) || (!owned_sm(sm))) || (!value)))
        return -SGX_EINVAL;
    if (pio_sm_is_rx_fifo_empty(PIO2, sm))
        return 0;
    *value = pio_sm_get(PIO2, sm);
    return 1;
}

unsigned userio_pio2_sm_tx_level(unsigned sm) {
    return ((((sm < PIO2_SM_MAX) && owned_sm(sm))
                 ? pio_sm_get_tx_fifo_level(PIO2, sm)
                 : 0u));
}

unsigned userio_pio2_sm_rx_level(unsigned sm) {
    return ((((sm < PIO2_SM_MAX) && owned_sm(sm))
                 ? pio_sm_get_rx_fifo_level(PIO2, sm)
                 : 0u));
}

bool userio_pio2_sm_tx_full(unsigned sm) {
    return ((((sm < PIO2_SM_MAX) && owned_sm(sm)) &&
             pio_sm_is_tx_fifo_full(PIO2, sm)));
}

bool userio_pio2_sm_rx_empty(unsigned sm) {
    return ((((sm >= PIO2_SM_MAX) || (!owned_sm(sm))) ||
             pio_sm_is_rx_fifo_empty(PIO2, sm)));
}

static int set_pins_common(unsigned sm, unsigned base, uint32_t values,
                           unsigned count, bool dirs) {
    if (((sm >= PIO2_SM_MAX) || (!range_ok(base, count))))
        return -SGX_EINVAL;
    if ((!owned_sm(sm)))
        return -SGX_EINVAL;
    if ((!count))
        return 0;
    // SDK 2.x の *_with_mask64 は絶対のピン番号のマスクを受け、中で GPIO ベース（16）を引く（2026-11-13: 32 ビット版へ
    // 自分で 16 を引いた相対のマスクを渡していて二重に引かれ、GP34 が GP18 のビットになり、ピンの向きも値も効かなかった。
    // ジャンパーの試し gpioloop.sgx で見つけた）。32 以上のピンは 32 ビットに入らないので 64 ビット版を使う
    const uint64_t mask =
        ((((count == 32u) ? 0xFFFFFFFFull : ((1ull << count) - 1ull)) << base));
    const uint64_t v = ((((uint64_t)values << base) & mask));
    if (dirs)
        pio_sm_set_pindirs_with_mask64(PIO2, sm, v, mask);
    else
        pio_sm_set_pins_with_mask64(PIO2, sm, v, mask);
    return 0;
}

int userio_pio2_sm_set_pins(unsigned sm, unsigned base, uint32_t values,
                            unsigned count) {
    return set_pins_common(sm, base, values, count, false);
}

int userio_pio2_sm_set_pindirs(unsigned sm, unsigned base, uint32_t dirs,
                               unsigned count) {
    return set_pins_common(sm, base, dirs, count, true);
}

void userio_pio2_sm_drain_tx(unsigned sm) {
    if (((sm < PIO2_SM_MAX) && owned_sm(sm)))
        pio_sm_drain_tx_fifo(PIO2, sm);
}

static bool owner_is_current(void) {
    return (((owner != -1) && (owner == userio_current_owner())));
}

uint32_t userio_pio2_irq_flags(void) {
    return ((owner_is_current() ? (PIO2->irq & 0xFFu) : 0u));
}

void userio_pio2_irq_clear(uint32_t mask) {
    if (owner_is_current())
        PIO2->irq = ((mask & 0xFFu));
}

void userio_pio2_release(int id) {
    if (((id == -1) || (owner != id))) // -1 = 持ち主なし（監査 M2-15）
        return;
    for (unsigned sm = 0; (sm < PIO2_SM_MAX); (sm++)) {
        if ((sm_mask & (1u << sm))) {
            pio_sm_set_enabled(PIO2, sm, false);
            pio_sm_clear_fifos(PIO2, sm);
            pio_sm_unclaim(PIO2, sm);
        }
    }
    pio_clear_instruction_memory(
        PIO2); // PIO2 はこのプログラム専用なので、命令も全部消す
    for (unsigned pin = 0; (pin < NUM_BANK0_GPIOS);
         (pin++)) // PIO2 に渡したピンは入力（SIO・プルなし）へ戻す
        if ((user_pio_pins & (1ull << pin))) {
            gpio_init(pin);
            gpio_disable_pulls(pin);
        }
    user_pio_pins = 0;
    sm_mask = 0;
    staged_n = 0;
    memset(cfg_ready, 0, sizeof cfg_ready);
    owner = -1;
}
