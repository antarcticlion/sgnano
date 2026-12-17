// m68krun.h — comrun の 68000 実行部（2026-12-15）
//
// sgcc のフラットイメージ、OS-9/68K のモジュール、CP/M-68K の .68K、
// Human68k の .X を 1MB のメモリ模型で走らせる。入出力は comrun.c の
// 標準入出力（パイプ・リダイレクト・端末）を関数の表で受け取る。
#ifndef SGNANO_APPS_COMRUN_M68KRUN_H
#define SGNANO_APPS_COMRUN_M68KRUN_H

#include <stdbool.h>
#include <stdint.h>

typedef struct comrun_io {
    void (*out_ch)(int ch);
    void (*out_flush)(void);
    void (*err_bytes)(const char *s, unsigned n);
    void (*err_str)(const char *s);
    int (*in_get)(bool *from_pipe); // 0..255、-1 = EOF、-2 = 止められた
    bool (*in_status)(void);
    void (*read_line_echo)(bool *from_pipe, bool echo, uint8_t *buf,
                           unsigned max, unsigned *out_n);
    bool *stopped;
    bool (*stop_requested)(void);
    void (*yield)(void);
    uint32_t (*ms)(void);
    // comrun のグラフィックブリッジ（sgcc の TRAP #15 0x6700+op。2026-12-16）
    uint32_t (*gfx_call)(unsigned op, const uint32_t *args);
} comrun_io_t;

// 戻り値はプログラムの終了コード（0..255、止められたら 130、画像が悪ければ 2）。
int comrun_run_m68k(const uint8_t *file, uint32_t len, int argc, char **argv,
                    const comrun_io_t *io);

#endif
