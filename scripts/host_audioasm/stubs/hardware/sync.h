#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_SYNC_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_SYNC_H
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint32_t dummy; } spin_lock_t;

spin_lock_t *spin_lock_init(uint lock_num);
int spin_lock_claim_unused(bool required);
uint32_t spin_lock_blocking(spin_lock_t *lock);
void spin_unlock(spin_lock_t *lock, uint32_t saved_irq);
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t status);

#endif
