// target_6502_vm.inc — 6502/65C02 向けバイトコード IR のネイティブ展開と共有ヘルパー
// 2026-12-16 (MIT License)
// target_6502.c から include される。実行時解釈器は置かず、コンパイル時に各 VM 命令を
// 6502 の JSR / 分岐 / 即値処理へ展開する。評価スタックは ZP_VSP が指す 4 バイト値の
// 並び（__sgcc_vm_stack）で、各値はリトルエンディアン。
#include "sgcc_vm_ops.h"

// ゼロページ予備領域 26..27 を VM 評価スタックのポインタに使う
#define ZP_VSP 26

// ---- 6502 の小さな命令ヘルパ ----
static void v6502_ldx_zp(t6502_ctx_t *c, uint8_t z) { b8(&c->img, 0xA6); emit_zp_operand(c, z); }
static void v6502_ldy_zp(t6502_ctx_t *c, uint8_t z) { b8(&c->img, 0xA4); emit_zp_operand(c, z); }
static void v6502_stx_zp(t6502_ctx_t *c, uint8_t z) { b8(&c->img, 0x86); emit_zp_operand(c, z); }
static void v6502_sty_zp(t6502_ctx_t *c, uint8_t z) { b8(&c->img, 0x84); emit_zp_operand(c, z); }
static void v6502_txa(t6502_ctx_t *c) { b8(&c->img, 0x8A); }
static void v6502_e_adc_imm(t6502_ctx_t *c, uint8_t v) { b8(&c->img, 0x69); b8(&c->img, v); }
static void v6502_e_cmp_imm(t6502_ctx_t *c, uint8_t v) { b8(&c->img, 0xC9); b8(&c->img, v); }
static void v6502_e_jmp_ind_abs(t6502_ctx_t *c, const char *sym, int32_t add) {
    b8(&c->img, 0x6C);
    emit_abs16(c, sym, add);
}

// ptrslot = ZP_VSP + delta
static void v6502_ptr_from_vsp(t6502_ctx_t *c, int delta, uint8_t ptrslot) {
    uint16_t d = (uint16_t)(int16_t)delta;
    e_lda_zp(c, ZP_VSP);
    e_clc(c);
    v6502_e_adc_imm(c, (uint8_t)(d & 0xFFu));
    e_sta_zp(c, ptrslot);
    e_lda_zp(c, ZP_VSP + 1);
    v6502_e_adc_imm(c, (uint8_t)(d >> 8));
    e_sta_zp(c, (uint8_t)(ptrslot + 1));
}

static void v6502_vsp_add(t6502_ctx_t *c, int delta) {
    uint16_t d = (uint16_t)(int16_t)delta;
    e_lda_zp(c, ZP_VSP);
    e_clc(c);
    v6502_e_adc_imm(c, (uint8_t)(d & 0xFFu));
    e_sta_zp(c, ZP_VSP);
    e_lda_zp(c, ZP_VSP + 1);
    v6502_e_adc_imm(c, (uint8_t)(d >> 8));
    e_sta_zp(c, ZP_VSP + 1);
}

// (ptrslot),Y -> zp+i
static void v6502_copy_ptr_to_zp(t6502_ctx_t *c, uint8_t ptrslot,
                                 uint8_t zp, int count) {
    for (int i = 0; i < count; i++) {
        e_ldy_imm(c, (uint8_t)i);
        e_lda_ind_y(c, ptrslot);
        e_sta_zp(c, (uint8_t)(zp + i));
    }
}

// zp+i -> (ptrslot),Y
static void v6502_copy_zp_to_ptr(t6502_ctx_t *c, uint8_t zp,
                                 uint8_t ptrslot, int count) {
    for (int i = 0; i < count; i++) {
        e_ldy_imm(c, (uint8_t)i);
        e_lda_zp(c, (uint8_t)(zp + i));
        e_sta_ind_y(c, ptrslot);
    }
}

static void v6502_jcc(t6502_ctx_t *c, uint8_t cond, const char *lbl) {
    emit_jcc_far(c, cond, lbl);
}

