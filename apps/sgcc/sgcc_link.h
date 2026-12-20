// sgcc_link.h — sgcc のリンカースクリプト（GNU ld 風のサブセット）とセクション配置
// 2026-12-15 (MIT License)
#ifndef SGCC_LINK_H
#define SGCC_LINK_H

#include "sgcc.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct sgcc_link_script sgcc_link_script_t;

// 入力セクションの断片（関数 1 本、データ 1 個など）。名前は .text / .mysec など。
typedef struct sgcc_link_chunk {
    const char *name;  // 入力セクション名（スクリプトの *(.text .text.*) と照合）
    const char *owner; // 表示用の名前（関数名・変数名など）
    uint32_t size;
    uint32_t align;
    bool is_bss; // 中身を持たない（0 初期化）断片のヒント
    void *user;  // ターゲットが自由に使う
    // 配置結果
    bool placed;
    bool discarded;
    bool noload;
    int out_index;
    uint32_t vma;
    uint32_t lma;
} sgcc_link_chunk_t;

typedef struct sgcc_link_output {
    char *name;
    uint32_t vma;
    uint32_t lma;
    uint32_t size;
    bool noload;
    uint8_t fill; // FILL(...) の値（既定 0）
} sgcc_link_output_t;

// スクリプトをファイル／文字列から読む。
sgcc_link_script_t *sgcc_link_parse_file(const char *path, sgcc_diag_t *diag);
sgcc_link_script_t *sgcc_link_parse_string(const char *src, const char *filename,
                                           sgcc_diag_t *diag);
void sgcc_link_free(sgcc_link_script_t *ls);

// 断片をスクリプトの MEMORY / SECTIONS に従って配置する。
bool sgcc_link_layout(sgcc_link_script_t *ls, sgcc_link_chunk_t *chunks,
                      int nchunks, sgcc_diag_t *diag);

// ENTRY(...) の名前（なければ NULL）と、スクリプトで定義した記号の値。
const char *sgcc_link_entry(const sgcc_link_script_t *ls);
bool sgcc_link_symbol(const sgcc_link_script_t *ls, const char *name,
                      uint32_t *out);
const sgcc_link_output_t *sgcc_link_outputs(const sgcc_link_script_t *ls,
                                             int *n_out);
const sgcc_link_output_t *sgcc_link_chunk_output(const sgcc_link_script_t *ls,
                                                  const sgcc_link_chunk_t *ch);

// ---- ELF オブジェクト出力・読み込み・6502 リンク・逆アセンブリ（2026-12-16）----
// システムの <elf.h> に頼らず、必要な ELF32 の形だけを自前で書く/読む。
#define SGCC_ELF_MACHINE_6502 0x6502u
#define SGCC_ELF_MACHINE_M33 40u    // EM_ARM (ELF の ARM は Thumb 混在)
#define SGCC_ELF_MACHINE_X86 3u     // EM_386（16 ビット DOS コードを e_flags で区別）
#define SGCC_ELF_MACHINE_Z80 220u   // EM_Z80
#define SGCC_ELF_MACHINE_68000 4u   // EM_68K
enum {
    SGCC_ELF_R6502_NONE = 0,
    SGCC_ELF_R6502_ABS16 = 1,   // 2 バイト絶対番地（上位バイトを CP/M-65 再配置へ）
    SGCC_ELF_R6502_ABS_LO = 2,  // 1 バイト下位
    SGCC_ELF_R6502_ABS_HI = 3,  // 1 バイト上位（再配置へ）
    SGCC_ELF_R6502_BR8 = 4,     // 相対 8 ビット分岐
    SGCC_ELF_R6502_ZP = 5       // ZP 番地バイト（値は変えず ZP 再配置表へ）
};
// Z80 (EM_Z80) の再配置。R_Z80_8=1 / R_Z80_16=2 に合わせ、上位バイトと
// 相対 8 ビット分岐は sgcc 独自の番号にする。
enum {
    SGCC_ELF_R_Z80_8 = 1,       // 1 バイト絶対（下位バイト）
    SGCC_ELF_R_Z80_16 = 2,      // 2 バイト絶対（リトルエンディアン）
    SGCC_ELF_R_Z80_ABS_HI = 0x80, // sgcc 独自: 16 ビット値の上位バイト
    SGCC_ELF_R_Z80_BR8 = 0x81   // sgcc 独自: 相対 8 ビット分岐（PC=位置+1）
};
// 68000 (EM_68K) の e_flags 下位 2 ビット: 出力形式（0=flat, 1=Human68k, 2=CP/M-68K, 3=OS-9）
#define SGCC_ELF_68K_FMT_MASK 0x3u
// 68000 の再配置: R_68K_32=1, R_68K_PC16=5 は標準。A6 相対 d16 は sgcc 独自。
enum { SGCC_ELF_R68K_A6D16 = 0x80 };
enum { SGCC_ELFB_LOCAL = 0, SGCC_ELFB_GLOBAL = 1, SGCC_ELFB_WEAK = 2 };
enum {
    SGCC_ELFT_NOTYPE = 0,
    SGCC_ELFT_OBJECT = 1,
    SGCC_ELFT_FUNC = 2,
    SGCC_ELFT_SECTION = 3
};

