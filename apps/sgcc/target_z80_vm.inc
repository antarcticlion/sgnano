// target_z80_vm.inc — Z80 向けバイトコード IR のネイティブ展開と共有ヘルパー
// 2026-12-16 (MIT License)
// target_z80.c から include される。バイトコード解釈器は置かず、コンパイル時に
// 各命令を Z80 の CALL / JP / 即値処理へ展開する。評価スタックは IX が指す
// 4 バイト値の並び（__sgcc_vm_stack）で、各値はリトルエンディアン。
#include "sgcc_vm_ops.h"

// ---- 小さな Z80 発行の道具（IX は評価スタック先頭の次のスロット）----
static void v_ld_ix_d_a(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x77u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_e(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x73u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x72u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_b(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x70u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_c(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x71u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_l(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x75u); b8(&c->img, (uint8_t)d);
}
static void v_ld_ix_d_h(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x74u); b8(&c->img, (uint8_t)d);
}
static void v_ld_a_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x7Eu); b8(&c->img, (uint8_t)d);
}
static void v_ld_e_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x5Eu); b8(&c->img, (uint8_t)d);
}
static void v_ld_d_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x56u); b8(&c->img, (uint8_t)d);
}
static void v_ld_l_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x6Eu); b8(&c->img, (uint8_t)d);
}
static void v_ld_h_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0x66u); b8(&c->img, (uint8_t)d);
}
static void v_or_ix_d(tz80_ctx_t *c, int d) {
    b8(&c->img, 0xDDu); b8(&c->img, 0xB6u); b8(&c->img, (uint8_t)d);
}
static void v_ld_de_sym(tz80_ctx_t *c, const char *sym, int32_t add) {
    b8(&c->img, 0x11u); emit_abs16(c, sym, add);
}
static void v_ld_hl_sym(tz80_ctx_t *c, const char *sym, int32_t add) {
    b8(&c->img, 0x21u); emit_abs16(c, sym, add);
}
static void v_ld_de_const(tz80_ctx_t *c, uint16_t v) {
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(v & 0xFFu)); b8(&c->img, (uint8_t)(v >> 8));
}
static void v_ld_bc_const(tz80_ctx_t *c, uint16_t v) {
    b8(&c->img, 0x01u); b8(&c->img, (uint8_t)(v & 0xFFu)); b8(&c->img, (uint8_t)(v >> 8));
}
static void v_add_ix_m4(tz80_ctx_t *c) {
    v_ld_de_const(c, (uint16_t)(-4));
    b8(&c->img, 0xDDu); b8(&c->img, 0x19u); // ADD IX,DE
}
static void v_add_ix_p4(tz80_ctx_t *c) {
    v_ld_de_const(c, 4);
    b8(&c->img, 0xDDu); b8(&c->img, 0x19u);
}
static void v_xor_a(tz80_ctx_t *c) { b8(&c->img, 0xAFu); }
static void v_jp_sym(tz80_ctx_t *c, const char *s) { emit_jmp(c, s); }

// ---- 評価スタックの基本操作 ----
static void emit_vm_helpers_push(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_push_de_z", c->img.len);
    v_ld_ix_d_e(c, 0); v_ld_ix_d_d(c, 1);
    v_xor_a(c); v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    v_add_ix_p4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_push_de_s", c->img.len);
    v_ld_ix_d_e(c, 0); v_ld_ix_d_d(c, 1);
    b8(&c->img, 0x7Au); // LD A,D
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); // ADD A,80h
    b8(&c->img, 0x9Fu); // SBC A,A
    v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    v_add_ix_p4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_push_a_z", c->img.len);
    v_ld_ix_d_a(c, 0); v_xor_a(c);
    v_ld_ix_d_a(c, 1); v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    v_add_ix_p4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_push_a_s", c->img.len);
    v_ld_ix_d_a(c, 0);
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); b8(&c->img, 0x9Fu);
    v_ld_ix_d_a(c, 1); v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    v_add_ix_p4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_push0", c->img.len);
    v_xor_a(c); v_jp_sym(c, "__sgcc_vm_push_a_z");

    sym_define(c, "__sgcc_vm_push1", c->img.len);
    e_lda_imm(c, 1); v_jp_sym(c, "__sgcc_vm_push_a_z");

    sym_define(c, "__sgcc_vm_push_hl_z", c->img.len);
    b8(&c->img, 0x54u); // LD D,H
    b8(&c->img, 0x5Du); // LD E,L
    v_jp_sym(c, "__sgcc_vm_push_de_z");

    sym_define(c, "__sgcc_vm_push_bcde32", c->img.len);
    v_ld_ix_d_e(c, 0); v_ld_ix_d_d(c, 1);
    v_ld_ix_d_c(c, 2); v_ld_ix_d_b(c, 3);
    v_add_ix_p4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_drop", c->img.len);
    v_add_ix_m4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_dup", c->img.len);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -4 + i);
        v_ld_ix_d_a(c, i);
    }
    v_add_ix_p4(c); e_rts(c);
}

