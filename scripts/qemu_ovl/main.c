// オーバーレイの試しを QEMU mps2-an505（Cortex-M33）で走らせる（2026-11-06、scripts/test_overlay.py）。
// パック（OVL_PATH）はホストのファイルを、セミホスティングの OPEN / SEEK / READ で好きな位置から読む（実機の ra_read の代わり）。
// スロットは RAM の .bss の 128KB x 2。起動・出力は scripts/qemu_dsp/start.c を使う
#include <stdint.h>
#include <string.h>
#include "ovl_test.h"

void qputs(const char *s);

static int semi(int op, void *arg) {
    register int r0 __asm("r0") = op; register void *r1 __asm("r1") = arg;
    __asm volatile ("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
static int fh = -1;
static uint32_t reads;
static int f_read(void *user, uint32_t off, void *dst, uint32_t len) {
    (void)user;
    uint32_t a[3] = { (uint32_t)fh, off, 0 };
    if (semi(0x0A, a) != 0) return -9;                  // SYS_SEEK
    uint32_t b[3] = { (uint32_t)fh, (uint32_t)(uintptr_t)dst, len };
    reads++;
    return semi(0x06, b) == 0 ? 0 : -9;                 // SYS_READ: 読めなかったバイト数
}
static void line(const char *s) { qputs(s); qputs("\n"); }

static uint8_t slot0[128u * 1024u] __attribute__((aligned(8)));
static uint8_t slot1[128u * 1024u] __attribute__((aligned(8)));

int main(void) {
    static const char path[] = OVL_PATH;
    uint32_t a[3] = { (uint32_t)(uintptr_t)path, 1, (uint32_t)strlen(path) };   // モード 1 = "rb"
    fh = semi(0x01, a);
    if (fh < 0) { line("E file"); line("END fail"); return 1; }
    const ovl_test_env_t env = { f_read, NULL, NULL, { slot0, slot1 }, sizeof slot0, line, 300, NULL };
    return ovl_run_tests(&env);
}
