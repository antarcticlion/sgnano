// sgcore の GPIO（GP2〜GP43）と PIO0〜PIO2 ユーザー開放ドライバ（2026-12-20、ABI 5.50）。
// SMP セーフに 3 基の PIO（計 12 SM）を独立管理し、プログラム・タスク終了時に自動解放する。
#include "sgcore.h"
#include <m33beatos.h>
#include <string.h>
#include "gpio/userio.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/platform_defs.h"
#include "sgx/sgx.h"
#include "sgx_api.h"

#define PIO_COUNT 3u
#define PIO_SM_MAX 4u
#define PIO_INSNS 32u
#define SEL_MAX 16u

typedef struct {
    PIO hw;
    intptr_t owner; // 0 = 未占有
    uint32_t gpio_base;
    uint32_t sm_mask;
    pio_sm_config cfg[PIO_SM_MAX];
    bool cfg_ready[PIO_SM_MAX];
    uint16_t staged[PIO_INSNS];
    unsigned staged_n;
    uint64_t user_pio_pins;
} pio_unit_t;

typedef struct {
    intptr_t key;
    uint8_t pio_idx;
} sel_entry_t;

static mb_mutex_t uio_mx;
static bool uio_ready;
static pio_unit_t units[PIO_COUNT];
static sel_entry_t sel_tab[SEL_MAX];

static void ulock(void) {
    if (uio_ready)
        mb_mutex_lock_always((&uio_mx));
}
static void uunlock(void) {
    if (uio_ready)
        (void)mb_mutex_unlock((&uio_mx));
}

void userio_init(void) {
    mb_mutex_init((&uio_mx), "userio");
    memset(units, 0, sizeof units);
    memset(sel_tab, 0, sizeof sel_tab);
    units[0].hw = pio0;
    units[1].hw = pio1;
    units[2].hw = pio2;
    units[0].gpio_base = 0u;
    units[1].gpio_base = 0u;
    units[2].gpio_base = ((NUM_BANK0_GPIOS > 32u) ? 16u : 0u);
    uio_ready = true;
}

static bool fw_pin(unsigned pin) {
    if ((pin >= NUM_BANK0_GPIOS))
        return true;
    if (((pin == SGCORE_UART_TX) || (pin == SGCORE_UART_RX)))
        return true;
    if ((pin <= 1u))
        return true; // GP0 (PSRAM CS0 候補) / GP1 保護
    if ((psram_bytes && ((int)pin == psram_cs_setting())))
        return true;
#if !PICO_RP2350A
    if ((pin >= 44u))
        return true; // GP44/45 UART, GP46/47 PSRAM CS 等
#endif
    return false;
}
static bool pin_ok(unsigned pin) {
    return (!fw_pin(pin));
}
bool userio_pin_ok(unsigned pin) {
    return (!fw_pin(pin));
}

static intptr_t cur_owner_key(void) {
    const int id = sgx_current_program_id();
    if ((id >= 0))
        return (intptr_t)(id + 1);
    const mb_task_t *me = mb_self();
    return (me ? (intptr_t)me : (intptr_t)-2);
}

int userio_current_owner(void) {
    const int id = sgx_current_program_id();
    return ((id >= 0) ? id : -2);
}

static unsigned cur_pio_idx_locked(void) {
    const intptr_t k = cur_owner_key();
    for (unsigned i = 0; (i < SEL_MAX); (i++))
        if ((sel_tab[i].key == k))
            return sel_tab[i].pio_idx;
    return 2u; // 既定は後方互換のため PIO2
}

static bool pio_pin_in_range(const pio_unit_t *u, unsigned pin) {
    return (((pin >= u->gpio_base) && (pin < (u->gpio_base + 32u))) &&
            (pin < NUM_BANK0_GPIOS));
}
static bool range_ok(const pio_unit_t *u, unsigned base, unsigned count) {
    if ((!count))
        return true;
    return ((((count <= 32u) && pio_pin_in_range(u, base)) &&
             ((base + count) <= (u->gpio_base + 32u))) &&
            ((base + count) <= NUM_BANK0_GPIOS));
}