// ---- 評価スタックと共有ヘルパ ----
static void emit_vm6502_stack_helpers(t6502_ctx_t *c) {
    sym_define(c, "__sgcc_vm_top_to_res", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_PTR);
    v6502_copy_ptr_to_zp(c, ZP_PTR, ZP_RES, 4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_top_to_tmp", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_rts(c);

    sym_define(c, "__sgcc_vm_res_to_top", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_PTR);
    v6502_copy_zp_to_ptr(c, ZP_RES, ZP_PTR, 4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_bin_load", c->img.len);
    v6502_ptr_from_vsp(c, -8, ZP_PTR);
    v6502_copy_ptr_to_zp(c, ZP_PTR, ZP_OP, 4);
    v6502_ptr_from_vsp(c, -4, ZP_PTR);
    v6502_copy_ptr_to_zp(c, ZP_PTR, ZP_RES, 4);
    v6502_vsp_add(c, -4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_bin_done", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_PTR);
    v6502_copy_zp_to_ptr(c, ZP_RES, ZP_PTR, 4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_drop", c->img.len);
    v6502_vsp_add(c, -4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_push_res4", c->img.len);
    v6502_ptr_from_vsp(c, 0, ZP_PTR);
    v6502_copy_zp_to_ptr(c, ZP_RES, ZP_PTR, 4);
    v6502_vsp_add(c, 4);
    e_rts(c);

    sym_define(c, "__sgcc_vm_push0", c->img.len);
    e_lda_imm(c, 0);
    for (int i = 0; i < 4; i++) e_sta_zp(c, (uint8_t)(ZP_RES + i));
    emit_jmp(c, "__sgcc_vm_push_res4");

    sym_define(c, "__sgcc_vm_push1", c->img.len);
    e_lda_imm(c, 1);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    for (int i = 1; i < 4; i++) e_sta_zp(c, (uint8_t)(ZP_RES + i));
    emit_jmp(c, "__sgcc_vm_push_res4");

    sym_define(c, "__sgcc_vm_push_a_z", c->img.len);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    for (int i = 1; i < 4; i++) e_sta_zp(c, (uint8_t)(ZP_RES + i));
    emit_jmp(c, "__sgcc_vm_push_res4");

    char lpos[48];
    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_push_a_s", c->img.len);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_zp(c, ZP_RES);
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    define_label(c, lpos);
    e_lda_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_push_res4");

    sym_define(c, "__sgcc_vm_push_ax_z", c->img.len);
    v6502_stx_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_push_res4");

    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_push_ax_s", c->img.len);
    v6502_stx_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    e_lda_zp(c, (uint8_t)(ZP_RES + 1));
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    define_label(c, lpos);
    emit_jmp(c, "__sgcc_vm_push_res4");

    sym_define(c, "__sgcc_vm_dup", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    emit_jmp(c, "__sgcc_vm_push_res4");
}

// ---- メモリ読み書き ----
static void emit_vm6502_mem_helpers(t6502_ctx_t *c) {
    char lpos[48];
    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_load8u", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_load8s", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    e_lda_zp(c, ZP_RES);
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    define_label(c, lpos);
    emit_jmp(c, "__sgcc_vm_res_to_top");

    sym_define(c, "__sgcc_vm_load16u", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_iny(c);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_load16s", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_iny(c);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    e_lda_zp(c, (uint8_t)(ZP_RES + 1));
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    define_label(c, lpos);
    emit_jmp(c, "__sgcc_vm_res_to_top");

    sym_define(c, "__sgcc_vm_load32", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    v6502_copy_ptr_to_zp(c, ZP_PTR, ZP_RES, 4);
    emit_jmp(c, "__sgcc_vm_res_to_top");

    for (int n = 1; n <= 4; n <<= 1) {
        const char *name = (n == 1) ? "__sgcc_vm_store8" :
                           (n == 2) ? "__sgcc_vm_store16" : "__sgcc_vm_store32";
        sym_define(c, name, c->img.len);
        v6502_ptr_from_vsp(c, -4, ZP_TMP);
        e_ldy_imm(c, 0);
        e_lda_ind_y(c, ZP_TMP);
        e_sta_zp(c, ZP_PTR);
        e_iny(c);
        e_lda_ind_y(c, ZP_TMP);
        e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
        v6502_ptr_from_vsp(c, -8, ZP_TMP);
        for (int i = 0; i < n; i++) {
            e_ldy_imm(c, (uint8_t)i);
            e_lda_ind_y(c, ZP_TMP);
            e_sta_ind_y(c, ZP_PTR);
        }
        v6502_vsp_add(c, -4);
        e_rts(c);
    }
}

// ---- 局所変数（FP + オフセット）----
static void emit_vm6502_local_helpers(t6502_ctx_t *c) {
    // A = 8 ビットのオフセット -> ZP_PTR = FP + A
    sym_define(c, "__sgcc_vm_fp_add_a", c->img.len);
    e_clc(c);
    e_adc_zp(c, ZP_FP);
    e_sta_zp(c, ZP_PTR);
    e_lda_zp(c, (uint8_t)(ZP_FP + 1));
    v6502_e_adc_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    e_rts(c);

    sym_define(c, "__sgcc_vm_laddr8", c->img.len);
    e_clc(c);
    e_adc_zp(c, ZP_FP);
    e_sta_zp(c, ZP_RES);
    e_lda_zp(c, (uint8_t)(ZP_FP + 1));
    v6502_e_adc_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_zp(c, ZP_RES);
    v6502_ldx_zp(c, (uint8_t)(ZP_RES + 1));
    emit_jmp(c, "__sgcc_vm_push_ax_z");

    sym_define(c, "__sgcc_vm_laddr16", c->img.len);
    e_clc(c);
    e_adc_zp(c, ZP_FP);
    e_sta_zp(c, ZP_RES);
    v6502_txa(c);
    e_adc_zp(c, (uint8_t)(ZP_FP + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_zp(c, ZP_RES);
    v6502_ldx_zp(c, (uint8_t)(ZP_RES + 1));
    emit_jmp(c, "__sgcc_vm_push_ax_z");

    sym_define(c, "__sgcc_vm_lload8u", c->img.len);
    emit_jsr(c, "__sgcc_vm_fp_add_a");
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    emit_jmp(c, "__sgcc_vm_push_a_z");

    sym_define(c, "__sgcc_vm_lload8s", c->img.len);
    emit_jsr(c, "__sgcc_vm_fp_add_a");
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    emit_jmp(c, "__sgcc_vm_push_a_s");

    sym_define(c, "__sgcc_vm_lload16u", c->img.len);
    emit_jsr(c, "__sgcc_vm_fp_add_a");
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_iny(c);
    e_lda_ind_y(c, ZP_PTR);
    b8(&c->img, 0xAA); // TAX: A(上位) -> X
    e_lda_zp(c, ZP_RES);
    emit_jmp(c, "__sgcc_vm_push_ax_z");

    sym_define(c, "__sgcc_vm_lload16s", c->img.len);
    emit_jsr(c, "__sgcc_vm_fp_add_a");
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_RES);
    e_iny(c);
    e_lda_ind_y(c, ZP_PTR);
    b8(&c->img, 0xAA); // TAX
    e_lda_zp(c, ZP_RES);
    emit_jmp(c, "__sgcc_vm_push_ax_s");

    sym_define(c, "__sgcc_vm_lload32", c->img.len);
    emit_jsr(c, "__sgcc_vm_fp_add_a");
    v6502_copy_ptr_to_zp(c, ZP_PTR, ZP_RES, 4);
    emit_jmp(c, "__sgcc_vm_push_res4");

    static const struct { const char *name; const char *h; int n; } LS[] = {
        {"__sgcc_vm_lstore8", "__sgcc_vm_fp_add_a", 1},
        {"__sgcc_vm_lstore16", "__sgcc_vm_fp_add_a", 2},
        {"__sgcc_vm_lstore32", "__sgcc_vm_fp_add_a", 4}
    };
    for (unsigned k = 0; k < sizeof LS / sizeof LS[0]; k++) {
        sym_define(c, LS[k].name, c->img.len);
        emit_jsr(c, LS[k].h);
        emit_jsr(c, "__sgcc_vm_top_to_tmp");
        for (int i = 0; i < LS[k].n; i++) {
            e_ldy_imm(c, (uint8_t)i);
            e_lda_ind_y(c, ZP_TMP);
            e_sta_ind_y(c, ZP_PTR);
        }
        e_rts(c);
    }
}

// ---- 連続する命令のまとめ（保存して捨てるだけの列）----
static void emit_vm6502_fused_helpers(t6502_ctx_t *c) {
    static const char *const lnames[] = {
        "__sgcc_vm_lstore8", "__sgcc_vm_lstore16", "__sgcc_vm_lstore32"
    };
    static const char *const lfused[] = {
        "__sgcc_vm_lstore8_drop", "__sgcc_vm_lstore16_drop", "__sgcc_vm_lstore32_drop"
    };
    for (int i = 0; i < 3; i++) {
        sym_define(c, lfused[i], c->img.len);
        emit_jsr(c, lnames[i]);
        emit_jsr(c, "__sgcc_vm_drop");
        e_rts(c);
    }
    static const char *const snames[] = {
        "__sgcc_vm_store8", "__sgcc_vm_store16", "__sgcc_vm_store32"
    };
    static const char *const sfused[] = {
        "__sgcc_vm_store8_drop", "__sgcc_vm_store16_drop", "__sgcc_vm_store32_drop"
    };
    for (int i = 0; i < 3; i++) {
        sym_define(c, sfused[i], c->img.len);
        emit_jsr(c, snames[i]);
        v6502_vsp_add(c, -4);
        e_rts(c);
    }
}

// ---- 二項演算 ----
static void emit_vm6502_bin_helpers(t6502_ctx_t *c) {
    sym_define(c, "__sgcc_vm_add32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    e_clc(c);
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_OP + i));
        e_adc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, "__sgcc_vm_bin_done");

    sym_define(c, "__sgcc_vm_sub32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    e_sec(c);
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_OP + i));
        e_sbc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, "__sgcc_vm_bin_done");

    static const struct { const char *name; uint8_t op; } LOG[] = {
        {"__sgcc_vm_and32", 0x25}, {"__sgcc_vm_or32", 0x05},
        {"__sgcc_vm_xor32", 0x45}
    };
    for (unsigned k = 0; k < sizeof LOG / sizeof LOG[0]; k++) {
        sym_define(c, LOG[k].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        for (int i = 0; i < 4; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            b8(&c->img, LOG[k].op);
            emit_zp_operand(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        emit_jmp(c, "__sgcc_vm_bin_done");
    }

    sym_define(c, "__sgcc_vm_mul32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    c->need_mul32 = true;
    emit_jsr(c, "__t6502_mul32");
    emit_jmp(c, "__sgcc_vm_bin_done");

    static const struct { const char *name; int is_signed; int is_mod; } DV[] = {
        {"__sgcc_vm_div32u", 0, 0}, {"__sgcc_vm_div32s", 1, 0},
        {"__sgcc_vm_mod32u", 0, 1}, {"__sgcc_vm_mod32s", 1, 1}
    };
    for (unsigned k = 0; k < sizeof DV / sizeof DV[0]; k++) {
        sym_define(c, DV[k].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        c->need_div32 = true;
        emit_jsr(c, DV[k].is_signed ? "__t6502_sdiv32" : "__t6502_udiv32");
        if (DV[k].is_mod) {
            for (int i = 0; i < 4; i++) {
                e_lda_zp(c, (uint8_t)(ZP_TMP + i));
                e_sta_zp(c, (uint8_t)(ZP_RES + i));
            }
        }
        emit_jmp(c, "__sgcc_vm_bin_done");
    }

    sym_define(c, "__sgcc_vm_shift_prep", c->img.len);
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    b8(&c->img, 0x29); b8(&c->img, 0x1F); // AND #31
    e_sta_zp(c, ZP_OP);
    v6502_ptr_from_vsp(c, -8, ZP_TMP);
    v6502_copy_ptr_to_zp(c, ZP_TMP, ZP_RES, 4);
    v6502_vsp_add(c, -4);
    e_rts(c);

    static const struct { const char *name; const char *call; int need; } SH[] = {
        {"__sgcc_vm_shl32", "__t6502_shl32", 0},
        {"__sgcc_vm_shr32u", "__t6502_lsr32", 1},
        {"__sgcc_vm_sar32s", "__t6502_asr32", 2}
    };
    for (unsigned s = 0; s < sizeof SH / sizeof SH[0]; s++) {
        sym_define(c, SH[s].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_shift_prep");
        if (SH[s].need == 0) c->need_shl32 = true;
        else if (SH[s].need == 1) c->need_shr32 = true;
        else c->need_sar32 = true;
        emit_jsr(c, SH[s].call);
        emit_jmp(c, "__sgcc_vm_bin_done");
    }
}

// ---- 単項演算・比較・分岐テスト ----
static void emit_vm6502_unary_cmp(t6502_ctx_t *c) {
    sym_define(c, "__sgcc_vm_neg32", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_sec(c);
    for (int i = 0; i < 4; i++) {
        e_lda_imm(c, 0);
        e_sbc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, "__sgcc_vm_res_to_top");

    sym_define(c, "__sgcc_vm_not32", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_RES + i));
        b8(&c->img, 0x49); b8(&c->img, 0xFF); // EOR #$FF
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, "__sgcc_vm_res_to_top");

    sym_define(c, "__sgcc_vm_zext8", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    sym_define(c, "__sgcc_vm_zext16", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    char lpos[48];
    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_sext8", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    e_lda_zp(c, ZP_RES);
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    define_label(c, lpos);
    emit_jmp(c, "__sgcc_vm_res_to_top");

    new_label_name(c, lpos);
    sym_define(c, "__sgcc_vm_sext16", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    e_lda_zp(c, (uint8_t)(ZP_RES + 1));
    emit_br8(c, OP_BPL, lpos, 0);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    define_label(c, lpos);
    emit_jmp(c, "__sgcc_vm_res_to_top");

    char lzero[48], lstore[48];
    new_label_name(c, lzero);
    new_label_name(c, lstore);
    sym_define(c, "__sgcc_vm_bool", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_zp(c, ZP_RES);
    e_ora_zp(c, (uint8_t)(ZP_RES + 1));
    e_ora_zp(c, (uint8_t)(ZP_RES + 2));
    e_ora_zp(c, (uint8_t)(ZP_RES + 3));
    emit_br8(c, OP_BEQ, lzero, 0);
    e_lda_imm(c, 1);
    emit_br8(c, OP_BNE, lstore, 0);
    define_label(c, lzero);
    e_lda_imm(c, 0);
    define_label(c, lstore);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    char lone[48];
    new_label_name(c, lone);
    new_label_name(c, lstore);
    sym_define(c, "__sgcc_vm_lnot", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    e_lda_zp(c, ZP_RES);
    e_ora_zp(c, (uint8_t)(ZP_RES + 1));
    e_ora_zp(c, (uint8_t)(ZP_RES + 2));
    e_ora_zp(c, (uint8_t)(ZP_RES + 3));
    emit_br8(c, OP_BEQ, lone, 0);
    e_lda_imm(c, 0);
    emit_br8(c, OP_BEQ, lstore, 0); // 必ず飛ぶ
    define_label(c, lone);
    e_lda_imm(c, 1);
    define_label(c, lstore);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 2));
    e_sta_zp(c, (uint8_t)(ZP_RES + 3));
    emit_jmp(c, "__sgcc_vm_res_to_top");

    static const struct {
        const char *name; sgcc_node_kind_t kind; bool is_u;
    } CMP[] = {
        {"__sgcc_vm_eq32", ND_EQ, true},
        {"__sgcc_vm_ne32", ND_NE, true},
        {"__sgcc_vm_lt32s", ND_LT, false},
        {"__sgcc_vm_lt32u", ND_LT, true},
        {"__sgcc_vm_le32s", ND_LE, false},
        {"__sgcc_vm_le32u", ND_LE, true}
    };
    for (unsigned k = 0; k < sizeof CMP / sizeof CMP[0]; k++) {
        sym_define(c, CMP[k].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        emit_compare_result(c, CMP[k].kind, 4, CMP[k].is_u);
        e_lda_imm(c, 0);
        e_sta_zp(c, (uint8_t)(ZP_RES + 2));
        e_sta_zp(c, (uint8_t)(ZP_RES + 3));
        emit_jmp(c, "__sgcc_vm_bin_done");
    }

    sym_define(c, "__sgcc_vm_pop_test", c->img.len);
    emit_jsr(c, "__sgcc_vm_top_to_res");
    v6502_vsp_add(c, -4);
    e_lda_zp(c, ZP_RES);
    e_ora_zp(c, (uint8_t)(ZP_RES + 1));
    e_ora_zp(c, (uint8_t)(ZP_RES + 2));
    e_ora_zp(c, (uint8_t)(ZP_RES + 3));
    e_rts(c);
}

// ---- putchar・VASTART・MEMCOPY ----
static void emit_vm6502_misc_helpers(t6502_ctx_t *c) {
    sym_define(c, "__sgcc_vm_stackaddr", c->img.len);
    e_clc(c);
    e_adc_zp(c, ZP_SP);
    e_sta_zp(c, ZP_RES);
    v6502_txa(c);
    e_adc_zp(c, (uint8_t)(ZP_SP + 1));
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    e_lda_zp(c, ZP_RES);
    v6502_ldx_zp(c, (uint8_t)(ZP_RES + 1));
    emit_jmp(c, "__sgcc_vm_push_ax_z");

    sym_define(c, "__sgcc_vm_putchar", c->img.len);
    c->need_putchar = true;
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_SC);
    emit_sp_sub(c, 2);
    e_ldy_imm(c, 0);
    e_lda_zp(c, ZP_SC);
    e_sta_ind_y(c, ZP_SP);
    e_iny(c);
    e_lda_imm(c, 0);
    e_sta_ind_y(c, ZP_SP);
    v6502_vsp_add(c, -4);
    emit_jsr(c, "putchar");
    emit_sp_add(c, 2);
    e_lda_zp(c, ZP_RES);
    v6502_ldx_zp(c, (uint8_t)(ZP_RES + 1));
    emit_jmp(c, "__sgcc_vm_push_ax_z");

    sym_define(c, "__sgcc_vm_memcopy", c->img.len);
    e_sta_zp(c, ZP_OP);
    v6502_stx_zp(c, (uint8_t)(ZP_OP + 1));
    v6502_ptr_from_vsp(c, -8, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_RES);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_RES + 1));
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, (uint8_t)(ZP_PTR + 1));
    v6502_vsp_add(c, -4);
    c->need_memcpy = true;
    emit_jsr(c, "__t6502_memcpy");
    v6502_ptr_from_vsp(c, -4, ZP_TMP);
    e_ldy_imm(c, 0);
    e_lda_zp(c, ZP_PTR);
    e_sta_ind_y(c, ZP_TMP);
    e_iny(c);
    e_lda_zp(c, (uint8_t)(ZP_PTR + 1));
    e_sta_ind_y(c, ZP_TMP);
    e_iny(c);
    e_lda_imm(c, 0);
    e_sta_ind_y(c, ZP_TMP);
    e_iny(c);
    e_sta_ind_y(c, ZP_TMP);
    e_rts(c);
}

// ---- 通常の C 呼び出し → ネイティブ展開済み VM 関数の入口 ----
// 入力: A/X = 説明代置きの番地（[0..1]=本体番地, [2]=引数の数, [3..]=各引数の大きさ）
static void emit_vm6502_enter(t6502_ctx_t *c) {
    char l_noargs[48], l_sum[48], l_copy[48], l_not4[48], l_not2[48], l_push[48];
    new_label_name(c, l_noargs);
    new_label_name(c, l_sum);
    new_label_name(c, l_copy);
    new_label_name(c, l_not4);
    new_label_name(c, l_not2);
    new_label_name(c, l_push);

    sym_define(c, "__sgcc_vm_enter", c->img.len);
    e_sta_zp(c, ZP_PTR);
    v6502_stx_zp(c, (uint8_t)(ZP_PTR + 1));
    // VSP = __sgcc_vm_stack
    b8(&c->img, 0xA9); emit_imm_lo(c, "__sgcc_vm_stack", 0);
    e_sta_zp(c, ZP_VSP);
    b8(&c->img, 0xA9); emit_imm_hi(c, "__sgcc_vm_stack", 0);
    e_sta_zp(c, (uint8_t)(ZP_VSP + 1));
    // nparams = desc[2]
    e_ldy_imm(c, 2);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_SC);
    v6502_jcc(c, OP_BEQ, l_noargs);
    // 引数の大きさの合計（ZP_SC+1）
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_SC + 1));
    v6502_ldx_zp(c, ZP_SC);
    e_ldy_imm(c, 3);
    define_label(c, l_sum);
    e_lda_ind_y(c, ZP_PTR);
    e_clc(c);
    e_adc_zp(c, (uint8_t)(ZP_SC + 1));
    e_sta_zp(c, (uint8_t)(ZP_SC + 1));
    e_iny(c);
    e_dex(c);
    v6502_jcc(c, OP_BNE, l_sum);
    // 次の引数の位置 Y を覚えて、最後の引数から前に向かって積む
    v6502_sty_zp(c, (uint8_t)(ZP_SC + 2));
    v6502_ldx_zp(c, ZP_SC);
    define_label(c, l_copy);
    v6502_ldy_zp(c, (uint8_t)(ZP_SC + 2));
    b8(&c->img, 0x88); // DEY
    v6502_sty_zp(c, (uint8_t)(ZP_SC + 2));
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_TMP2); // 大きさ
    // offset = total - size
    e_lda_zp(c, (uint8_t)(ZP_SC + 1));
    e_sec(c);
    e_sbc_zp(c, ZP_TMP2);
    e_sta_zp(c, (uint8_t)(ZP_SC + 1));
    // src = ZP_SP + offset
    e_clc(c);
    e_adc_zp(c, ZP_SP);
    e_sta_zp(c, ZP_TMP);
    e_lda_zp(c, (uint8_t)(ZP_SP + 1));
    v6502_e_adc_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_TMP + 1));
    // ZP_RES = 0 の 4 バイト
    e_lda_imm(c, 0);
    for (int i = 0; i < 4; i++) e_sta_zp(c, (uint8_t)(ZP_RES + i));
    e_lda_zp(c, ZP_TMP2);
    v6502_e_cmp_imm(c, 4);
    v6502_jcc(c, OP_BNE, l_not4);
    for (int i = 0; i < 4; i++) {
        e_ldy_imm(c, (uint8_t)i);
        e_lda_ind_y(c, ZP_TMP);
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, l_push);
    define_label(c, l_not4);
    e_lda_zp(c, ZP_TMP2);
    v6502_e_cmp_imm(c, 2);
    v6502_jcc(c, OP_BNE, l_not2);
    for (int i = 0; i < 2; i++) {
        e_ldy_imm(c, (uint8_t)i);
        e_lda_ind_y(c, ZP_TMP);
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jmp(c, l_push);
    define_label(c, l_not2);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_RES);
    define_label(c, l_push);
    v6502_ptr_from_vsp(c, 0, ZP_TMP);
    v6502_copy_zp_to_ptr(c, ZP_RES, ZP_TMP, 4);
    v6502_vsp_add(c, 4);
    e_dex(c);
    v6502_jcc(c, OP_BNE, l_copy);
    define_label(c, l_noargs);
    // 本体から戻る先をハードウェアスタックへ（RTS が +1 するのでラベル - 1 を積む）
    b8(&c->img, 0xA9); emit_imm_hi(c, "__sgcc_vm_enter_ret", -1);
    e_pha(c);
    b8(&c->img, 0xA9); emit_imm_lo(c, "__sgcc_vm_enter_ret", -1);
    e_pha(c);
    // 本体番地を jmpvec に写して間接ジャンプ
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_abs_sym(c, "__sgcc_vm_jmpvec", 0);
    e_iny(c);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_abs_sym(c, "__sgcc_vm_jmpvec", 1);
    v6502_e_jmp_ind_abs(c, "__sgcc_vm_jmpvec", 0);
    define_label(c, "__sgcc_vm_enter_ret");
    emit_jsr(c, "__sgcc_vm_top_to_res");
    emit_jsr(c, "__sgcc_vm_drop");
    e_rts(c);
}

static void emit_vm_runtime_helpers(t6502_ctx_t *c) {
    emit_vm6502_stack_helpers(c);
    emit_vm6502_mem_helpers(c);
    emit_vm6502_local_helpers(c);
    emit_vm6502_fused_helpers(c);
    emit_vm6502_bin_helpers(c);
    emit_vm6502_unary_cmp(c);
    emit_vm6502_misc_helpers(c);
    emit_vm6502_enter(c);
}

// ---- バイトコード → ネイティブ 6502 ----
static int t6502_vm_op_len(uint8_t op) {
    switch (op) {
    case VM_OP_IMM8U: case VM_OP_IMM8S:
    case VM_OP_LADDR8:
    case VM_OP_LLOAD8U: case VM_OP_LLOAD8S:
    case VM_OP_LLOAD16U: case VM_OP_LLOAD16S: case VM_OP_LLOAD32:
    case VM_OP_LSTORE8: case VM_OP_LSTORE16: case VM_OP_LSTORE32:
        return 2;
    case VM_OP_IMM16U: case VM_OP_IMM16S:
    case VM_OP_LADDR16:
    case VM_OP_GADDR:
    case VM_OP_JMP: case VM_OP_JZ: case VM_OP_JNZ:
    case VM_OP_CALL: case VM_OP_MEMCOPY:
        return 3;
    case VM_OP_IMM32:
        return 5;
    case VM_OP_PUSH0: case VM_OP_PUSH1:
    case VM_OP_DUP: case VM_OP_DROP:
    case VM_OP_LOAD8U: case VM_OP_LOAD8S: case VM_OP_LOAD16U:
    case VM_OP_LOAD16S: case VM_OP_LOAD32:
    case VM_OP_STORE8: case VM_OP_STORE16: case VM_OP_STORE32:
    case VM_OP_ADD32: case VM_OP_SUB32: case VM_OP_MUL32:
    case VM_OP_DIV32S: case VM_OP_DIV32U:
    case VM_OP_MOD32S: case VM_OP_MOD32U:
    case VM_OP_AND32: case VM_OP_OR32: case VM_OP_XOR32:
    case VM_OP_SHL32: case VM_OP_SHR32U: case VM_OP_SAR32S:
    case VM_OP_NEG32: case VM_OP_NOT32:
    case VM_OP_EQ32: case VM_OP_NE32:
    case VM_OP_LT32S: case VM_OP_LT32U:
    case VM_OP_LE32S: case VM_OP_LE32U:
    case VM_OP_ZEXT8: case VM_OP_SEXT8:
    case VM_OP_ZEXT16: case VM_OP_SEXT16:
    case VM_OP_BOOL: case VM_OP_LNOT:
    case VM_OP_PUTCHAR: case VM_OP_VASTART: case VM_OP_RET:
        return 1;
    default:
        return 0;
    }
}

static void v6502_vm_label(int fi, int off, char *buf, size_t n) {
    snprintf(buf, n, ".__t6502vmL%d_%d", fi, off);
}

static const sgcc_vm_fixup_t *v6502_vm_find_fixup(const sgcc_vm_t *vm, uint32_t goff) {
    for (int i = 0; i < vm->nfixups; i++)
        if (vm->fixups[i].off == goff) return &vm->fixups[i];
    return NULL;
}

static void emit_vm_native_function(t6502_ctx_t *c, sgcc_obj_t *fn,
                                    const sgcc_vm_desc_t *desc, int fi) {
    if (c->diag->has_error) return;
    c->cur_fn = fn;
    c->cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;
    char body_sym[300];
    snprintf(body_sym, sizeof body_sym, "__sgcc_vmfn_%s", fn->name);

    // 説明代置き: [0..1]=本体番地, [2]=引数数, [3..]=各引数の大きさ
    sym_define(c, desc->sym, c->img.len);
    uint32_t desc_old = c->img.len;
    (void)desc_old;
    emit_abs16(c, body_sym, 0);
    b8(&c->img, (uint8_t)desc->nparams);
    for (int k = 0; k < desc->nparams && k < 16; k++)
        b8(&c->img, desc->param_sizes[k]);

    // 通常の C 呼び出しの入口: A/X に説明代置きの番地を入れて共通入口へ
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, fn->sym_addr);
    b8(&c->img, 0xA9); emit_imm_lo(c, desc->sym, 0);
    b8(&c->img, 0xA2); emit_imm_hi(c, desc->sym, 0);
    emit_jmp(c, "__sgcc_vm_enter");

    // 本体
    sym_define(c, body_sym, c->img.len);
    e_lda_zp(c, ZP_FP);
    e_pha(c);
    e_lda_zp(c, (uint8_t)(ZP_FP + 1));
    e_pha(c);
    b8(&c->img, 0xA9); emit_imm_lo(c, "__sgcc_vm_bss", (int32_t)desc->frame_off);
    e_sta_zp(c, ZP_FP);
    b8(&c->img, 0xA9); emit_imm_hi(c, "__sgcc_vm_bss", (int32_t)desc->frame_off);
    e_sta_zp(c, (uint8_t)(ZP_FP + 1));

    const uint8_t *code = c->vm->code;
    uint32_t base = desc->code_off;
    uint32_t size = desc->code_size;
    uint8_t *is_target = (uint8_t *)calloc(size + 2u, 1);
    if (!is_target) {
        t6502_err(c->diag, 0, "6502: out of memory for VM expansion");
        return;
    }
    uint32_t pos = 0;
    while (pos < size) {
        uint8_t op = code[base + pos];
        int len = t6502_vm_op_len(op);
        if (len <= 0 || pos + (uint32_t)len > size) {
            t6502_err(c->diag, 0, "6502: malformed VM bytecode in '%s'", fn->name);
            free(is_target);
            return;
        }
        if (op == VM_OP_JMP || op == VM_OP_JZ || op == VM_OP_JNZ) {
            int rel = (int)(int16_t)((uint16_t)code[base + pos + 1] |
                                     ((uint16_t)code[base + pos + 2] << 8));
            int tgt = (int)pos + 3 + rel;
            if (tgt < 0 || tgt > (int)size) {
                t6502_err(c->diag, 0, "6502: VM branch target out of range in '%s'", fn->name);
                free(is_target);
                return;
            }
            is_target[tgt] = 1;
        }
        pos += (uint32_t)len;
    }
    if (pos != size) {
        t6502_err(c->diag, 0, "6502: malformed VM bytecode end in '%s'", fn->name);
        free(is_target);
        return;
    }
    if (is_target[0]) {
        char lb[64];
        v6502_vm_label(fi, 0, lb, sizeof lb);
        define_label(c, lb);
    }
    uint64_t fixed_arg_total = 0;
    for (int k = 0; k < desc->nparams; k++) fixed_arg_total += desc->param_sizes[k];

    pos = 0;
    while (pos < size && !c->diag->has_error) {
        if (pos != 0 && is_target[pos]) {
            char lb[64];
            v6502_vm_label(fi, (int)pos, lb, sizeof lb);
            define_label(c, lb);
        }
        uint8_t op = code[base + pos];
        int len = t6502_vm_op_len(op);
        uint32_t next_pos = pos + (uint32_t)len;
        uint8_t next_op = next_pos < size ? code[base + next_pos] : 0xFFu;
        uint32_t goff = base + pos + 1u;
        uint16_t imm16 = (uint16_t)((uint16_t)code[base + pos + 1] |
                                    ((uint16_t)code[base + pos + 2] << 8));
        switch (op) {
        case VM_OP_PUSH0: emit_jsr(c, "__sgcc_vm_push0"); break;
        case VM_OP_PUSH1: emit_jsr(c, "__sgcc_vm_push1"); break;
        case VM_OP_IMM8U:
            e_lda_imm(c, code[base + pos + 1]);
            emit_jsr(c, "__sgcc_vm_push_a_z");
            break;
        case VM_OP_IMM8S:
            e_lda_imm(c, code[base + pos + 1]);
            emit_jsr(c, "__sgcc_vm_push_a_s");
            break;
        case VM_OP_IMM16U:
            e_lda_imm(c, (uint8_t)(imm16 & 0xFFu));
            e_ldx_imm(c, (uint8_t)(imm16 >> 8));
            emit_jsr(c, "__sgcc_vm_push_ax_z");
            break;
        case VM_OP_IMM16S:
            e_lda_imm(c, (uint8_t)(imm16 & 0xFFu));
            e_ldx_imm(c, (uint8_t)(imm16 >> 8));
            emit_jsr(c, "__sgcc_vm_push_ax_s");
            break;
        case VM_OP_IMM32: {
            uint8_t b0 = code[base + pos + 1], b1 = code[base + pos + 2];
            uint8_t b2 = code[base + pos + 3], b3 = code[base + pos + 4];
            e_lda_imm(c, b0); e_sta_zp(c, ZP_RES);
            e_lda_imm(c, b1); e_sta_zp(c, (uint8_t)(ZP_RES + 1));
            e_lda_imm(c, b2); e_sta_zp(c, (uint8_t)(ZP_RES + 2));
            e_lda_imm(c, b3); e_sta_zp(c, (uint8_t)(ZP_RES + 3));
            emit_jsr(c, "__sgcc_vm_push_res4");
            break;
        }
        case VM_OP_DUP: emit_jsr(c, "__sgcc_vm_dup"); break;
        case VM_OP_DROP: emit_jsr(c, "__sgcc_vm_drop"); break;
        case VM_OP_LOAD8U: emit_jsr(c, "__sgcc_vm_load8u"); break;
        case VM_OP_LOAD8S: emit_jsr(c, "__sgcc_vm_load8s"); break;
        case VM_OP_LOAD16U: emit_jsr(c, "__sgcc_vm_load16u"); break;
        case VM_OP_LOAD16S: emit_jsr(c, "__sgcc_vm_load16s"); break;
        case VM_OP_LOAD32: emit_jsr(c, "__sgcc_vm_load32"); break;
        case VM_OP_STORE8:
        case VM_OP_STORE16:
        case VM_OP_STORE32: {
            static const char *const sn[] = {
                "__sgcc_vm_store8", "__sgcc_vm_store16", "__sgcc_vm_store32"
            };
            static const char *const sd[] = {
                "__sgcc_vm_store8_drop", "__sgcc_vm_store16_drop", "__sgcc_vm_store32_drop"
            };
            int idx = (int)(op - VM_OP_STORE8);
            if (next_op == VM_OP_DROP && !is_target[next_pos]) {
                emit_jsr(c, sd[idx]);
                next_pos++;
            } else {
                emit_jsr(c, sn[idx]);
            }
            break;
        }
        case VM_OP_LADDR8:
            e_lda_imm(c, code[base + pos + 1]);
            emit_jsr(c, "__sgcc_vm_laddr8");
            break;
        case VM_OP_LADDR16:
            e_lda_imm(c, (uint8_t)(imm16 & 0xFFu));
            e_ldx_imm(c, (uint8_t)(imm16 >> 8));
            emit_jsr(c, "__sgcc_vm_laddr16");
            break;
        case VM_OP_LLOAD8U: case VM_OP_LLOAD8S: case VM_OP_LLOAD16U:
        case VM_OP_LLOAD16S: case VM_OP_LLOAD32:
        case VM_OP_LSTORE8: case VM_OP_LSTORE16: case VM_OP_LSTORE32: {
            static const char *const names[] = {
                "__sgcc_vm_lload8u", "__sgcc_vm_lload8s",
                "__sgcc_vm_lload16u", "__sgcc_vm_lload16s",
                "__sgcc_vm_lload32", "__sgcc_vm_lstore8",
                "__sgcc_vm_lstore16", "__sgcc_vm_lstore32"
            };
            static const char *const ldrop[] = {
                "__sgcc_vm_lstore8_drop", "__sgcc_vm_lstore16_drop",
                "__sgcc_vm_lstore32_drop"
            };
            e_lda_imm(c, code[base + pos + 1]);
            if (op >= VM_OP_LSTORE8 && next_op == VM_OP_DROP && !is_target[next_pos]) {
                emit_jsr(c, ldrop[op - VM_OP_LSTORE8]);
                next_pos++;
            } else {
                emit_jsr(c, names[op - VM_OP_LLOAD8U]);
            }
            break;
        }
        case VM_OP_GADDR: {
            const sgcc_vm_fixup_t *fx = v6502_vm_find_fixup(c->vm, goff);
            if (!fx) {
                t6502_err(c->diag, 0, "6502: missing VM symbol fixup in '%s'", fn->name);
                break;
            }
            b8(&c->img, 0xA9); emit_imm_lo(c, fx->sym, fx->addend);
            b8(&c->img, 0xA2); emit_imm_hi(c, fx->sym, fx->addend);
            emit_jsr(c, "__sgcc_vm_push_ax_z");
            break;
        }
        case VM_OP_ADD32: emit_jsr(c, "__sgcc_vm_add32"); break;
        case VM_OP_SUB32: emit_jsr(c, "__sgcc_vm_sub32"); break;
        case VM_OP_MUL32: emit_jsr(c, "__sgcc_vm_mul32"); break;
        case VM_OP_DIV32S: emit_jsr(c, "__sgcc_vm_div32s"); break;
        case VM_OP_DIV32U: emit_jsr(c, "__sgcc_vm_div32u"); break;
        case VM_OP_MOD32S: emit_jsr(c, "__sgcc_vm_mod32s"); break;
        case VM_OP_MOD32U: emit_jsr(c, "__sgcc_vm_mod32u"); break;
        case VM_OP_AND32: emit_jsr(c, "__sgcc_vm_and32"); break;
        case VM_OP_OR32: emit_jsr(c, "__sgcc_vm_or32"); break;
        case VM_OP_XOR32: emit_jsr(c, "__sgcc_vm_xor32"); break;
        case VM_OP_SHL32: emit_jsr(c, "__sgcc_vm_shl32"); break;
        case VM_OP_SHR32U: emit_jsr(c, "__sgcc_vm_shr32u"); break;
        case VM_OP_SAR32S: emit_jsr(c, "__sgcc_vm_sar32s"); break;
        case VM_OP_NEG32: emit_jsr(c, "__sgcc_vm_neg32"); break;
        case VM_OP_NOT32: emit_jsr(c, "__sgcc_vm_not32"); break;
        case VM_OP_EQ32: emit_jsr(c, "__sgcc_vm_eq32"); break;
        case VM_OP_NE32: emit_jsr(c, "__sgcc_vm_ne32"); break;
        case VM_OP_LT32S: emit_jsr(c, "__sgcc_vm_lt32s"); break;
        case VM_OP_LT32U: emit_jsr(c, "__sgcc_vm_lt32u"); break;
        case VM_OP_LE32S: emit_jsr(c, "__sgcc_vm_le32s"); break;
        case VM_OP_LE32U: emit_jsr(c, "__sgcc_vm_le32u"); break;
        case VM_OP_ZEXT8: emit_jsr(c, "__sgcc_vm_zext8"); break;
        case VM_OP_SEXT8: emit_jsr(c, "__sgcc_vm_sext8"); break;
        case VM_OP_ZEXT16:
            if (!is_target[pos] &&
                (next_op == VM_OP_DROP || next_op == VM_OP_LSTORE8 ||
                 next_op == VM_OP_LSTORE16 || next_op == VM_OP_STORE8 ||
                 next_op == VM_OP_STORE16)) {
                break; // 上位 16 ビットを捨てる／書かない後続では不要
            }
            emit_jsr(c, "__sgcc_vm_zext16");
            break;
        case VM_OP_SEXT16:
            if (!is_target[pos] &&
                (next_op == VM_OP_JZ || next_op == VM_OP_JNZ ||
                 next_op == VM_OP_DROP || next_op == VM_OP_ZEXT16 ||
                 next_op == VM_OP_LSTORE8 || next_op == VM_OP_LSTORE16 ||
                 next_op == VM_OP_STORE8 || next_op == VM_OP_STORE16)) {
                break; // 0 判定・破棄・下位 16 ビットだけの保存では符号拡張は不要
            }
            emit_jsr(c, "__sgcc_vm_sext16");
            break;
        case VM_OP_BOOL: emit_jsr(c, "__sgcc_vm_bool"); break;
        case VM_OP_LNOT: emit_jsr(c, "__sgcc_vm_lnot"); break;
        case VM_OP_JMP: {
            int rel = (int)(int16_t)imm16;
            int tgt = (int)pos + 3 + rel;
            char lb[64];
            v6502_vm_label(fi, tgt, lb, sizeof lb);
            emit_jmp(c, lb);
            break;
        }
        case VM_OP_JZ:
        case VM_OP_JNZ: {
            int rel = (int)(int16_t)imm16;
            int tgt = (int)pos + 3 + rel;
            char lb[64];
            v6502_vm_label(fi, tgt, lb, sizeof lb);
            emit_jsr(c, "__sgcc_vm_pop_test");
            emit_jcc_far(c, op == VM_OP_JZ ? OP_BEQ : OP_BNE, lb);
            break;
        }
        case VM_OP_CALL: {
            const sgcc_vm_fixup_t *fx = v6502_vm_find_fixup(c->vm, goff);
            if (!fx || strncmp(fx->sym, "__sgcc_vmd_", 11) != 0) {
                t6502_err(c->diag, 0, "6502: missing VM call fixup in '%s'", fn->name);
                break;
            }
            char tgt[320];
            snprintf(tgt, sizeof tgt, "__sgcc_vmfn_%s", fx->sym + 11);
            emit_jsr(c, tgt);
            break;
        }
        case VM_OP_PUTCHAR:
            emit_jsr(c, "__sgcc_vm_putchar");
            break;
        case VM_OP_VASTART:
            e_lda_imm(c, (uint8_t)(fixed_arg_total & 0xFFu));
            e_ldx_imm(c, (uint8_t)((fixed_arg_total >> 8) & 0xFFu));
            emit_jsr(c, "__sgcc_vm_stackaddr");
            break;
        case VM_OP_RET: {
            char epi[64];
            snprintf(epi, sizeof epi, ".__t6502vmEpi%d", fi);
            emit_jmp(c, epi);
            break;
        }
        case VM_OP_MEMCOPY:
            e_lda_imm(c, (uint8_t)(imm16 & 0xFFu));
            e_ldx_imm(c, (uint8_t)(imm16 >> 8));
            emit_jsr(c, "__sgcc_vm_memcopy");
            break;
        default:
            t6502_err(c->diag, 0, "6502: unknown VM opcode %u in '%s'",
                      (unsigned)op, fn->name);
            break;
        }
        pos = next_pos;
    }
    if (c->diag->has_error) { free(is_target); return; }
    if (is_target[size]) {
        char lb[64];
        v6502_vm_label(fi, (int)size, lb, sizeof lb);
        define_label(c, lb);
    }
    free(is_target);
    char epi[64];
    snprintf(epi, sizeof epi, ".__t6502vmEpi%d", fi);
    define_label(c, epi);
    e_pla(c);
    e_sta_zp(c, (uint8_t)(ZP_FP + 1));
    e_pla(c);
    e_sta_zp(c, ZP_FP);
    e_rts(c);
}