// ---- メモリの読み書き（スタック先頭の番地を使う）----
static void emit_vm_helpers_mem(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_load8u", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    b8(&c->img, 0x1Au); // LD A,(DE)
    v_ld_ix_d_a(c, -4); v_xor_a(c);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_load8s", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    b8(&c->img, 0x1Au);
    v_ld_ix_d_a(c, -4);
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); b8(&c->img, 0x9Fu);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_load16u", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    b8(&c->img, 0x1Au); v_ld_ix_d_a(c, -4);
    b8(&c->img, 0x13u); // INC DE
    b8(&c->img, 0x1Au); v_ld_ix_d_a(c, -3);
    v_xor_a(c); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_load16s", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    b8(&c->img, 0x1Au); v_ld_ix_d_a(c, -4);
    b8(&c->img, 0x13u);
    b8(&c->img, 0x1Au); v_ld_ix_d_a(c, -3);
    v_ld_a_ix_d(c, -3);
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); b8(&c->img, 0x9Fu);
    v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_load32", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    for (int i = 0; i < 4; i++) {
        b8(&c->img, 0x1Au); v_ld_ix_d_a(c, -4 + i);
        if (i != 3) b8(&c->img, 0x13u); // INC DE
    }
    e_rts(c);

    sym_define(c, "__sgcc_vm_store8", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    v_ld_a_ix_d(c, -8);
    b8(&c->img, 0x12u); // LD (DE),A
    v_add_ix_m4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_store16", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    v_ld_a_ix_d(c, -8);
    b8(&c->img, 0x12u); b8(&c->img, 0x13u);
    v_ld_a_ix_d(c, -7);
    b8(&c->img, 0x12u);
    v_add_ix_m4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_store32", c->img.len);
    v_ld_e_ix_d(c, -4); v_ld_d_ix_d(c, -3);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -8 + i);
        b8(&c->img, 0x12u); // LD (DE),A
        if (i != 3) b8(&c->img, 0x13u);
    }
    v_add_ix_m4(c); e_rts(c);
}

// ---- 局所変数（FP + オフセット）----
static void v_fp_plus_a_hl(tz80_ctx_t *c) {
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x5Fu); // LD E,A
    b8(&c->img, 0x16u); b8(&c->img, 0x00u); // LD D,0
    b8(&c->img, 0x19u); // ADD HL,DE
}
static void emit_vm_helpers_local(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_laddr8", c->img.len);
    v_fp_plus_a_hl(c);
    v_jp_sym(c, "__sgcc_vm_push_hl_z");

    sym_define(c, "__sgcc_vm_laddr16", c->img.len);
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x19u); // ADD HL,DE
    v_jp_sym(c, "__sgcc_vm_push_hl_z");

    sym_define(c, "__sgcc_vm_lload8u", c->img.len);
    v_fp_plus_a_hl(c);
    b8(&c->img, 0x7Eu); // LD A,(HL)
    v_jp_sym(c, "__sgcc_vm_push_a_z");

    sym_define(c, "__sgcc_vm_lload8s", c->img.len);
    v_fp_plus_a_hl(c);
    b8(&c->img, 0x7Eu);
    v_jp_sym(c, "__sgcc_vm_push_a_s");

    sym_define(c, "__sgcc_vm_lload16u", c->img.len);
    v_fp_plus_a_hl(c);
    b8(&c->img, 0x5Eu); // LD E,(HL)
    b8(&c->img, 0x23u); // INC HL
    b8(&c->img, 0x56u); // LD D,(HL)
    v_jp_sym(c, "__sgcc_vm_push_de_z");

    sym_define(c, "__sgcc_vm_lload16s", c->img.len);
    v_fp_plus_a_hl(c);
    b8(&c->img, 0x5Eu); b8(&c->img, 0x23u); b8(&c->img, 0x56u);
    v_jp_sym(c, "__sgcc_vm_push_de_s");

    sym_define(c, "__sgcc_vm_lload32", c->img.len);
    v_fp_plus_a_hl(c);
    b8(&c->img, 0x5Eu); b8(&c->img, 0x23u); // E=(HL); HL++
    b8(&c->img, 0x56u); b8(&c->img, 0x23u); // D=(HL); HL++
    b8(&c->img, 0x4Eu); b8(&c->img, 0x23u); // C=(HL); HL++
    b8(&c->img, 0x46u);                     // B=(HL)
    v_jp_sym(c, "__sgcc_vm_push_bcde32");

    sym_define(c, "__sgcc_vm_lstore8", c->img.len);
    v_fp_plus_a_hl(c);
    v_ld_a_ix_d(c, -4);
    b8(&c->img, 0x77u); // LD (HL),A
    e_rts(c);

    sym_define(c, "__sgcc_vm_lstore16", c->img.len);
    v_fp_plus_a_hl(c);
    v_ld_a_ix_d(c, -4); b8(&c->img, 0x77u); b8(&c->img, 0x23u);
    v_ld_a_ix_d(c, -3); b8(&c->img, 0x77u);
    e_rts(c);

    sym_define(c, "__sgcc_vm_lstore32", c->img.len);
    v_fp_plus_a_hl(c);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -4 + i);
        b8(&c->img, 0x77u);
        if (i != 3) b8(&c->img, 0x23u);
    }
    e_rts(c);
}

