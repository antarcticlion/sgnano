// アプリ側のクラスドライバの表（2026-11-28、usbufi.c から移した）: UFI / ATAPI（src/input/usbufi.c）、USB の LAN アダプタ
// （CDC-ECM、src/net/ecm_drv.c、2026-10-10）、USB MIDI（src/midi/midi_usb_host.c、2026-11-11）。
// **この配列を返す関数はここ 1 つだけにする**。midi_usb_host.c にも同じ関数を置いていたため、弱い記号どうしが重なり、
// リンカが MIDI だけを採って UFI / ECM が登録されなくなった（2026-11-18: LAN が載らない）。
// usbufi.c は常駐コードの区画（SPEC_dynload.md）なので、表はここ（区画の外）に置く。表が UFI の受け口（usbufi_drv_*）を
// 外から指すので、TinyUSB からの呼び出しは区画の跳び台を通り、区画を SRAM に載せればその写しへ行く
#include "tusb.h"
#include "host/usbh_pvt.h"
#include "input/usbufi.h"
#include "net/ecm_int.h"
#include "midi/midi_usb_host.h"

static usbh_class_driver_t const app_drivers[] = {
    {.name = "UFI",
     .init = usbufi_drv_init,
     .deinit = usbufi_drv_deinit,
     .open = usbufi_drv_open,
     .set_config = usbufi_drv_set_config,
     .xfer_cb = usbufi_drv_xfer_cb,
     .close = usbufi_drv_close},
    {.name = "ECM",
     .init = ecmdrv_init,
     .deinit = ecmdrv_deinit,
     .open = ecmdrv_open,
     .set_config = ecmdrv_set_config,
     .xfer_cb = ecmdrv_xfer_cb,
     .close = ecmdrv_close},
#if SGNANO_MIDI_USB_HOST
    {.name = "MIDI",
     .init = midih_init,
     .deinit = midih_deinit,
     .open = midih_open,
     .set_config = midih_set_config,
     .xfer_cb = midih_xfer_cb,
     .close = midih_close},
#endif
};

// TinyUSB がここを呼んで、アプリ側のクラスドライバを受け取る
usbh_class_driver_t const *usbh_app_driver_get_cb(uint8_t *count) {
    *count = (uint8_t)(sizeof app_drivers / sizeof app_drivers[0]);
    return app_drivers;
}
