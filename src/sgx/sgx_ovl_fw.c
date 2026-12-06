// SGX のオーバーレイ（ABI 4.1、2026-11-06）: ファームの側。読み込み・再配置の中身は SDK の sdk/sgx/sgx_overlay.c をそのまま使う
// （同じものを 2 つ持たない。下で #include する）。ここはパックのファイル（rbfs_ra_*）とスロットの PSRAM を受け持つ。
// プログラムごとに 1 つのパック。スロットは ovl_add_slot（ファームが PSRAM から取る）か ovl_add_slot_mem（プログラムの置き場）。
// プログラムが終わったら sgx_ovl_fw_free で閉じて返す。口はすべてプログラムのタスクから（sgx.c の a_ovl_*）
#include "sgx/sgx_ovl_fw.h"

#include <string.h>
#include "mem/vmem.h"
#include "input/usbkbd.h" // usb_lock
#include "ruby/rbfs.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"

#include "../../sdk/sgx/sgx_overlay.c" // 中身（SDK と同じ）

struct sgx_ovl_fw {
    sgx_ovl_t o;
    rbfs_ra_t ra;
    bool open;
    void *own
        [SGX_OVL_MAX_SLOTS]; // ファームが取ったスロット（pmem の番地、キャッシュを通らない窓）
};

static void *cached(void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}

static int fw_read(void *user, uint32_t off, void *dst, uint32_t len) {
    struct sgx_ovl_fw *f = user;
    const rbfs_err_t e = rbfs_ra_read(
        (&f->ra), off, (uint8_t *)dst,
        len); // dst はスロット（キャッシュを通る窓）。受け場から写す
    return ((e ? (-(int)e) : 0));
}

struct sgx_ovl_fw *sgx_ovl_fw_new(void) {
    usb_lock();
    struct sgx_ovl_fw *f =
        pmem_alloc(sizeof *f, 8, VMEM_HEAP_HIGH, "sgx overlay");
    usb_unlock();
    if (f)
        memset(f, 0, sizeof *f);
    return f;
}

static void close_pack(struct sgx_ovl_fw *f) {
    if (f->open)
        rbfs_ra_close((&f->ra));
    f->open = false;
    usb_lock();
    for (unsigned i = 0; (i < SGX_OVL_MAX_SLOTS); (i++))
        if (f->own[i]) {
            pmem_free(f->own[i]);
            f->own[i] = NULL;
        }
    usb_unlock();
    memset((&f->o), 0, sizeof f->o);
}

int sgx_ovl_fw_open(struct sgx_ovl_fw *f, const char *abs, const void *host) {
    close_pack(f);
    const rbfs_err_t e = rbfs_ra_open_psram(abs, (&f->ra));
    if (e)
        return (-(int)e);
    f->open = true;
    const sgx_ovl_io_t io = {fw_read, NULL, f};
    const int r = sgx_ovl_open((&f->o), (&io), host);
    if (r)
        close_pack(f);
    return r;
}

int sgx_ovl_fw_add_slot(struct sgx_ovl_fw *f, uint32_t bytes) {
    if (((!f->open) || (!bytes)))
        return -SGX_OVL_EINVAL;
    if ((f->o.nslots >= SGX_OVL_MAX_SLOTS))
        return -SGX_OVL_ENOMEM;
    usb_lock();
    void *p =
        pmem_alloc(((bytes + 7u) & (~7u)), 32, VMEM_PLANE, "sgx overlay slot");
    usb_unlock();
    if ((!p))
        return -SGX_OVL_ENOMEM;
    void *c = cached(p);
    xip_cache_invalidate_range(((uintptr_t)c - XIP_BASE),
                               (((bytes + XIP_CACHE_LINE_SIZE) - 1u) &
                                (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
    const int s = sgx_ovl_add_slot((&f->o), c, bytes);
    if ((s < 0)) {
        usb_lock();
        pmem_free(p);
        usb_unlock();
        return s;
    }
    f->own[s] = p;
    return s;
}

int sgx_ovl_fw_add_slot_mem(struct sgx_ovl_fw *f, void *base, uint32_t bytes) {
    return (
        (f->open ? sgx_ovl_add_slot((&f->o), base, bytes) : -SGX_OVL_EINVAL));
}

sgx_ovl_t *sgx_ovl_fw_core(struct sgx_ovl_fw *f) {
    return ((f->open ? (&f->o) : NULL));
}

void sgx_ovl_fw_free(struct sgx_ovl_fw *f) {
    if ((!f))
        return;
    close_pack(f);
    usb_lock();
    pmem_free(f);
    usb_unlock();
}
void sgx_ovl_fw_close(struct sgx_ovl_fw *f) {
    if (f)
        close_pack(f);
}