// ---- 二項演算 ----
static void emit_vm_helpers_bin(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_bin_load", c->img.len);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -8 + i); e_sta_zp(c, (uint8_t)(ZP_OP + i));
    }
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -4 + i); e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    v_add_ix_m4(c); e_rts(c);

    sym_define(c, "__sgcc_vm_bin_done", c->img.len);
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_RES + i));
        v_ld_ix_d_a(c, -4 + i);
    }
    e_rts(c);

    sym_define(c, "__sgcc_vm_add32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    e_clc(c);
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_OP + i));
        e_adc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jsr(c, "__sgcc_vm_bin_done");
    e_rts(c);

    sym_define(c, "__sgcc_vm_sub32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    e_clc(c);
    for (int i = 0; i < 4; i++) {
        e_lda_zp(c, (uint8_t)(ZP_OP + i));
        e_sbc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    emit_jsr(c, "__sgcc_vm_bin_done");
    e_rts(c);

    static const struct { const char *name; int op; } LOG[] = {
        { "__sgcc_vm_and32", 0 }, { "__sgcc_vm_or32", 1 }, { "__sgcc_vm_xor32", 2 }
    };
    for (unsigned k = 0; k < sizeof LOG / sizeof LOG[0]; k++) {
        sym_define(c, LOG[k].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        for (int i = 0; i < 4; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            if (LOG[k].op == 0) e_and_zp(c, (uint8_t)(ZP_RES + i));
            else if (LOG[k].op == 1) e_ora_zp(c, (uint8_t)(ZP_RES + i));
            else e_eor_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        emit_jsr(c, "__sgcc_vm_bin_done");
        e_rts(c);
    }

    sym_define(c, "__sgcc_vm_mul32", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    c->need_mul32 = true;
    emit_jsr(c, "__tz80_mul32");
    emit_jsr(c, "__sgcc_vm_bin_done");
    e_rts(c);

    sym_define(c, "__sgcc_vm_div32u", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    c->need_div32 = true;
    emit_jsr(c, "__tz80_udiv32");
    emit_jsr(c, "__sgcc_vm_bin_done");
    e_rts(c);

    sym_define(c, "__sgcc_vm_div32s", c->img.len);
    emit_jsr(c, "__sgcc_vm_bin_load");
    c->need_div32 = true;
    emit_jsr(c, "__tz80_sdiv32");
    emit_jsr(c, "__sgcc_vm_bin_done");
    e_rts(c);

    static const char *const MODN[2] = { "__sgcc_vm_mod32u", "__sgcc_vm_mod32s" };
    static const char *const MODC[2] = { "__tz80_udiv32", "__tz80_sdiv32" };
    for (int m = 0; m < 2; m++) {
        sym_define(c, MODN[m], c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        c->need_div32 = true;
        emit_jsr(c, MODC[m]);
        for (int i = 0; i < 4; i++) {
            e_lda_zp(c, (uint8_t)(ZP_TMP + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        emit_jsr(c, "__sgcc_vm_bin_done");
        e_rts(c);
    }

    // シフト: 低い方から数える値は RES、回数は OP+0 に置く既存ルーチンへ渡す
    sym_define(c, "__sgcc_vm_shift_prep", c->img.len);
    v_ld_a_ix_d(c, -4);
    b8(&c->img, 0xE6u); b8(&c->img, 0x1Fu); // AND 31
    e_sta_zp(c, ZP_OP);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -8 + i);
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    v_add_ix_m4(c); e_rts(c);

    static const struct { const char *name; const char *call; int need; } SH[] = {
        { "__sgcc_vm_shl32", "__tz80_shl32", 0 },
        { "__sgcc_vm_shr32u", "__tz80_lsr32", 1 },
        { "__sgcc_vm_sar32s", "__tz80_asr32", 2 },
    };
    for (unsigned s = 0; s < sizeof SH / sizeof SH[0]; s++) {
        sym_define(c, SH[s].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_shift_prep");
        if (SH[s].need == 0) c->need_shl32 = true;
        else if (SH[s].need == 1) c->need_shr32 = true;
        else c->need_sar32 = true;
        emit_jsr(c, SH[s].call);
        emit_jsr(c, "__sgcc_vm_bin_done");
        e_rts(c);
    }
}

// ---- 比較（__z80_cmp に LEFT=OP, RIGHT=RES を渡す）----
static void emit_vm_helpers_cmp(tz80_ctx_t *c) {
    static const struct {
        const char *name; int kind; int signed_cmp;
    } C[] = {
        { "__sgcc_vm_eq32", 0, 0 }, { "__sgcc_vm_ne32", 1, 0 },
        { "__sgcc_vm_lt32s", 2, 1 }, { "__sgcc_vm_lt32u", 2, 0 },
        { "__sgcc_vm_le32s", 3, 1 }, { "__sgcc_vm_le32u", 3, 0 },
    };
    c->need_cmp = true;
    for (unsigned k = 0; k < sizeof C / sizeof C[0]; k++) {
        sym_define(c, C[k].name, c->img.len);
        emit_jsr(c, "__sgcc_vm_bin_load");
        b8(&c->img, 0x21u); emit_zp_addr(c, ZP_OP);  // LD HL, OP（番地を渡す）
        b8(&c->img, 0x11u); emit_zp_addr(c, ZP_RES); // LD DE, RES（番地を渡す）
        e_ldx_imm(c, 4);
        e_ldy_imm(c, (uint8_t)C[k].kind);
        e_lda_imm(c, (uint8_t)C[k].signed_cmp);
        emit_jsr(c, "__z80_cmp");
        v_xor_a(c);
        e_sta_zp(c, (uint8_t)(ZP_RES + 2));
        e_sta_zp(c, (uint8_t)(ZP_RES + 3));
        emit_jsr(c, "__sgcc_vm_bin_done");
        e_rts(c);
    }
}

// ---- 単項演算・幅の正規化 ----
static void emit_vm_helpers_unary(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_neg32", c->img.len);
    v_xor_a(c); // A=0, C=0
    b8(&c->img, 0xDDu); b8(&c->img, 0x96u); b8(&c->img, 0xFCu); // SUB (IX-4)
    v_ld_ix_d_a(c, -4);
    for (int i = 1; i < 4; i++) {
        b8(&c->img, 0x3Eu); b8(&c->img, 0x00u); // LD A,0（フラグは変えない）
        b8(&c->img, 0xDDu); b8(&c->img, 0x9Eu); b8(&c->img, (uint8_t)(-4 + i));
        v_ld_ix_d_a(c, -4 + i);
    }
    e_rts(c);

    sym_define(c, "__sgcc_vm_not32", c->img.len);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -4 + i);
        b8(&c->img, 0x2Fu); // CPL
        v_ld_ix_d_a(c, -4 + i);
    }
    e_rts(c);

    sym_define(c, "__sgcc_vm_zext8", c->img.len);
    v_xor_a(c);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_zext16", c->img.len);
    v_xor_a(c);
    v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_sext8", c->img.len);
    v_ld_a_ix_d(c, -4);
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); b8(&c->img, 0x9Fu);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_sext16", c->img.len);
    v_ld_a_ix_d(c, -3);
    b8(&c->img, 0xC6u); b8(&c->img, 0x80u); b8(&c->img, 0x9Fu);
    v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_bool", c->img.len);
    v_ld_a_ix_d(c, -4);
    v_or_ix_d(c, -3); v_or_ix_d(c, -2); v_or_ix_d(c, -1);
    b8(&c->img, 0xC6u); b8(&c->img, 0xFFu); // ADD A,FFh（非 0 なら C=1）
    b8(&c->img, 0x9Fu);                     // SBC A,A
    b8(&c->img, 0xE6u); b8(&c->img, 0x01u); // AND 1
    v_ld_ix_d_a(c, -4); v_xor_a(c);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);

    sym_define(c, "__sgcc_vm_lnot", c->img.len);
    v_ld_a_ix_d(c, -4);
    v_or_ix_d(c, -3); v_or_ix_d(c, -2); v_or_ix_d(c, -1);
    b8(&c->img, 0xC6u); b8(&c->img, 0xFFu);
    b8(&c->img, 0x9Fu);
    b8(&c->img, 0xE6u); b8(&c->img, 0x01u);
    b8(&c->img, 0xEEu); b8(&c->img, 0x01u); // XOR 1
    v_ld_ix_d_a(c, -4); v_xor_a(c);
    v_ld_ix_d_a(c, -3); v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_rts(c);
}

// ---- 分岐テスト・複写・putchar ----
static void emit_vm_helpers_misc(tz80_ctx_t *c) {
    sym_define(c, "__sgcc_vm_pop_test", c->img.len);
    // 先に先頭の値を検査して Z フラグを立て、そのあとで IX を戻す
    // （ADD IX,DE は Z を変えないが、DEC IX はフラグをまったく変えない）
    v_ld_a_ix_d(c, -4);
    v_or_ix_d(c, -3); v_or_ix_d(c, -2); v_or_ix_d(c, -1);
    for (int i = 0; i < 4; i++)
        b8(&c->img, 0xDDu), b8(&c->img, 0x2Bu); // DEC IX
    e_rts(c);

    // 通常のソフトウェアスタックの先頭（呼び出し元の引数の先頭）＋DE の番地を積む
    sym_define(c, "__sgcc_vm_stackaddr", c->img.len);
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x19u); // ADD HL,DE
    v_jp_sym(c, "__sgcc_vm_push_hl_z");

    sym_define(c, "__sgcc_vm_memcopy", c->img.len);
    // BC = 長さ、スタック上は [src][dst]（dst が先頭）
    v_ld_l_ix_d(c, -8); v_ld_h_ix_d(c, -7);
    e_st_hl_zp(c, ZP_TMP2); // src
    v_ld_l_ix_d(c, -4); v_ld_h_ix_d(c, -3);
    e_st_hl_zp(c, ZP_TMP);  // dst
    v_add_ix_m4(c);         // dst のスロットを落とす
    e_ld_hl_zp(c, ZP_TMP);  // 結果 = dst（32 ビットに 0 拡張）
    v_ld_ix_d_l(c, -4); v_ld_ix_d_h(c, -3);
    v_xor_a(c);
    v_ld_ix_d_a(c, -2); v_ld_ix_d_a(c, -1);
    e_ld_hl_zp(c, ZP_TMP2); // HL = src
    e_ld_de_zp(c, ZP_TMP);  // DE = dst
    b8(&c->img, 0xEDu); b8(&c->img, 0xB0u); // LDIR
    e_rts(c);

    sym_define(c, "__sgcc_vm_putchar", c->img.len);
    c->need_putchar = true;
    // 通常のソフトウェアスタックへ文字（2 バイト）を積む
    e_ld_hl_zp(c, ZP_SP);
    v_ld_de_const(c, (uint16_t)(-2));
    b8(&c->img, 0x19u); // ADD HL,DE
    e_st_hl_zp(c, ZP_SP);
    v_ld_a_ix_d(c, -4);
    b8(&c->img, 0x77u); // LD (HL),A
    b8(&c->img, 0x23u);
    v_xor_a(c);
    b8(&c->img, 0x77u);
    v_add_ix_m4(c);
    emit_jsr(c, "putchar");
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x23u); b8(&c->img, 0x23u);
    e_st_hl_zp(c, ZP_SP);
    e_ld_de_zp(c, ZP_RES);
    v_jp_sym(c, "__sgcc_vm_push_de_z");
}

// ---- 通常の C 呼び出し → ネイティブ展開済み VM 関数の入口 ----
// 入力: HL = 説明代置き（[0..1]=本体番地, [2]=引数の数, [3..]=各引数の大きさ）
static void emit_vm_helpers_enter(tz80_ctx_t *c) {
    char l_sum[48], l_rloop[48], l_sz1[48], l_sz2[48], l_adv[48], l_noarg[48], l_ret[48];
    new_label_name(c, l_sum);
    new_label_name(c, l_rloop);
    new_label_name(c, l_sz1);
    new_label_name(c, l_sz2);
    new_label_name(c, l_adv);
    new_label_name(c, l_noarg);
    new_label_name(c, l_ret);

    sym_define(c, "__sgcc_vm_enter", c->img.len);
    e_st_hl_zp(c, ZP_SC); // 説明の先頭を覚える
    b8(&c->img, 0x5Eu);   // LD E,(HL)
    b8(&c->img, 0x23u);   // INC HL
    b8(&c->img, 0x56u);   // LD D,(HL)
    // LD (ZP_TMP),DE
    b8(&c->img, 0xEDu); b8(&c->img, 0x53u); emit_zp_addr(c, ZP_TMP);
    b8(&c->img, 0x23u);   // INC HL -> desc+2
    b8(&c->img, 0x7Eu);   // LD A,(HL) = nparams
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 2));
    b8(&c->img, 0xDDu); b8(&c->img, 0x21u);
    emit_abs16(c, "__sgcc_vm_stack", 0); // LD IX,__sgcc_vm_stack
    b8(&c->img, 0xB7u);   // OR A
    emit_br8(c, OP_BEQ, l_noarg, 0);

    // 引数の大きさの合計を求める（最大 64 バイトなので 8 ビットで足りる）
    e_ld_hl_zp(c, ZP_SC);
    v_ld_de_const(c, 3);
    b8(&c->img, 0x19u);   // ADD HL,DE -> desc+3
    e_ldx_zp(c, (uint8_t)(ZP_TMP2 + 2)); // B = nparams
    b8(&c->img, 0x0Eu); b8(&c->img, 0x00u); // LD C,0
    define_label(c, l_sum);
    b8(&c->img, 0x7Eu);   // LD A,(HL)
    b8(&c->img, 0x81u);   // ADD A,C
    b8(&c->img, 0x4Fu);   // LD C,A
    b8(&c->img, 0x23u);   // INC HL
    b8(&c->img, 0x05u);   // DEC B
    emit_br8(c, OP_BNE, l_sum, 0);
    b8(&c->img, 0x2Bu);   // DEC HL -> 最後の引数の大きさの位置
    e_st_hl_zp(c, (uint8_t)(ZP_TMP + 2));
    b8(&c->img, 0x79u);   // LD A,C
    e_sta_zp(c, ZP_TMP2);
    v_xor_a(c);
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 1));
    e_ldx_zp(c, (uint8_t)(ZP_TMP2 + 2)); // B = nparams（逆順に積む）

    define_label(c, l_rloop);
    e_ld_hl_zp(c, (uint8_t)(ZP_TMP + 2));
    b8(&c->img, 0x7Eu);   // LD A,(HL) = 大きさ
    b8(&c->img, 0x2Bu);   // DEC HL
    e_st_hl_zp(c, (uint8_t)(ZP_TMP + 2));
    b8(&c->img, 0x5Fu);   // LD E,A
    b8(&c->img, 0x16u); b8(&c->img, 0x00u); // LD D,0
    e_ld_hl_zp(c, ZP_TMP2); // HL = 引数の先頭からのオフセット
    b8(&c->img, 0xB7u);   // OR A（キャリーを消す。A は大きさのまま）
    b8(&c->img, 0xEDu); b8(&c->img, 0x52u); // SBC HL,DE
    e_st_hl_zp(c, ZP_TMP2);
    e_ld_de_zp(c, ZP_SP);
    b8(&c->img, 0x19u);   // ADD HL,DE -> 呼び出し元の引数の番地
    b8(&c->img, 0xFEu); b8(&c->img, 0x02u); // CP 2
    emit_br8(c, OP_BEQ, l_sz2, 0);
    emit_br8(c, OP_BCS, l_sz1, 0);
    // 4 バイト
    for (int i = 0; i < 4; i++) {
        b8(&c->img, 0x7Eu); v_ld_ix_d_a(c, i);
        if (i != 3) b8(&c->img, 0x23u);
    }
    emit_jmp(c, l_adv);
    define_label(c, l_sz1);
    b8(&c->img, 0x7Eu); v_ld_ix_d_a(c, 0);
    v_xor_a(c); v_ld_ix_d_a(c, 1); v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    emit_jmp(c, l_adv);
    define_label(c, l_sz2);
    b8(&c->img, 0x7Eu); v_ld_ix_d_a(c, 0);
    b8(&c->img, 0x23u);
    b8(&c->img, 0x7Eu); v_ld_ix_d_a(c, 1);
    v_xor_a(c); v_ld_ix_d_a(c, 2); v_ld_ix_d_a(c, 3);
    define_label(c, l_adv);
    v_add_ix_p4(c);
    b8(&c->img, 0x05u);   // DEC B
    emit_br8(c, OP_BNE, l_rloop, 0);

    define_label(c, l_noarg);
    e_ld_hl_zp(c, ZP_TMP); // HL = 本体番地
    v_ld_de_sym(c, l_ret, 0); // LD DE,戻り先ラベル
    b8(&c->img, 0xD5u);   // PUSH DE
    b8(&c->img, 0xE9u);   // JP (HL)
    define_label(c, l_ret);
    for (int i = 0; i < 4; i++) {
        v_ld_a_ix_d(c, -4 + i);
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    v_add_ix_m4(c);
    e_rts(c);
}