static int claim_unit_locked(pio_unit_t *u) {
    const intptr_t k = cur_owner_key();
    if ((u->owner == k))
        return 0;
    if ((u->owner != 0))
        return -SGX_EBUSY;
#if PICO_PIO_USE_GPIO_BASE
    if ((pio_set_gpio_base(u->hw, u->gpio_base) != PICO_OK))
        return -SGX_EIO;
#endif
    u->owner = k;
    u->sm_mask = 0;
    u->staged_n = 0;
    memset(u->cfg_ready, 0, sizeof u->cfg_ready);
    return 0;
}

static bool owned_sm_locked(const pio_unit_t *u, unsigned sm) {
    return ((((sm < PIO_SM_MAX) && ((u->sm_mask & (1u << sm)) != 0u)) &&
             (u->owner != 0)) &&
            (u->owner == cur_owner_key()));
}

static void cfg_reset_locked(pio_unit_t *u, unsigned sm) {
    pio_sm_config c = pio_get_default_sm_config();
    const unsigned b = u->gpio_base;
    sm_config_set_out_pins((&c), b, 0);
    sm_config_set_set_pins((&c), b, 0);
    sm_config_set_in_pins((&c), b);
    sm_config_set_sideset((&c), 0, false, false);
    sm_config_set_sideset_pins((&c), b);
    sm_config_set_jmp_pin((&c), b);
    u->cfg[sm] = c;
    u->cfg_ready[sm] = true;
}

static int cfg_apply_locked(pio_unit_t *u, unsigned sm) {
    const int rc = pio_sm_set_config(u->hw, sm, (&u->cfg[sm]));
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
    return (((pin < NUM_BANK0_GPIOS) && gpio_get(pin)));
}

// ---- 複数 PIO 選択（ABI 5.50）----
uint32_t userio_pio_available_mask(void) {
    return 0x7u; // PIO0, PIO1, PIO2 すべて開放
}

int userio_pio_select(int pio_idx) {
    ulock();
    if ((pio_idx < 0)) {
        const int cur = (int)cur_pio_idx_locked();
        uunlock();
        return cur;
    }
    if ((pio_idx >= (int)PIO_COUNT)) {
        uunlock();
        return -SGX_EINVAL;
    }
    const intptr_t k = cur_owner_key();
    int empty = -1;
    for (unsigned i = 0; (i < SEL_MAX); (i++)) {
        if ((sel_tab[i].key == k)) {
            sel_tab[i].pio_idx = (uint8_t)pio_idx;
            uunlock();
            return pio_idx;
        }
        if (((empty < 0) && (sel_tab[i].key == 0)))
            empty = (int)i;
    }
    if ((empty >= 0)) {
        sel_tab[empty].key = k;
        sel_tab[empty].pio_idx = (uint8_t)pio_idx;
    }
    uunlock();
    return pio_idx;
}

int userio_pio_set_gpio_base(unsigned pio_idx, unsigned base) {
    if ((pio_idx >= PIO_COUNT))
        return -SGX_EINVAL;
    if (((base != 0u) && (!((base == 16u) && (NUM_BANK0_GPIOS > 32u)))))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[pio_idx]);
    const intptr_t k = cur_owner_key();
    if (((u->owner != 0) && (u->owner != k))) {
        uunlock();
        return -SGX_EBUSY;
    }
    u->gpio_base = base;
#if PICO_PIO_USE_GPIO_BASE
    if ((pio_set_gpio_base(u->hw, base) != PICO_OK)) {
        uunlock();
        return -SGX_EIO;
    }
#endif
    uunlock();
    return 0;
}

// ---- PIO（カレント PIO ユニットに対する操作）----
int userio_pio2_available(void) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const intptr_t k = cur_owner_key();
    const int ok = (((u->owner == 0) || (u->owner == k)) ? 1 : 0);
    uunlock();
    return ok;
}

int userio_pio2_load(const uint16_t *insns, unsigned count) {
    if ((((!insns) || (count < 1u)) || (count > PIO_INSNS)))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    pio_program_t p = {
        .instructions = insns,
        .length = (uint8_t)count,
        .origin = -1,
        .pio_version = PICO_PIO_VERSION,
#if PICO_PIO_VERSION > 0
        .used_gpio_ranges = 0,
#endif
    };
    if ((!pio_can_add_program(u->hw, (&p)))) {
        uunlock();
        return -SGX_ENOMEM;
    }
    const int off = pio_add_program(u->hw, (&p));
    uunlock();
    return ((off < 0) ? -SGX_ENOMEM : off);
}

