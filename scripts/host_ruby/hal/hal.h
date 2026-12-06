// ホスト試験用の mruby/c の HAL（scripts/test_ruby.py）。時計の割り込みは無し（MRBC_NO_TIMER）
#ifndef MRBC_SRC_HAL_H_
#define MRBC_SRC_HAL_H_
#include <unistd.h>
#define MRBC_SCHEDULER_EXIT 1
#define MRBC_TICK_UNIT 1
#define MRBC_TIMESLICE_TICK_COUNT 10
void mrbc_tick(void);
#define mrbc_hal_init()        ((void)0)
#define mrbc_hal_enable_irq()  ((void)0)
#define mrbc_hal_disable_irq() ((void)0)
#define mrbc_hal_idle_cpu()    (usleep(1000), mrbc_tick())
void mrbc_hal_abort(const char *s);
static inline int mrbc_hal_write(int fd, const void *buf, int nbytes) { return (int)write(fd, buf, nbytes); }
static inline int mrbc_hal_flush(int fd) { (void)fd; return 0; }
#define hal_init()               mrbc_hal_init()
#define hal_enable_irq()         mrbc_hal_enable_irq()
#define hal_disable_irq()        mrbc_hal_disable_irq()
#define hal_idle_cpu()           mrbc_hal_idle_cpu()
#define hal_write(fd,buf,nbytes) mrbc_hal_write(fd,buf,nbytes)
#define hal_flush(fd)            mrbc_hal_flush(fd)
#define hal_abort(s)             mrbc_hal_abort(s)
#endif