static void emit_vm_runtime_helpers(tz80_ctx_t *c) {
    emit_vm_helpers_push(c);
    emit_vm_helpers_mem(c);
    emit_vm_helpers_local(c);
    emit_vm_helpers_bin(c);
    emit_vm_helpers_cmp(c);
    emit_vm_helpers_unary(c);
    emit_vm_helpers_misc(c);
    emit_vm_helpers_enter(c);
}

// ---- バイトコード → ネイティブ Z80 ----
static int vm_op_len(uint8_t op) {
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

static void vm_bc_label(int fi, int off, char *buf, size_t n) {
    snprintf(buf, n, ".__vmL%d_%d", fi, off);
}

static const sgcc_vm_fixup_t *vm_find_fixup(const sgcc_vm_t *vm, uint32_t goff) {
    for (int i = 0; i < vm->nfixups; i++)
        if (vm->fixups[i].off == goff) return &vm->fixups[i];
    return NULL;
}

static void emit_vm_native_function(tz80_ctx_t *c, sgcc_obj_t *fn,
                                    const sgcc_vm_desc_t *desc, int fi) {
    if (c->diag->has_error) return;
    c->cur_fn = fn;
    c->cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, fn->sym_addr);
    // 通常の C 呼び出しの入口: 説明代置きを渡して共通の入口へ
    v_ld_hl_sym(c, desc->sym, 0);
    emit_jmp(c, "__sgcc_vm_enter");

    char body_sym[300];
    snprintf(body_sym, sizeof body_sym, "__sgcc_vmfn_%s", fn->name);
    sym_define(c, body_sym, c->img.len);

    // プロローグ: フレームは __sgcc_vm_bss の固定領域に取り、古い FP は
    // ハードウェアスタックに退避する（通常のソフトウェアスタックを使わない）。
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0xE5u); // PUSH HL
    b8(&c->img, 0x21u);
    emit_abs16(c, "__sgcc_vm_bss", (int32_t)desc->frame_off);
    e_st_hl_zp(c, ZP_FP);

    const uint8_t *code = c->vm->code;
    uint32_t base = desc->code_off;
    uint32_t size = desc->code_size;
    uint8_t *is_target = (uint8_t *)calloc(size + 2u, 1);
    if (!is_target) {
        tz80_err(c->diag, 0, "Z80: out of memory for VM expansion");
        return;
    }
    // 先読み: 分岐先に印を付ける
    uint32_t pos = 0;
    while (pos < size) {
        uint8_t op = code[base + pos];
        int len = vm_op_len(op);
        if (len <= 0 || pos + (uint32_t)len > size) {
            tz80_err(c->diag, 0, "Z80: malformed VM bytecode in '%s'", fn->name);
            free(is_target);
            return;
        }
        if (op == VM_OP_JMP || op == VM_OP_JZ || op == VM_OP_JNZ) {
            int rel = (int)(int16_t)((uint16_t)code[base + pos + 1] |
                                     ((uint16_t)code[base + pos + 2] << 8));
            int tgt = (int)pos + 3 + rel;
            if (tgt < 0 || tgt > (int)size) {
                tz80_err(c->diag, 0, "Z80: VM branch target out of range in '%s'", fn->name);
                free(is_target);
                return;
            }
            is_target[tgt] = 1;
        }
        pos += (uint32_t)len;
    }
    if (pos != size) {
        tz80_err(c->diag, 0, "Z80: malformed VM bytecode end in '%s'", fn->name);
        free(is_target);
        return;
    }
    if (is_target[0]) {
        char lb[64];
        vm_bc_label(fi, 0, lb, sizeof lb);
        define_label(c, lb);
    }
    uint64_t fixed_arg_total = 0;
    for (int k = 0; k < desc->nparams; k++) fixed_arg_total += desc->param_sizes[k];

    pos = 0;
    while (pos < size && !c->diag->has_error) {
        if (pos != 0 && is_target[pos]) {
            char lb[64];
            vm_bc_label(fi, (int)pos, lb, sizeof lb);
            define_label(c, lb);
        }
        uint8_t op = code[base + pos];
        int len = vm_op_len(op);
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
            v_ld_de_const(c, imm16);
            emit_jsr(c, "__sgcc_vm_push_de_z");
            break;
        case VM_OP_IMM16S:
            v_ld_de_const(c, imm16);
            emit_jsr(c, "__sgcc_vm_push_de_s");
            break;
        case VM_OP_IMM32: {
            uint16_t lo = (uint16_t)((uint16_t)code[base + pos + 1] |
                                     ((uint16_t)code[base + pos + 2] << 8));
            uint16_t hi = (uint16_t)((uint16_t)code[base + pos + 3] |
                                     ((uint16_t)code[base + pos + 4] << 8));
            v_ld_de_const(c, lo);
            v_ld_bc_const(c, hi);
            emit_jsr(c, "__sgcc_vm_push_bcde32");
            break;
        }
        case VM_OP_DUP: emit_jsr(c, "__sgcc_vm_dup"); break;
        case VM_OP_DROP: emit_jsr(c, "__sgcc_vm_drop"); break;
        case VM_OP_LOAD8U: emit_jsr(c, "__sgcc_vm_load8u"); break;
        case VM_OP_LOAD8S: emit_jsr(c, "__sgcc_vm_load8s"); break;
        case VM_OP_LOAD16U: emit_jsr(c, "__sgcc_vm_load16u"); break;
        case VM_OP_LOAD16S: emit_jsr(c, "__sgcc_vm_load16s"); break;
        case VM_OP_LOAD32: emit_jsr(c, "__sgcc_vm_load32"); break;
        case VM_OP_STORE8: emit_jsr(c, "__sgcc_vm_store8"); break;
        case VM_OP_STORE16: emit_jsr(c, "__sgcc_vm_store16"); break;
        case VM_OP_STORE32: emit_jsr(c, "__sgcc_vm_store32"); break;
        case VM_OP_LADDR8:
            e_lda_imm(c, code[base + pos + 1]);
            emit_jsr(c, "__sgcc_vm_laddr8");
            break;
        case VM_OP_LADDR16:
            v_ld_de_const(c, imm16);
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
            e_lda_imm(c, code[base + pos + 1]);
            emit_jsr(c, names[op - VM_OP_LLOAD8U]);
            break;
        }
        case VM_OP_GADDR: {
            const sgcc_vm_fixup_t *fx = vm_find_fixup(c->vm, goff);
            if (!fx) {
                tz80_err(c->diag, 0, "Z80: missing VM symbol fixup in '%s'", fn->name);
                break;
            }
            v_ld_de_sym(c, fx->sym, fx->addend);
            emit_jsr(c, "__sgcc_vm_push_de_z");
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
        case VM_OP_ZEXT16: emit_jsr(c, "__sgcc_vm_zext16"); break;
        case VM_OP_SEXT16: emit_jsr(c, "__sgcc_vm_sext16"); break;
        case VM_OP_BOOL: emit_jsr(c, "__sgcc_vm_bool"); break;
        case VM_OP_LNOT: emit_jsr(c, "__sgcc_vm_lnot"); break;
        case VM_OP_JMP: {
            int rel = (int)(int16_t)imm16;
            int tgt = (int)pos + 3 + rel;
            char lb[64];
            vm_bc_label(fi, tgt, lb, sizeof lb);
            emit_jmp(c, lb);
            break;
        }
        case VM_OP_JZ:
        case VM_OP_JNZ: {
            int rel = (int)(int16_t)imm16;
            int tgt = (int)pos + 3 + rel;
            char lb[64];
            vm_bc_label(fi, tgt, lb, sizeof lb);
            emit_jsr(c, "__sgcc_vm_pop_test");
            emit_br8(c, op == VM_OP_JZ ? OP_BEQ : OP_BNE, lb, 0);
            break;
        }
        case VM_OP_CALL: {
            const sgcc_vm_fixup_t *fx = vm_find_fixup(c->vm, goff);
            if (!fx || strncmp(fx->sym, "__sgcc_vmd_", 11) != 0) {
                tz80_err(c->diag, 0, "Z80: missing VM call fixup in '%s'", fn->name);
                break;
            }
            char tgt[320];
            snprintf(tgt, sizeof tgt, "__sgcc_vmfn_%s", fx->sym + 11);
            emit_jsr(c, tgt);
            break;
        }
        case VM_OP_PUTCHAR: emit_jsr(c, "__sgcc_vm_putchar"); break;
        case VM_OP_VASTART:
            v_ld_de_const(c, (uint16_t)fixed_arg_total);
            emit_jsr(c, "__sgcc_vm_stackaddr");
            break;
        case VM_OP_RET: {
            char epi[64];
            snprintf(epi, sizeof epi, ".__vmEpi%d", fi);
            emit_jmp(c, epi);
            break;
        }
        case VM_OP_MEMCOPY:
            v_ld_bc_const(c, imm16);
            emit_jsr(c, "__sgcc_vm_memcopy");
            break;
        default:
            tz80_err(c->diag, 0, "Z80: unknown VM opcode %u in '%s'",
                     (unsigned)op, fn->name);
            break;
        }
        pos += (uint32_t)len;
    }
    free(is_target);
    if (c->diag->has_error) return;
    if (is_target[0] && size == 0) { /* 起きない */ }
    // 末尾へ落ちたときもここで返す（通常は直前に RET がある）
    char epi[64];
    snprintf(epi, sizeof epi, ".__vmEpi%d", fi);
    define_label(c, epi);
    // エピローグ: 退避した FP を戻す
    b8(&c->img, 0xE1u); // POP HL
    e_st_hl_zp(c, ZP_FP);
    e_rts(c);
}
