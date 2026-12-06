// ホスト試験用: usbfat.c が使う TinyUSB の MSC の部分だけ（中身は main.c がイメージファイルで行う）
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define CFG_TUH_MSC 1
typedef struct { uint8_t status; } msc_csw_t;
typedef struct { const msc_csw_t *csw; uintptr_t user_arg; } tuh_msc_complete_data_t;   // user_arg: fs（2026-10-09）
typedef bool (*tuh_msc_complete_cb_t)(uint8_t daddr, tuh_msc_complete_data_t const *cb_data);
bool tuh_msc_ready(uint8_t daddr);
uint32_t tuh_msc_get_block_size(uint8_t daddr, uint8_t lun);   // hostbs.h（2026-10-17）
bool tuh_msc_read10(uint8_t daddr, uint8_t lun, void *buffer, uint32_t lba, uint16_t count, tuh_msc_complete_cb_t cb, uintptr_t arg);
bool tuh_msc_write10(uint8_t daddr, uint8_t lun, void const *buffer, uint32_t lba, uint16_t count, tuh_msc_complete_cb_t cb, uintptr_t arg);
// 容量と REQUEST SENSE（usbpart.c、2026-10-09）
typedef struct { uint32_t last_lba, block_size; } scsi_read_capacity10_resp_t;   // ビッグエンディアン
static inline uint32_t tu_htonl(uint32_t v) { return __builtin_bswap32(v); }
static inline uint32_t tu_ntohl(uint32_t v) { return __builtin_bswap32(v); }
bool tuh_msc_read_capacity(uint8_t daddr, uint8_t lun, scsi_read_capacity10_resp_t *r, tuh_msc_complete_cb_t cb, uintptr_t arg);
bool tuh_msc_request_sense(uint8_t daddr, uint8_t lun, void *r, tuh_msc_complete_cb_t cb, uintptr_t arg);
