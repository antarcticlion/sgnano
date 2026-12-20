// sgcore の TinyUSB ホスト設定（USB ストレージ MSC + ハブ、2026-12-20）
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CFG_TUSB_MCU
#error "CFG_TUSB_MCU must be defined by tinyusb_common"
#endif
#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS OPT_OS_NONE
#endif
#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG 0
#endif

#ifndef CFG_TUH_MEM_SECTION
#define CFG_TUH_MEM_SECTION
#endif
#ifndef CFG_TUH_MEM_ALIGN
#define CFG_TUH_MEM_ALIGN __attribute__((aligned(4)))
#endif

#define CFG_TUH_ENABLED 1
#define CFG_TUH_MAX_SPEED OPT_MODE_FULL_SPEED
#define BOARD_TUH_RHPORT 0

#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_HUB 4
#define CFG_TUH_DEVICE_MAX 8
#define CFG_TUH_MSC 4
#define CFG_TUH_HID 0
#define CFG_TUH_CDC 0
#define CFG_TUH_VENDOR 0
#define CFG_TUH_API_EDPT_XFER 1

#ifdef __cplusplus
}
#endif
#endif /* _TUSB_CONFIG_H_ */
