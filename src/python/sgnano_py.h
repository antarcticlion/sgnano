// sgnano の MicroPython とファームの間の口（2026-10-30）。ライブラリ側はこの関数だけを呼ぶ。
#ifndef SGNANO_PY_H
#define SGNANO_PY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ruby/rbmach.h"

void sgnano_py_term_write(const char *s,
                          size_t n); // 端末（テキスト面と UART）へ
void sgnano_py_term_write_err(
    const char *s,
    size_t n); // stderr へ（シェルの子なら 2> で分けられる。2026-11-06）
int sgnano_py_key_read(void); // キーを 1 つ待つ（Enter は 0x0D）
uint32_t sgnano_py_ms(void);
uint32_t sgnano_py_us(void);
void sgnano_py_delay_us(uint32_t us);
void *sgnano_py_psram_alloc(size_t n, size_t align);
void sgnano_py_psram_free(void *p);
size_t sgnano_py_psram_largest(void);
const void *py_ipc_owner(void); // IPC の口の持ち主（Python の 1 つ 1 つ、pyrun.c）
bool sgnano_py_stop_requested(void); // ESC などで止める頼みが来た
void sgnano_py_set_interrupt_char(
    int c); // pyexec の実行の前後（-1 = 実行していない。2026-10-31）
int sgnano_py_key_read_nb(void); // キーが無ければ -1
int sgnano_py_key_read_line(
    void); // readline・input() の 1 バイト（IME を通す。2026-11-15）
unsigned sgnano_py_cell_width(unsigned cp); // 端末の桁の幅（全角 2）
void sgnano_py_text_puts(const char *s);
unsigned sgnano_py_term_cols(void);
unsigned sgnano_py_term_rows(void);

// Socket / TLS（MicroPython の socket モジュール）。tls=true なら TLS 1.2。
typedef struct sgnano_py_socket sgnano_py_socket_t;
sgnano_py_socket_t *sgnano_py_sock_open(const char *host, uint16_t port,
                                        bool tls, bool verify,
                                        const char *ca_pem,
                                        uint32_t timeout_ms);
int sgnano_py_sock_write(sgnano_py_socket_t *s, const void *buf, uint32_t len,
                         uint32_t timeout_ms);
int sgnano_py_sock_read(sgnano_py_socket_t *s, void *buf, uint32_t len,
                        uint32_t timeout_ms);
void sgnano_py_sock_close(sgnano_py_socket_t *s);
bool sgnano_py_sock_closed(sgnano_py_socket_t *s);
const char *sgnano_py_sock_error(sgnano_py_socket_t *s);
unsigned sgnano_py_sock_available(sgnano_py_socket_t *s);
bool sgnano_py_sock_peer(sgnano_py_socket_t *s, char *ip, uint32_t n,
                         uint16_t *port);

// ファイル / S:（MicroPython の os モジュール）
typedef void (*sgnano_py_dirent_cb)(const char *name, unsigned len, bool is_dir,
                                    uint32_t size, void *user);
int sgnano_py_os_stat(const char *path, bool *is_dir, uint32_t *size,
                      uint32_t *mtime);
int sgnano_py_os_list(const char *path, sgnano_py_dirent_cb cb, void *user);
int sgnano_py_os_remove(const char *path);
int sgnano_py_os_rename(const char *from, const char *to);
int sgnano_py_os_mkdir(const char *path);
int sgnano_py_os_read_file(const char *path, void *buf, uint32_t max,
                           uint32_t *got);
int sgnano_py_os_write_file(const char *path, const void *buf, uint32_t len);
const char *sgnano_py_os_error(void);
int sgnano_py_os_getcwd(char *buf, unsigned n);
bool sgnano_py_abs_path(
    const char *path, char *out,
    unsigned n); // いまのフォルダから絶対パスへ（Music など）

// 画面・テキスト・入力・音（Ruby の Machine 相当）
int sgnano_py_set_mode(int m);
bool sgnano_py_fb_visible(void);
void sgnano_py_set_fb_visible(bool on);
bool sgnano_py_text_visible(void);
void sgnano_py_set_text_visible(bool on);
void sgnano_py_set_disp_page(int p); // FB の表示・書き込みページ（2026-11-01）
void sgnano_py_set_write_page(int p);
void sgnano_py_vsync(unsigned n);
void sgnano_py_text_clear(uint32_t attr);
unsigned sgnano_py_text_put(unsigned x, unsigned y, const char *s, unsigned n,
                            uint32_t attr);
uint32_t sgnano_py_text_attr(void);
void sgnano_py_text_set_attr(uint32_t attr);
unsigned sgnano_py_text_rows(void);
unsigned sgnano_py_text_cols(void);
bool sgnano_py_text_get(unsigned x, unsigned y, uint32_t *code, uint32_t *attr);
bool sgnano_py_text_attr_at(unsigned x, unsigned y, uint32_t attr);
void sgnano_py_video_info(rbm_video_info_t *o);
void sgnano_py_core_stat(rbm_core_stat_t *o, uint32_t *sub_pct_x10,
                         uint32_t *sub_us);
void sgnano_py_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us);
uint32_t sgnano_py_core_id(void);
unsigned sgnano_py_task_info(rbm_task_info_t *out, unsigned max);
void sgnano_py_sys_info(rbm_sys_info_t *o);
// ---- ヒープ（2026-11-03）----
uint32_t sgnano_py_heap_reserve(
    uint32_t bytes); // 最小ヒープを上げる（戻り値は確保した合計）
uint32_t sgnano_py_heap_min(void);
uint32_t sgnano_py_heap_total(void);
uint32_t sgnano_py_heap_used(void);
uint32_t sgnano_py_heap_free_bytes(void);
void sgnano_py_mouse(rbm_mouse_t *o);
void sgnano_py_tablet(rbm_tablet_t *o);
bool sgnano_py_pad(int i, rbm_pad_t *o);
bool sgnano_py_storage(int i, rbm_msc_t *o);
bool sgnano_py_snd_play(const void *data, uint32_t len, bool loop,
                        const char **why);
void sgnano_py_snd_stop(void);
bool sgnano_py_snd_pause(bool pause);
bool sgnano_py_snd_playing(void);
bool sgnano_py_snd_paused(void);
uint32_t sgnano_py_snd_length(void);

#endif
