// Host/QEMU test stub for the RP2350 DMA block (scripts/test_audioasm.py).
#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_DMA_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_DMA_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    volatile uint32_t ctrl_trig;
    volatile uint32_t al1_ctrl;
    volatile uint32_t al2_trans_count;
    volatile uint32_t al3_read_addr_trig;
    volatile uint32_t read_addr;
    volatile uint32_t write_addr;
    volatile uint32_t trans_count;
} dma_ch_hw_t;

typedef struct {
    volatile uint32_t abort;
    dma_ch_hw_t ch[16];
} dma_hw_t;

#define dma_hw ((dma_hw_t *)0x50000000u)
#define DMA_CH0_CTRL_TRIG_BUSY_BITS 0x01000000u
#define DMA_CH0_CTRL_TRIG_EN_BITS   0x00000001u

enum { DMA_SIZE_8 = 0, DMA_SIZE_16 = 1, DMA_SIZE_32 = 2 };

typedef struct { uint32_t ctrl; } dma_channel_config;

dma_channel_config dma_channel_get_default_config(uint channel);
void channel_config_set_transfer_data_size(dma_channel_config *c, int size);
void channel_config_set_read_increment(dma_channel_config *c, bool incr);
void channel_config_set_write_increment(dma_channel_config *c, bool incr);
void channel_config_set_ring(dma_channel_config *c, bool write, uint bits);
void channel_config_set_dreq(dma_channel_config *c, uint dreq);
void channel_config_set_high_priority(dma_channel_config *c, bool high);
void channel_config_set_chain_to(dma_channel_config *c, uint chain_to);
void dma_channel_configure(uint channel, const dma_channel_config *config, volatile void *write_addr,
                           const volatile void *read_addr, uint transfer_count, bool trigger);
void dma_channel_start(uint channel);
void dma_channel_set_trans_count(uint channel, uint32_t trans_count, bool trigger);
uint32_t dma_encode_endless_transfer_count(void);
void dma_channel_abort(uint channel);
int dma_claim_unused_channel(bool required);
void dma_channel_unclaim(uint channel);
void dma_channel_wait_for_finish_blocking(uint channel);

#endif
