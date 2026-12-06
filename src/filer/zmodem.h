// ZMODEM の送受信（2026-10-16）。機器に依らない部分: 読み書きの口（zm_io_t）を通して 1 バイトずつ話す。
// 実機は fzm.c（UART の環・ファイラー・rbfs）、ホスト試験は scripts/host_zm/（lrzsz の sz / rz と擬似端末で）がこの口を用意する。
#ifndef SGNANO_FILER_ZMODEM_H
#define SGNANO_FILER_ZMODEM_H

#include <stdbool.h>
#include <stdint.h>

#define ZM_TIMEOUT (-1) // getc: 時間切れ
#define ZM_CANCEL (-2)  // getc: 使う人が止めた

typedef struct zm_io {
    void *u;
    int (*getc)(
        void *u,
        unsigned timeout_ms); // 1 バイト（0..255）か ZM_TIMEOUT / ZM_CANCEL
    void (*put)(void *u, const uint8_t *p, unsigned n); // 送る（溜めてよい）
    void (*flush)(void *u); // 溜めた分を送り終えるまで待つ
    bool (*rx_ready)(
        void *u); // 受け取ったバイトがあるか（送る側が相手の知らせを見る）
    // 受け取る側（zm_receive）
    // 0 = 受け取る、1 = 飛ばす（ZSKIP）、-1 = やめる。why に理由（飛ばす・やめるとき）
    int (*rx_open)(void *u, const char *name, uint32_t size, uint32_t mtime,
                   const char **why);
    bool (*rx_data)(void *u, uint32_t pos, const uint8_t *p, unsigned n);
    bool (*rx_close)(void *u, uint32_t len,
                     const char **why); // 全部受け取った: 書き出す
    // 送る側（zm_send）
    int (*tx_read)(void *u, uint32_t pos, uint8_t *p,
                   unsigned n); // 読めたバイト数（負は失敗）
    void (*progress)(void *u, uint32_t done,
                     uint32_t total); // 進み具合（何度でも）
    uint16_t
        rx_buf; // 受け取る側が知らせる受け場の大きさ（この数ごとに送り手は ZCRCW で待つ。0 = 8KB で区切る）
} zm_io_t;

// 作業の置き場の大きさ（約 2KB。パケットの受け場を含む）。呼び手が用意して渡す（静的に持つと SRAM の .bss に入るので）
unsigned zm_work_size(void);
// 受け取る（相手は sz）。受け取ったファイルの数を返す（失敗は -1）。msg に結果の文
int zm_receive(const zm_io_t *io, void *work, char *msg, unsigned n);
// 1 つのファイルを送る（相手は rz）。0 = 送った、-1 = 失敗。msg に結果の文
int zm_send(const zm_io_t *io, void *work, const char *name, uint32_t size,
            uint32_t mtime, char *msg, unsigned n);

#endif
