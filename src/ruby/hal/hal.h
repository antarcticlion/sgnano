// mruby/c の HAL（本体用、2026-10-11、SPEC_mruby.md）。mruby/c の src から "hal.h" で読まれる。
// tick はタイマー1 の割り込み（1ms、src/ruby/rbtick.c、SRAM）。出力はテキスト面の端末（src/ruby/rbterm.c）。
// スケジューラの1区切りごと・空いているときにアプリのループへ譲る（src/ruby/rbrun.c）
#ifndef MRBC_SRC_HAL_H_
#define MRBC_SRC_HAL_H_

#define MRBC_SCHEDULER_EXIT 1 // タスクが全部終わったら mrbc_run() から戻る
#define MRBC_TICK_UNIT 1      // ms
#define MRBC_TIMESLICE_TICK_COUNT 10 // 1 区切り 10ms
// mrbc_tick() と下請けは tick の割り込みで走るので SRAM へ（.time_critical は SDK のリンカが RAM に置く）
#define MRBC_TICK_ATTR __attribute__((section(".time_critical.mrbc_tick")))

#ifdef __cplusplus
extern "C" {
#endif

void mrbc_tick(void);
void mrbc_hal_init(void);
void mrbc_hal_enable_irq(void);
void mrbc_hal_disable_irq(void);
void mrbc_hal_idle_cpu(void);
void mrbc_hal_abort(const char *s);
int mrbc_hal_write(int fd, const void *buf, int nbytes);
static inline int mrbc_hal_flush(int fd) {
    (void)fd;
    return 0;
}

void rb_hal_after_slice(
    void); // スケジューラの1区切りごと（rrt0.c の sgnano の口）
#define MRBC_HAL_AFTER_SLICE() rb_hal_after_slice()

#define hal_init() mrbc_hal_init()
#define hal_enable_irq() mrbc_hal_enable_irq()
#define hal_disable_irq() mrbc_hal_disable_irq()
#define hal_idle_cpu() mrbc_hal_idle_cpu()
#define hal_write(fd, buf, nbytes) mrbc_hal_write(fd, buf, nbytes)
#define hal_flush(fd) mrbc_hal_flush(fd)
#define hal_abort(s) mrbc_hal_abort(s)

#ifdef __cplusplus
}
#endif
#endif