int userio_pio2_insn(unsigned index, unsigned insn) {
    if (((index >= PIO_INSNS) || (insn > 0xFFFFu)))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    u->staged[index] = (uint16_t)insn;
    if (((index + 1u) > u->staged_n))
        u->staged_n = (index + 1u);
    uunlock();
    return 0;
}

int userio_pio2_load_staged(unsigned count) {
    uint16_t tmp[PIO_INSNS];
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    if (((count < 1u) || (count > u->staged_n))) {
        uunlock();
        return -SGX_EINVAL;
    }
    memcpy(tmp, u->staged, (count * sizeof(uint16_t)));
    uunlock();
    return userio_pio2_load(tmp, count);
}

int userio_pio2_gpio_init(unsigned pin) {
    if ((!pin_ok(pin)))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    if ((!pio_pin_in_range(u, pin))) {
        uunlock();
        return -SGX_EINVAL;
    }
    gpio_init(pin);
    pio_gpio_init(u->hw, pin);
    u->user_pio_pins |= (1ull << pin);
    uunlock();
    return 0;
}

int userio_pio2_sm_claim(unsigned sm) {
    if ((sm >= PIO_SM_MAX))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    if (owned_sm_locked(u, sm)) {
        uunlock();
        return 0;
    }
    if (pio_sm_is_claimed(u->hw, sm)) {
        uunlock();
        return -SGX_EBUSY;
    }
    pio_sm_claim(u->hw, sm);
    u->sm_mask |= (1u << sm);
    u->cfg_ready[sm] = false;
    uunlock();
    return 0;
}

int userio_pio2_sm_unclaim(unsigned sm) {
    if ((sm >= PIO_SM_MAX))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    pio_sm_set_enabled(u->hw, sm, false);
    pio_sm_clear_fifos(u->hw, sm);
    pio_sm_unclaim(u->hw, sm);
    u->sm_mask &= (~(1u << sm));
    u->cfg_ready[sm] = false;
    uunlock();
    return 0;
}

int userio_pio2_sm_config(unsigned sm, unsigned offset, unsigned clkdiv_int,
                          unsigned clkdiv_frac8, unsigned wrap_top,
                          unsigned wrap_bottom, unsigned fifo_join) {
    if ((((((((((sm >= PIO_SM_MAX) || (offset >= PIO_INSNS)) ||
               (clkdiv_int > 0xFFFFu)) ||
              (clkdiv_frac8 > 0xFFu)) ||
             ((clkdiv_int == 0u) && (clkdiv_frac8 != 0u))) ||
            (wrap_top >= PIO_INSNS)) ||
           (wrap_bottom >= PIO_INSNS)) ||
          (wrap_top < wrap_bottom)) ||
         (fifo_join > (unsigned)PIO_FIFO_JOIN_RX)))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    cfg_reset_locked(u, sm);
    sm_config_set_clkdiv_int_frac8((&u->cfg[sm]), clkdiv_int,
                                   (uint8_t)clkdiv_frac8);
    sm_config_set_wrap((&u->cfg[sm]), wrap_bottom, wrap_top);
    sm_config_set_fifo_join((&u->cfg[sm]), (enum pio_fifo_join)fifo_join);
    const int irc = pio_sm_init(u->hw, sm, offset, (&u->cfg[sm]));
    uunlock();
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
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (((((((((sm >= PIO_SM_MAX) || (!range_ok(u, out_base, out_count))) ||
              (!range_ok(u, set_base, set_count))) ||
             (!pio_pin_in_range(u, in_base))) ||
            (sideset_count > 5u)) ||
           (sideset_count &&
            ((!pio_pin_in_range(u, sideset_base)) ||
             ((sideset_base + sideset_count) > (u->gpio_base + 32u))))) ||
          (sideset_opt && (!sideset_count))) ||
         (!pio_pin_in_range(u, jmp_pin)))) {
        uunlock();
        return -SGX_EINVAL;
    }
    const int rc = claim_unit_locked(u);
    if (rc) {
        uunlock();
        return rc;
    }
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    if ((!u->cfg_ready[sm]))
        cfg_reset_locked(u, sm);
    const unsigned b = u->gpio_base;
    sm_config_set_out_pins((&u->cfg[sm]), (out_count ? out_base : b),
                           out_count);
    sm_config_set_set_pins((&u->cfg[sm]), (set_count ? set_base : b),
                           set_count);
    sm_config_set_in_pins((&u->cfg[sm]), in_base);
    sm_config_set_sideset((&u->cfg[sm]), sideset_count, (sideset_opt != 0u),
                          (sideset_pindirs != 0u));
    sm_config_set_sideset_pins((&u->cfg[sm]),
                               (sideset_count ? sideset_base : b));
    sm_config_set_jmp_pin((&u->cfg[sm]), jmp_pin);
    const int res = cfg_apply_locked(u, sm);
    uunlock();
    return res;
}

