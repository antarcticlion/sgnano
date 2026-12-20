// まだ sgcore に入れていない部品の口（2026-12-19）: 言語・SGX のプログラム・
// 書庫・仮想ディスク・USB のストレージ。どれも「無い・失敗」を返す。形は
// scripts/host_sh/main.c（シェルをホストで走らせる台）と同じ
#include "sgcore.h"
#include <stdio.h>
#include <string.h>
#include "archive/arcfw.h"
#include "filer/filer.h"
#include "fs/fs_int.h"
#include "fs/fsvol.h"
#include "input/isofs.h"
#include "input/msc512.h"
#include "input/usbata.h"
#include "input/usbfat.h"
#include "input/usbata_int.h"
#include "input/usbmsc.h"
#include "input/usbpart.h"
#include "input/usbufi.h"
#include "python/pyrun.h"
#include "ruby/rbchild.h"
#include "ruby/rbterm.h"
#include "sgx/sgx.h"
#include "sgx/sgx_macro.h"
#include "storage/vimg.h"
#include "tusb.h"
#include "video/bitmap8.h"
#include "video/vga.h"
#include "video/video.h"

int sgbasic_builtin_main(const void *api, int argc, char **argv);
bool rb_child_is_background(void);
const uint8_t sgcalc_image[1];
const uint32_t sgcalc_image_size = 0;
const uint8_t comrun_image[1];
const uint32_t comrun_image_size = 0;

// 表計算マクロ（ヘッドレスでは非対応）
bool sgx_macro_active(void) {
    return false;
}
const char *sgx_macro_source(void) {
    return NULL;
}
int sgx_macro_parse_ref(const char *s, int *r, int *c) {
    (void)s, (void)r, (void)c;
    return -SGX_EINVAL;
}
void sgx_macro_ref_name(int r, int c, char *out, unsigned n) {
    (void)r, (void)c;
    if ((out && n))
        out[0] = 0;
}
int sgx_macro_set_text(int r, int c, const char *s) {
    (void)r, (void)c, (void)s;
    return -SGX_ENODEV;
}
const char *sgx_macro_strerror(int e) {
    (void)e;
    return "no sheet macro in sgcore";
}
int sgx_macro_get(int r, int c, sgx_macro_value_t *out) {
    (void)r, (void)c, (void)out;
    return -SGX_ENODEV;
}
int sgx_macro_set_number(int r, int c, double v) {
    (void)r, (void)c, (void)v;
    return -SGX_ENODEV;
}
int sgx_macro_set(int r, int c, const char *s) {
    (void)r, (void)c, (void)s;
    return -SGX_ENODEV;
}
int sgx_macro_set_formula(int r, int c, const char *s) {
    (void)r, (void)c, (void)s;
    return -SGX_ENODEV;
}
int sgx_macro_clear(int r, int c) {
    (void)r, (void)c;
    return -SGX_ENODEV;
}
int sgx_macro_formula(int r, int c, char *out, uint32_t n) {
    (void)r, (void)c, (void)out, (void)n;
    return -SGX_ENODEV;
}
int sgx_macro_bounds(int *r0, int *c0, int *r1, int *c1) {
    (void)r0, (void)c0, (void)r1, (void)c1;
    return 0;
}
void sgx_macro_recalc(void) {
}
const char *sgx_macro_name(void) {
    return NULL;
}
const char *vimg_fmt_name(vimg_fmt_t fmt) {
    (void)fmt;
    return "?";
}
bool vimg_get(unsigned slot, vimg_status_t *out) {
    (void)slot, (void)out;
    return false;
}
int vimg_mount(const char *abs_path, unsigned disk_idx, char *err,
               size_t err_cap) {
    (void)abs_path, (void)disk_idx;
    snprintf(err, err_cap, "not in sgcore yet");
    return -1;
}
bool vimg_umount(unsigned slot, char *err, size_t err_cap) {
    (void)slot;
    snprintf(err, err_cap, "not in sgcore yet");
    return false;
}
void vimg_umount_all(void) {
}

// ---- 画面: 無い ----
bool vga_fb_visible(void) {
    return false;
}
void vga_set_fb_visible(bool on) {
    (void)on;
}
bool bm8_enabled(void) {
    return false;
}
void bm8_enable(bool on) {
    (void)on;
}
volatile bool render_park_on;
void render_qmi_copy(void *dst, const void *src, uint32_t n);
void render_qmi_copy(void *dst, const void *src, uint32_t n) {
    memcpy(dst, src, n);
}
uint32_t video_app_us_left(void) {
    return 1000000u; // フレームが無いので、S: の仕事はいつでもしてよい
}
void filer_request_shot(const char *dir) {
    (void)dir;
}
bool filer_shot_busy(void) {
    return false;
}

// ---- USB ATA / HID / FDD / CD スタブ（USB MSC・FAT/exFAT/NTFS は本実装）----
usbata_bot_t usbata_bot[USBATA_ADDR_MAX];
void usbata_bot_reset(uint8_t daddr) {
    (void)daddr;
}
bool usbkbd_cancel_xfer(uint8_t daddr, uint8_t ep) {
    (void)daddr, (void)ep;
    return false;
}
bool usbkbd_request_restart(const char *why) {
    (void)why;
    return false;
}
bool usbufi_block_io(bool write, uint32_t lba, uint32_t n, uint8_t *buf,
                     void (*done)(bool ok)) {
    (void)write, (void)lba, (void)n, (void)buf, (void)done;
    return false;
}
bool usbufi_block_ready(uint8_t *daddr) {
    (void)daddr;
    return false;
}
bool isofs_busy(void) {
    return false;
}
void isofs_use_vimg(int slot) {
    (void)slot;
}
bool isofs_list(const char *path, usbfat_list_t *out,
                usbfat_write_done_fn done) {
    (void)path, (void)out, (void)done;
    return false;
}
bool isofs_stream(const char *path, const usbfat_stream_t *s) {
    (void)path, (void)s;
    return false;
}
