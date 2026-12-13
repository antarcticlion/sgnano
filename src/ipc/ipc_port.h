// ipc.c の下回り（ファームは M33BEATOS、ホストの試しは pthread）
#ifndef SGNANO_IPC_PORT_H
#define SGNANO_IPC_PORT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef IPC_HOST
#include <pthread.h>
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    uint32_t count, max;
} ipc_psem_t;
#else
#include "rtos/m33beatos.h"
typedef mb_sem_t ipc_psem_t;
#endif

void ipc_port_lock(void); // 表の短い排他（待ちを入れない）
void ipc_port_unlock(void);
// 表（名前・口）の置き場。一度取ったら返さない。PSRAM でよい
void *ipc_port_table_alloc(uint32_t n);
// カーネルの待ちの置き場（セマフォ）。SRAM（カーネルが割り込みを止めて触る）
void *ipc_port_sync_alloc(uint32_t n);
void ipc_port_sync_free(void *p);
// 中身（共有メモリ・キューの通）。PSRAM
// のキャッシュを通らない窓（どのタスクからも同じに見える）
void *ipc_port_data_alloc(uint32_t n);
void ipc_port_data_free(void *p);
void ipc_port_sem_init(ipc_psem_t *s, uint32_t count, uint32_t max);
// 0 = 取れた、-SGX_ETIMEDOUT・-SGX_EINTR
int ipc_port_sem_take(ipc_psem_t *s, uint32_t us);
bool ipc_port_sem_give(ipc_psem_t *s); // false = 上限
uint32_t ipc_port_sem_count(const ipc_psem_t *s);
void *ipc_port_self(void);   // いまのタスク
// 待てる所か（Core 0 のサブタスク・割り込みは false）
bool ipc_port_task_ok(void);

#endif
