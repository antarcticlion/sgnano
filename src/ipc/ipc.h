// POSIX IPC に倣う共有メモリ・メッセージキュー・名前つきセマフォ・ミューテック
// ス（α4、2026-12-12）
//
// SGX ABI 5.42（sgx.c）と mruby・MicroPython・SG BASIC が同じこの層を使う。
// プログラムをまたいで
// 名前で開ける（名前は種類ごとの名前の空間。頭の '/' はあってもなくてもよい）。
// mmap は無い:
// 共有メモリは番地を返す（MMU が無いので、その番地をどのタスクでも直に使える）
// 。
//
// 片づけ: 開いた口（ハンドル）は開いた持ち主（プログラム）に結ぶ。
// 持ち主が終わると
// ipc_close_owner がその口を閉じ、持っていたミューテックスを返す。
// 名前の付いたものは
// unlink されるまで残る（POSIX と同じ）。unlink のあとも、
// 開いている口が閉じるまで中身は残る。
#ifndef SGNANO_IPC_H
#define SGNANO_IPC_H

#include <stdbool.h>
#include <stdint.h>

// 名前の表（名前の無いセマフォ・ミューテックスも 1 つずつ使う）
#define IPC_NAMES 32
#define IPC_HANDLES 64  // 開いている口の数（全体で）
#define IPC_NAME_MAX 31 // 名前の長さ（頭の '/' を除く）

#define IPC_SHM 1
#define IPC_MQ 2
#define IPC_SEM 3
#define IPC_MUTEX 4

#define IPC_CREAT 1u
#define IPC_EXCL 2u

#define IPC_SHM_MAX (2u * 1024u * 1024u) // 共有メモリ 1 つの上限
#define IPC_MQ_MAXMSG 256u
#define IPC_MQ_MSGSIZE 8192u
#define IPC_MQ_BYTES (256u * 1024u) // maxmsg x msgsize の上限
#define IPC_MQ_PRIO_MAX 32u         // 優先度は 0〜31
#define IPC_SEM_VALUE_MAX 32767u
#define IPC_WAIT_FOREVER 0xFFFFFFFFu

typedef struct {
    uint32_t maxmsg, msgsize, curmsgs;
} ipc_mq_attr_t;

typedef struct {
    uint8_t kind;  // IPC_*
    bool unlinked; // unlink 済み（開いている口が閉じたら消える）
    uint16_t refs; // 開いている口の数
    char name[IPC_NAME_MAX + 1];
    uint32_t size;    // 共有メモリの大きさ / キューの 1 通の上限
    uint32_t maxmsg;  // キュー
    uint32_t curmsgs; // キューにたまっている数
    int32_t value;    // セマフォの値・ミューテックスの入れ子（0 = 空き）
} ipc_info_t;

// 止める頼みを見る関数（待つ間 20ms ごとに呼ぶ。true で -SGX_ECANCELED）。NULL
// でよい
typedef bool (*ipc_stop_fn)(void);

// どれも戻り値は >= 0 が成功、負は -SGX_E*（sgx_api.h の番号）
int ipc_shm_open(const void *owner, const char *name, uint32_t flags,
                 uint32_t size);
void *ipc_shm_addr(int h, uint32_t *size);

int ipc_mq_open(const void *owner, const char *name, uint32_t flags,
                uint32_t maxmsg, uint32_t msgsize);
int ipc_mq_send(int h, const void *msg, uint32_t len, unsigned prio,
                uint32_t timeout_us, ipc_stop_fn stop);
// 受け取った長さを返す。size は 1 通の上限（msgsize）以上
int ipc_mq_receive(int h, void *buf, uint32_t size, unsigned *prio,
                   uint32_t timeout_us, ipc_stop_fn stop);
int ipc_mq_getattr(int h, ipc_mq_attr_t *a);

// name が NULL か "" なら名前の無いもの（閉じると消える）
int ipc_sem_open(const void *owner, const char *name, uint32_t flags,
                 uint32_t value);
int ipc_sem_wait(int h, uint32_t timeout_us, ipc_stop_fn stop); // 0 = trywait
int ipc_sem_post(int h);
int ipc_sem_getvalue(int h);

// 持ち主だけが返せる。同じタスクは入れ子で取れる
int ipc_mutex_open(const void *owner, const char *name, uint32_t flags);
int ipc_mutex_lock(int h, uint32_t timeout_us, ipc_stop_fn stop);
int ipc_mutex_unlock(int h);

int ipc_close(int h);
int ipc_unlink(int kind, const char *name); // kind 0 = どの種類でも
int ipc_kind(int h);                        // 口の種類（負は誤り）
// 名前の表の写し。全部の数を返す（max までを out に書く）
int ipc_list(ipc_info_t *out, unsigned max);

void ipc_close_owner(const void *owner); // プログラムの終わりに

#endif
