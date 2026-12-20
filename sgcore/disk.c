// ファイルの下回りを動かす（2026-12-19）。S: の読み書き（sysdisk_app_time）と
// USB ホスト MSC ストレージ（TinyUSB + usbmsc + usbpart + FAT/exFAT/NTFS）および
// 時刻保存（rtcsave）を専用タスクで進める。
// usb_lock の名前のまま、ファイル層（TinyUSB・usbfat・sysdisk）全体の鍵として使う
#include "sgcore.h"
#include <m33beatos.h>
#include <string.h>
#include "app/app.h"
#include "app/rtcsave.h"
#include "filer/filer.h"
#include "fs/fsvol.h"
#include "input/msc512.h"
#include "input/usbfat.h"
#include "input/usbkbd.h"
#include "input/usbmsc.h"
#include "input/usbpart.h"
#include "ruby/rbfs.h"
#include "storage/sysdisk.h"
#include "hardware/sync.h"
#include "pico/time.h"
#include "tusb.h"

volatile uint32_t usbhost_last_mount_ms;
void tuh_mount_cb(uint8_t daddr) {
    (void)daddr;
    usbhost_last_mount_ms = to_ms_since_boot(get_absolute_time());
}

static mb_mutex_t mx;
static mb_sem_t wake;
static mb_task_t task;
static uint64_t stack[768];

#define DRV_MAX 26u
typedef struct {
    char letter;
    filer_drive_t drv;
} sg_drv_t;
static sg_drv_t drv_tab[DRV_MAX];
static unsigned drv_n;
static spin_lock_t *drv_lk;

static void scan_drives_locked(void) {
    sg_drv_t tmp[DRV_MAX];
    unsigned n = 0;
    char next = 'A';
    for (unsigned m = 0; m < USBMSC_MAX; m++) {
        const usbmsc_t *u = usbmsc_get(m);
        if (!u || !u->connected || !u->block_count)
            continue;
        const usbpart_t *parts = NULL;
        uint8_t scheme = 0;
        const int np = usbpart_get(m, &parts, &scheme);
        if (np <= 0 || !parts)
            continue;
        for (int p = 0; p < np && n < DRV_MAX; p++) {
            int ftype = -1;
            if (parts[p].fs == PFS_EXFAT)
                ftype = FDRV_EXFAT;
            else if (parts[p].fs == PFS_NTFS)
                ftype = FDRV_NTFS;
            else if (usbpart_is_fat(parts[p].fs))
                ftype = FDRV_FAT_MSC;
            if (ftype < 0)
                continue;
            if (next == 'S')
                next++;
            if (next > 'Z')
                break;
            sg_drv_t *e = &tmp[n++];
            e->letter = next++;
            memset(&e->drv, 0, sizeof e->drv);
            e->drv.type = ftype;
            e->drv.msc = (uint8_t)m;
            e->drv.plba = parts[p].lba;
            e->drv.ready = true;
        }
    }
    if (sysdisk_ready() && n < DRV_MAX) {
        sg_drv_t *e = &tmp[n++];
        e->letter = 'S';
        memset(&e->drv, 0, sizeof e->drv);
        e->drv.type = FDRV_FAT_MSC;
        e->drv.msc = USBFAT_SYS;
        e->drv.ready = true;
    }
    if (drv_lk) {
        const uint32_t irq = spin_lock_blocking(drv_lk);
        memcpy(drv_tab, tmp, n * sizeof(sg_drv_t));
        drv_n = n;
        spin_unlock(drv_lk, irq);
    } else {
        memcpy(drv_tab, tmp, n * sizeof(sg_drv_t));
        drv_n = n;
    }
}

void usb_lock(void) {
    mb_mutex_lock_always((&mx));
}
void usb_unlock(void) {
    (void)mb_mutex_unlock((&mx));
}
// 自分が持っている段数をすべて返し、その数を返す
unsigned usb_unlock_all(void) {
    unsigned n = 0;
    while ((mx.owner == mb_self())) {
        (void)mb_mutex_unlock((&mx));
        n++;
    }
    return n;
}
void usb_relock(unsigned n) {
    while (((n--) > 0))
        mb_mutex_lock_always((&mx));
}

// 待っている側: 下回りのタスクを起こして、少し譲る
void app_yield_any(void) {
    (void)mb_sem_give((&wake));
    (void)mb_sleep_us(20);
}
void app_wait_files(void) {
    (void)mb_sem_give((&wake));
    (void)mb_sleep_us(1000);
}
void app_yield(void) {
    app_yield_any();
}
bool app_is_app_task(void) {
    return false;
}

static void disk_task(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take((&wake), 10000);
        usb_lock();
        tuh_task();
        usbmsc_poll();
        usbpart_poll(!(usbfat_busy() || msc512_busy() || sysdisk_busy()));
        usbfat_poll(); // 流し書きが中身を待っていれば、続ける
        fs_poll();     // exFAT / NTFS の状態機械を進める
        sysdisk_app_time();
        rtcsave_app_time();
        scan_drives_locked();
        usb_unlock();
    }
}
void disk_sync(void) {
    for (;;) {
        usb_lock();
        const bool busy =
            ((sysdisk_busy() || usbfat_busy()) || msc512_busy());
        usb_unlock();
        if ((!busy))
            return;
        app_yield_any();
    }
}
void disk_init(void) {
    mb_mutex_init((&mx), "files");
    mb_sem_init((&wake), 0, 1);
    drv_lk = spin_lock_init((uint)spin_lock_claim_unused(true));
    rbfs_lock_init();
    usbpart_reserve();
    const uint32_t total = flash_detect_size();
    const uint32_t fw = SGCORE_FW_BYTES;
    const uint32_t s_bytes = ((total > fw) ? (total - fw) : 0u);
    sysdisk_configure(fw, s_bytes);
    sysdisk_reserve();
    sysdisk_init();
    (void)tuh_init(BOARD_TUH_RHPORT);
    scan_drives_locked();
}
void disk_start_task(void) {
    (void)mb_task_create((&task), "disk", disk_task, NULL, stack, sizeof stack,
                         PRIO_DISK);
}

bool filer_drive_lookup(char letter, filer_drive_t *out) {
    if (letter >= 'a' && letter <= 'z')
        letter = (char)(letter - ('a' - 'A'));
    if (drv_lk) {
        const uint32_t irq = spin_lock_blocking(drv_lk);
        for (unsigned i = 0; i < drv_n; i++) {
            if (drv_tab[i].letter == letter) {
                *out = drv_tab[i].drv;
                spin_unlock(drv_lk, irq);
                return true;
            }
        }
        spin_unlock(drv_lk, irq);
    }
    if ((letter == 'S') && sysdisk_ready()) {
        *out = (filer_drive_t){0};
        out->type = FDRV_FAT_MSC;
        out->msc = USBFAT_SYS;
        out->ready = true;
        return true;
    }
    return false;
}
void filer_refresh_drives(void) {
    usb_lock();
    scan_drives_locked();
    usb_unlock();
}
