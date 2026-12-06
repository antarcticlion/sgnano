// sgbasic をファームに組み込むときの読み替え（2026-10-31）。CMake の sgbasic_fw が、sgbasic のソースすべての先頭に読み込ませる（-include）。
// sgbasic は SGX のプログラムとして書かれていて、libc の口（malloc・exit など）と関数の表（sgx）を自分で持つ（src/target/sgnano/sgx_libc.c）。
// ファームの中ではそれらがファームのものとぶつかるので、sgbasic の中だけ別の名前にする。printf・snprintf はファームのもの（UART のログ）をそのまま使う
#ifndef SGNANO_BASIC_FW_H
#define SGNANO_BASIC_FW_H
#define malloc sgb_malloc
#define free sgb_free
#define calloc sgb_calloc
#define realloc sgb_realloc
#define strdup sgb_strdup
#define strndup sgb_strndup
#define exit sgb_exit
#define _exit sgb_exit
#define abort sgb_abort
#define sgx sgb_sgx
// newlib の strtod は中で newlib の確保（_Balloc -> _calloc_r）を使う。ファームは newlib の確保を「いつも失敗」にしてある（vmem.c の __wrap__sbrk）ので、
// 自前の確保を使わない変換へ（sgb_fw.c）
#define strtod sgb_strtod
#define strtof sgb_strtof
#define atof sgb_atof
// fprintf(stderr, ...) はコンパイラが fwrite に替え、newlib の stdio 一式（FILE の仕組みと確保、SRAM に約 8KB）を引き込む。ファームの printf（UART のログ）へ
#define fprintf(f, ...) printf(__VA_ARGS__)
// 読み替えた口の宣言（2026-11-01）: bison の parser.c は <stdlib.h> を読まずに malloc / free を呼ぶので、宣言の無い関数の呼び出しになっていた
// （GCC 10 の警告は -w で消え、GCC 14 では誤り）。<stdlib.h> を読むファイルでは同じ宣言がもう一度来るだけ
#include <stddef.h>
void *sgb_malloc(size_t n);
void sgb_free(void *p);
void *sgb_calloc(size_t a, size_t b);
void *sgb_realloc(void *p, size_t n);
char *sgb_strdup(const char *s);
char *sgb_strndup(const char *s, size_t m);
// ファーム内の複数インスタンス同時実行（2026-11-24）。SGX の program_id()（0..SGB_MAX_INST-1）ごとに状態を分ける
#define SGB_MULTI_INST 1
#define SGB_MAX_INST 8u
unsigned sgb_slot(void);
#endif
