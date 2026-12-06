#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_IRQ_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_IRQ_H
#include <stdint.h>
void irq_set_exclusive_handler(uint num, void (*handler)(void));
void irq_set_priority(uint num, uint8_t hardware_priority);
void irq_set_enabled(uint num, bool enabled);
void irq_set_mask_enabled(uint32_t mask, bool enabled);
#endif
