// Host/QEMU test stub for the RP2350 PIO block (scripts/test_audioasm.py).
// Only the fields used by src/audio/audio.c; fdebug must stay at offset 8.
#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_PIO_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_PIO_H

#include <stdbool.h>
#include <stdint.h>

typedef unsigned int uint;

typedef struct { volatile uint32_t clkdiv; } pio_sm_hw_t;

typedef struct {
    volatile uint32_t ctrl;
    volatile uint32_t fstat;
    volatile uint32_t fdebug;
    volatile uint32_t flevel;
    volatile uint32_t txf[4];
    volatile uint32_t rxf[4];
    pio_sm_hw_t sm[4];
    volatile uint32_t intr;
    volatile uint32_t irq;
    volatile uint32_t input_sync_bypass;
} pio_hw_t;

#define PIO1_BASE 0x50300000u
#define PIO2_BASE 0x50400000u
#define pio1 ((pio_hw_t *)PIO1_BASE)
#define pio2 ((pio_hw_t *)PIO2_BASE)

typedef pio_hw_t *PIO;
typedef pio_hw_t *PIO_IRQ;

typedef struct { uint16_t length; uint16_t origin; } pio_program_t;

typedef struct {
    uint32_t clkdiv;
    uint32_t execctrl;
    uint32_t shiftctrl;
    uint32_t pinctrl;
} pio_sm_config;

enum { PIO_FIFO_JOIN_TX = 1, PIO_FIFO_JOIN_RX = 2 };
enum { pio_x = 1 };
#define PICO_PIO_USE_GPIO_BASE 0
#define PIO_FDEBUG_TXSTALL_LSB 24u
#define PIO_FDEBUG_TXSTALL_BITS 0x0f000000u

static inline uint32_t pio_encode_set(uint dest, uint32_t value) { (void)dest; return value; }
static inline uint pio_get_dreq(PIO pio, uint sm, bool is_tx) { (void)pio; (void)sm; (void)is_tx; return 0u; }
static inline bool pio_sm_is_tx_fifo_full(PIO pio, uint sm) { (void)pio; (void)sm; return false; }
static inline bool pio_sm_is_tx_fifo_empty(PIO pio, uint sm) { (void)pio; (void)sm; return true; }

void pio_set_gpio_base(PIO pio, uint base);
uint pio_add_program(PIO pio, const pio_program_t *program);
bool pio_can_add_program(PIO pio, const pio_program_t *program);
void pio_remove_program(PIO pio, const pio_program_t *program, uint offset);
int pio_claim_unused_sm(PIO pio, bool required);
void pio_sm_unclaim(PIO pio, uint sm);
void pio_sm_claim(PIO pio, uint sm);
void pio_sm_init(PIO pio, uint sm, uint initial_pc, const pio_sm_config *config);
void pio_sm_exec(PIO pio, uint sm, uint32_t instr);
void pio_sm_set_enabled(PIO pio, uint sm, bool enabled);
void pio_sm_clear_fifos(PIO pio, uint sm);
void pio_sm_set_clkdiv(PIO pio, uint sm, float div);
void pio_sm_set_clkdiv_int_frac8(PIO pio, uint sm, uint16_t div_int, uint8_t div_frac8);
void pio_gpio_init(PIO pio, uint pin);
void pio_sm_set_consecutive_pindirs(PIO pio, uint sm, uint pin_base, uint pin_count, bool is_out);
void pio_enable_sm_mask_in_sync(PIO pio, uint32_t mask);
void pio_set_function(uint gpio, int fn);
void pio_set_dir(uint gpio, bool out);
void pio_put(uint gpio, bool value);
void pio_init(uint gpio);

static inline void sm_config_set_fifo_join(pio_sm_config *c, int join) { (void)c; (void)join; }
static inline void sm_config_set_clkdiv_int_frac8(pio_sm_config *c, uint16_t div_int, uint8_t div_frac8)
{ (void)c; (void)div_int; (void)div_frac8; }

#endif
