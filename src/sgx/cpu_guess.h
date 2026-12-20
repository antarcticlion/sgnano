// cpu_guess.h — プログラムバイナリの CPU 判別（2026-12-15、ABI 5.45/5.46/5.47）
#ifndef SGNANO_CPU_GUESS_H
#define SGNANO_CPU_GUESS_H

#include <stdint.h>

// 判別結果（SGX_CPU_* と同じ番号）
enum {
    CPU_GUESS_UNKNOWN = 0,
    CPU_GUESS_X86 = 1,
    CPU_GUESS_6502 = 2,  // CP/M-65 の .COM を含む
    CPU_GUESS_Z80 = 3,   // CP/M-80 の .COM を含む
    CPU_GUESS_68000 = 4 // 68000（sgcc・OS-9/68K・CP/M-68K・Human68k .X）
};

// 先頭 len バイト（最大 4096 バイトほどを見る）から CPU を推測する。
// x86（DOS COM）、6502（CP/M-65 の .COM と素の 6502）、Z80（CP/M-80 の .COM と
// 素の Z80）、68000（sgcc のフラットイメージ・OS-9 モジュール・CP/M-68K .68K・
// Human68k .X）を返す。当てはまらなければ UNKNOWN。
int cpu_guess_binary(const uint8_t *data, uint32_t len);

// 同じ判定を、人が読む「CPU と形式」の名前で返す（例 "x86 DOS"、
// "68000 Human68k"）。当てはまらなければ NULL（2026-12-19）
const char *cpu_guess_format(const uint8_t *data, uint32_t len);

#endif
