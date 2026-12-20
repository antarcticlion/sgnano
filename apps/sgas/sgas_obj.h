// sgas_obj.h — sgas の -c（ELF32 の再配置可能オブジェクト）の書き手（2026-12-19、MIT License）
//
// どの CPU も、組んだもの全部を .text 1 つに入れる（sgas の .data などは同じ並びに続けて置く
// 決まりなので）。.bss が要る 6502 だけ、.bss も持つ。sgcc の -c が出すものと同じ形
// （SHT_RELA、e_machine と再配置の番号）なので、sgcc でつなげる。
#ifndef SGAS_OBJ_H
#define SGAS_OBJ_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*sgas_obj_error_fn)(const char *msg);

// e_machine と再配置の番号（apps/sgcc/sgcc_link.h と同じ）
enum {
    SGAS_EM_X86 = 3,
    SGAS_EM_68K = 4,
    SGAS_EM_ARM = 40,
    SGAS_EM_Z80 = 220,
    SGAS_EM_6502 = 0x6502
};
enum {
    SGAS_R_386_16 = 20,
    SGAS_R_386_PC16 = 21,
    SGAS_R_68K_32 = 1,
    SGAS_R_68K_PC16 = 5,
    SGAS_R_ARM_ABS32 = 2,
    SGAS_R_ARM_THM_CALL = 10,
    SGAS_R_ARM_THM_JUMP24 = 30,
    SGAS_R_ARM_THM_JUMP19 = 51,
    SGAS_R_Z80_8 = 1,
    SGAS_R_Z80_16 = 2,
    SGAS_R_Z80_ABS_HI = 0x80,
    SGAS_R_Z80_BR8 = 0x81,
    SGAS_R_6502_ABS16 = 1,
    SGAS_R_6502_LO = 2,
    SGAS_R_6502_HI = 3,
    SGAS_R_6502_BR8 = 4,
    SGAS_R_6502_ZP = 5
};
// 記号の居場所
enum { SGAS_SEC_UNDEF = 0, SGAS_SEC_TEXT = 1, SGAS_SEC_BSS = 2, SGAS_SEC_ABS = 0xFFF1 };

typedef struct sgas_obj sgas_obj_t;

sgas_obj_t *sgas_obj_new(uint16_t machine, uint32_t flags, bool big_endian);
void sgas_obj_free(sgas_obj_t *o);
// .global の名前（定義の前でも後でもよい）。カンマや空白で区切った並びを受ける
void sgas_obj_global(sgas_obj_t *o, const char *names);
// 定義した記号。func は M33 の Thumb の関数（値は奇数で渡す）
void sgas_obj_define(sgas_obj_t *o, const char *name, int sec, uint32_t value, bool func);
// 再配置。定義の無い名前は、書くときに未定義の GLOBAL になる
void sgas_obj_reloc(sgas_obj_t *o, uint32_t off, uint32_t type, const char *sym, int32_t add);
// 書く。.global だけで定義も参照も無い名前は誤りにしない（GNU as と同じ）
bool sgas_obj_write(sgas_obj_t *o, const uint8_t *text, uint32_t len, uint32_t align,
                    uint32_t bss_size, const char *path, sgas_obj_error_fn errfn);

#endif