int userio_pio2_sm_shift(unsigned sm, unsigned out_dir, unsigned out_auto,
                         unsigned out_thresh, unsigned in_dir, unsigned in_auto,
                         unsigned in_thresh) {
    if (((sm >= PIO_SM_MAX) || (out_thresh > 32u) || (in_thresh > 32u)))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    if ((!u->cfg_ready[sm]))
        cfg_reset_locked(u, sm);
    sm_config_set_out_shift((&u->cfg[sm]), (out_dir != 0u), (out_auto != 0u),
                            out_thresh);
    sm_config_set_in_shift((&u->cfg[sm]), (in_dir != 0u), (in_auto != 0u),
                           in_thresh);
    const int res = cfg_apply_locked(u, sm);
    uunlock();
    return res;
}

int userio_pio2_sm_clkdiv(unsigned sm, unsigned div_int, unsigned frac8) {
    if ((((sm >= PIO_SM_MAX) || (div_int > 0xFFFFu)) || (frac8 > 0xFFu) ||
         ((div_int == 0u) && (frac8 != 0u))))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    pio_sm_set_clkdiv_int_frac8(u->hw, sm, div_int, (uint8_t)frac8);
    uunlock();
    return 0;
}

int userio_pio2_sm_enable(unsigned sm, bool on) {
    if ((sm >= PIO_SM_MAX))
        return -SGX_EINVAL;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((!owned_sm_locked(u, sm))) {
        uunlock();
        return -SGX_EINVAL;
    }
    pio_sm_set_enabled(u->hw, sm, on);
    uunlock();
    return 0;
}

void userio_pio2_sm_restart(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (owned_sm_locked(u, sm))
        pio_sm_restart(u->hw, sm);
    uunlock();
}

void userio_pio2_sm_clear_fifos(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (owned_sm_locked(u, sm))
        pio_sm_clear_fifos(u->hw, sm);
    uunlock();
}

void userio_pio2_sm_exec(unsigned sm, unsigned insn) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((owned_sm_locked(u, sm) && (insn <= 0xFFFFu)))
        pio_sm_exec(u->hw, sm, (uint16_t)insn);
    uunlock();
}

int userio_pio2_sm_put(unsigned sm, uint32_t value) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    int r = 0;
    if ((owned_sm_locked(u, sm) && (!pio_sm_is_tx_fifo_full(u->hw, sm)))) {
        pio_sm_put(u->hw, sm, value);
        r = 1;
    }
    uunlock();
    return r;
}

int userio_pio2_sm_get(unsigned sm, uint32_t *value) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    int r = 0;
    if ((owned_sm_locked(u, sm) && (!pio_sm_is_rx_fifo_empty(u->hw, sm)))) {
        const uint32_t v = pio_sm_get(u->hw, sm);
        if (value)
            *value = v;
        r = 1;
    }
    uunlock();
    return r;
}

unsigned userio_pio2_sm_tx_level(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const unsigned r =
        (owned_sm_locked(u, sm) ? pio_sm_get_tx_fifo_level(u->hw, sm) : 0u);
    uunlock();
    return r;
}

