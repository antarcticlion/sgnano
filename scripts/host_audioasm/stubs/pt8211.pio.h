// Host/QEMU test stub for the generated pt8211.pio.h (scripts/test_audioasm.py).
#ifndef SGNANO_HOST_AUDIOASM_PT8211_PIO_H
#define SGNANO_HOST_AUDIOASM_PT8211_PIO_H
#include "hardware/pio.h"
extern const pio_program_t pt8211_program;
extern const pio_program_t pt8211_lsj_program;
extern const pio_program_t pin_capture_program;
pio_sm_config pt8211_program_get_config_ex(uint offset, uint out_pin, uint bck_pin);
pio_sm_config pt8211_lsj_program_get_config_ex(uint offset, uint out_pin, uint bck_pin);
pio_sm_config pin_capture_program_get_config_ex(uint offset, uint pin);
#endif
