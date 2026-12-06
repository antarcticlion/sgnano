// usbata.c の SRAM に置く部分（2026-10-09）。MSC の転送完了はふだんの読み書きのたびに通るので、包みの入口だけを SRAM に置き、
// IDENTIFY を出している間だけフラッシュの usbata_hook_xfer へ渡す（そのあいだファイラーは FB を隠す）。
// msch_open の包み（インターフェース番号と bulk EP を覚える）もマウントのたびに通るので、ここに置く。
#include "input/usbata_int.h"
#include "input/usbmsc.h"

volatile bool usbata_on; // IDENTIFY を出している
volatile uint8_t usbata_daddr;
usbata_bot_t usbata_bot[USBATA_ADDR_MAX];

bool __real_msch_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t event,
                         uint32_t xferred_bytes);
// 【2026-12-04、監査 H1】TinyUSB マスターの msch_open は「消費した記述子の長さ」（uint16_t、0 = 失敗）を返す。
// bool で受けて返すと長さが 1 に潰れ、MSC のあとに別のインターフェースを持つ複合機器で記述子の読み進めがずれる
// （11/30 の UFI / CD の open と同じ形の誤り）
uint16_t __real_msch_open(uint8_t rhport, uint8_t dev_addr,
                          tusb_desc_interface_t const *desc_itf,
                          uint16_t max_len);

bool __wrap_msch_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t event,
                         uint32_t xferred_bytes) {
    usbmsc_note_xfer(dev_addr); // 時間切れの見張りを進める（2026-11-04）
    if ((usbata_on && (dev_addr == usbata_daddr)))
        return usbata_hook_xfer(dev_addr, ep_addr, event, xferred_bytes);
    return __real_msch_xfer_cb(dev_addr, ep_addr, event, xferred_bytes);
}

// MSC のインターフェース番号と bulk の EP（立て直しの Mass Storage Reset と停止の解除に要る。TinyUSB は外に見せない）

uint16_t __wrap_msch_open(uint8_t rhport, uint8_t dev_addr,
                          tusb_desc_interface_t const *desc_itf,
                          uint16_t max_len) {
    const uint16_t drv_len =
        __real_msch_open(rhport, dev_addr, desc_itf, max_len);
    if (((drv_len > 0u) && (dev_addr < USBATA_ADDR_MAX))) {
        usbata_bot[dev_addr].itf = desc_itf->bInterfaceNumber;
        usbata_bot[dev_addr].ep_in = ((usbata_bot[dev_addr].ep_out = 0));
        const uint8_t *p = (const uint8_t *)desc_itf, *end = ((p + drv_len));
        p += p[0];
        for (unsigned k = 0;
             (((k < desc_itf->bNumEndpoints) && ((p + 2) <= end)) && p[0]);
             (p += p[0])) {
            if ((p[1] != TUSB_DESC_ENDPOINT))
                continue;
            const tusb_desc_endpoint_t *e =
                (const tusb_desc_endpoint_t *)(const void *)p;
            if ((e->bmAttributes.xfer == TUSB_XFER_BULK)) {
                if ((e->bEndpointAddress & TUSB_DIR_IN_MASK))
                    usbata_bot[dev_addr].ep_in = e->bEndpointAddress;
                else
                    usbata_bot[dev_addr].ep_out = e->bEndpointAddress;
            }
            k++;
        }
    }
    return drv_len;
}