unsigned userio_pio2_sm_rx_level(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const unsigned r =
        (owned_sm_locked(u, sm) ? pio_sm_get_rx_fifo_level(u->hw, sm) : 0u);
    uunlock();
    return r;
}

bool userio_pio2_sm_tx_full(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const bool r =
        (owned_sm_locked(u, sm) ? pio_sm_is_tx_fifo_full(u->hw, sm) : true);
    uunlock();
    return r;
}

bool userio_pio2_sm_rx_empty(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const bool r =
        (owned_sm_locked(u, sm) ? pio_sm_is_rx_fifo_empty(u->hw, sm) : true);
    uunlock();
    return r;
}

int userio_pio2_sm_set_pins(unsigned sm, unsigned base, uint32_t values,
                            unsigned count) {
    if ((!count))
        return 0;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (((!owned_sm_locked(u, sm)) || (!range_ok(u, base, count)))) {
        uunlock();
        return -SGX_EINVAL;
    }
    for (unsigned i = 0; (i < count); (i++))
        if ((!pin_ok((base + i)))) {
            uunlock();
            return -SGX_EINVAL;
        }
    uint32_t mask = ((count >= 32u) ? 0xFFFFFFFFu : ((1u << count) - 1u));
    pio_sm_set_pins_with_mask64(u->hw, sm, ((uint64_t)(values & mask) << base),
                                ((uint64_t)mask << base));
    uunlock();
    return 0;
}

int userio_pio2_sm_set_pindirs(unsigned sm, unsigned base, uint32_t dirs,
                               unsigned count) {
    if ((!count))
        return 0;
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (((!owned_sm_locked(u, sm)) || (!range_ok(u, base, count)))) {
        uunlock();
        return -SGX_EINVAL;
    }
    for (unsigned i = 0; (i < count); (i++))
        if ((!pin_ok((base + i)))) {
            uunlock();
            return -SGX_EINVAL;
        }
    uint32_t mask = ((count >= 32u) ? 0xFFFFFFFFu : ((1u << count) - 1u));
    pio_sm_set_pindirs_with_mask64(u->hw, sm, ((uint64_t)(dirs & mask) << base),
                                   ((uint64_t)mask << base));
    uunlock();
    return 0;
}

void userio_pio2_sm_drain_tx(unsigned sm) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if (owned_sm_locked(u, sm))
        pio_sm_drain_tx_fifo(u->hw, sm);
    uunlock();
}

uint32_t userio_pio2_irq_flags(void) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    const uint32_t r = ((u->owner == cur_owner_key()) ? (u->hw->irq & 0xFFu) : 0u);
    uunlock();
    return r;
}

void userio_pio2_irq_clear(uint32_t mask) {
    ulock();
    pio_unit_t *u = (&units[cur_pio_idx_locked()]);
    if ((u->owner == cur_owner_key()))
        u->hw->irq = (mask & 0xFFu);
    uunlock();
}

void userio_pio2_release(int owner_id) {
    const intptr_t k =
        ((owner_id >= 0) ? (intptr_t)(owner_id + 1) : cur_owner_key());
    ulock();
    for (unsigned p = 0; (p < PIO_COUNT); (p++)) {
        pio_unit_t *u = (&units[p]);
        if ((u->owner != k))
            continue;
        for (unsigned sm = 0; (sm < PIO_SM_MAX); (sm++)) {
            if ((u->sm_mask & (1u << sm))) {
                pio_sm_set_enabled(u->hw, sm, false);
                pio_sm_clear_fifos(u->hw, sm);
                pio_sm_unclaim(u->hw, sm);
            }
        }
        pio_clear_instruction_memory(u->hw);
        for (unsigned pin = 0; (pin < NUM_BANK0_GPIOS); (pin++)) {
            if ((u->user_pio_pins & (1ull << pin)))
                gpio_init(pin);
        }
        u->owner = 0;
        u->sm_mask = 0;
        u->staged_n = 0;
        u->user_pio_pins = 0;
        memset(u->cfg_ready, 0, sizeof u->cfg_ready);
    }
    for (unsigned i = 0; (i < SEL_MAX); (i++))
        if ((sel_tab[i].key == k))
            sel_tab[i].key = 0;
    uunlock();
}
