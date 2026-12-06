// QEMU mps2-an505（Cortex-M33）でアセンブラの DSP の部品を試すための起動（2026-10-31）。
// 出力と終わりはセミホスティング（-semihosting）。リンカの台本は scripts/qemu_rtos/an505.ld を使う
#include <stdint.h>

extern int main(void);
extern uint32_t __bss_start, __bss_end, __stack_top;
void reset_handler(void);
static void hard_fault(void);

__attribute__((section(".vectors"), used)) static void (*const vectors[16])(void) = {
    (void (*)(void))&__stack_top, reset_handler, hard_fault, hard_fault, hard_fault, hard_fault, hard_fault, hard_fault,
};

static int semi(int op, void *arg) {
    register int r0 __asm("r0") = op; register void *r1 __asm("r1") = arg;
    __asm volatile ("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
void qputs(const char *s) { semi(0x04, (void *)s); }
__attribute__((noreturn)) void qexit(int code) { uint32_t a[2] = { 0x20026u, (uint32_t)code }; semi(0x20, a); for (;;) {} }

static void hard_fault(void) { qputs("HARDFAULT\n"); qexit(99); }

void reset_handler(void) {
    for (uint32_t *p = &__bss_start; p < &__bss_end; p++) *p = 0;
    *(volatile uint32_t *)0xE000ED88u |= 0xFu << 20;    // 浮動小数点
    __asm volatile ("dsb\n isb");
    qexit(main());
}

// ---- 書き出し（16 進の語を 1 行に並べる）----
static char obuf[4096];
static unsigned on;
static void flush(void) { obuf[on] = 0; qputs(obuf); on = 0; }
void qput_str(const char *s) { while (*s) { if (on >= sizeof obuf - 2u) flush(); obuf[on++] = *s++; } }
void qput_hex(uint32_t v) {
    static const char h[] = "0123456789abcdef";
    if (on >= sizeof obuf - 12u) flush();
    for (int i = 7; i >= 0; i--) obuf[on++] = h[(v >> (i * 4)) & 15u];
    obuf[on++] = ' ';
}
void qput_dec(uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    if (on >= sizeof obuf - 14u) flush();
    while (n) obuf[on++] = t[--n];
    obuf[on++] = ' ';
}
void qput_end(void) { qput_str("\n"); flush(); }
