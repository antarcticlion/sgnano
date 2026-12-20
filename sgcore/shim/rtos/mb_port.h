// 同じく "rtos/mb_port.h"（カーネルの排他の口だけを使う）
#include <m33beatos.h>
uint32_t mb_port_irq_save(void);
void mb_port_irq_restore(uint32_t saved);