typedef struct sgcc_elf_module sgcc_elf_module_t;
typedef struct sgcc_elf_obj sgcc_elf_obj_t;

// オブジェクト生成用（ターゲットのバックエンドが使う）
sgcc_elf_module_t *sgcc_elf_module_new(uint16_t machine, uint32_t flags,
                                       bool big_endian, sgcc_diag_t *diag);
void sgcc_elf_module_free(sgcc_elf_module_t *m);
int sgcc_elf_module_add_section(sgcc_elf_module_t *m, const char *name,
                                uint32_t align, bool is_bss,
                                sgcc_diag_t *diag);
uint32_t sgcc_elf_module_reserve(sgcc_elf_module_t *m, int sec,
                                 uint32_t size, uint32_t align,
                                 const uint8_t *data, sgcc_diag_t *diag);
bool sgcc_elf_module_add_symbol(sgcc_elf_module_t *m, const char *name,
                                int sec, uint32_t value, uint32_t size,
                                int bind, int type, sgcc_diag_t *diag);
bool sgcc_elf_module_add_reloc(sgcc_elf_module_t *m, int sec, uint32_t off,
                               uint32_t type, const char *sym,
                               int32_t addend, sgcc_diag_t *diag);
bool sgcc_elf_module_write(sgcc_elf_module_t *m, uint8_t **out,
                           uint32_t *out_len, sgcc_diag_t *diag);

// 読み込み（リンク・逆アセンブリ）
sgcc_elf_obj_t *sgcc_elf_parse_file(const char *path, sgcc_diag_t *diag);
sgcc_elf_obj_t *sgcc_elf_parse_memory(const uint8_t *data, uint32_t len,
                                      const char *name, sgcc_diag_t *diag);
void sgcc_elf_obj_free(sgcc_elf_obj_t *o);
uint16_t sgcc_elf_obj_machine(const sgcc_elf_obj_t *o);
uint32_t sgcc_elf_obj_flags(const sgcc_elf_obj_t *o);
const char *sgcc_elf_obj_name(const sgcc_elf_obj_t *o);
bool sgcc_elf_is_elf_file(const char *path);
// 未定義シンボルから実行時に必要なソース（base/math/stdio）を判定する
void sgcc_elf_runtime_needs(sgcc_elf_obj_t *const *objs, int nobjs,
                            bool *need_base, bool *need_math, int *need_stdio);
// 未定義シンボル名を重複なく集める（リンク時の実行時の入口集合に使う）
// どれかのオブジェクトが name を定義しているか
bool sgcc_elf_defines(sgcc_elf_obj_t *const *objs, int nobjs, const char *name);
// libc の口への参照の末尾の '?' を外す（sgcc_libc_ref）
void sgcc_elf_strip_optional(sgcc_elf_obj_t *const *objs, int nobjs);
bool sgcc_elf_collect_undefined(sgcc_elf_obj_t *const *objs, int nobjs,
                                char ***out_names, int *out_n);
void sgcc_elf_free_names(char **names, int n);
// 複数 ELF オブジェクトを 6502 CP/M-65 .COM にリンクし、必要ならマップと
// 全体逆アセンブリを書く。
bool sgcc_elf_link_6502(sgcc_elf_obj_t *const *objs, int nobjs,
                        const char *out_path, const char *map_path,
                        const char *disasm_path, sgcc_diag_t *diag);
// 6502 以外の全ターゲットの ELF オブジェクトリンク（-T/-Map/--disasm-out 対応）。
bool sgcc_elf_link_objects(sgcc_elf_obj_t *const *objs, int nobjs,
                           const sgcc_target_t *tgt, const sgcc_opts_t *opts,
                           const char *out_path, sgcc_diag_t *diag);
// .o（ELF）またはリンク済みの実行ファイルを逆アセンブルする。
bool sgcc_elf_disasm_file(const char *path, FILE *out, sgcc_diag_t *diag);

#endif
