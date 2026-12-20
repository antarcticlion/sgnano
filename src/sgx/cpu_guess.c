// cpu_guess.c — プログラムバイナリ（COM など）の CPU 判別（2026-12-15）
//
// x86 は DOS の .COM を念頭に、外部割り込み（CD 21h など）・スタックフレーム・
// 分岐先の届き方・x87 の並びを見て点数を付ける。6502 は先頭から公式の NMOS 6502
// 命令として素直に解けるか（不正な命令に当たらず、分岐先がファイル内に収まるか）
// を点にする。Z80 は CP/M-80 の .COM の入口（先頭の JP）と Z80 固有の命令を見る。
// どれとも決めきれないときは UNKNOWN を返す。
#include "cpu_guess.h"

#include <stdbool.h>
#include <stddef.h>

// 公式 NMOS 6502 と 65C02 の追加命令の長さ（0 は未定義）
static uint8_t cg6502_len(uint8_t op) {
    switch (op) {
    case 0x00: case 0x08: case 0x0A: case 0x18: case 0x28: case 0x2A:
    case 0x38: case 0x40: case 0x48: case 0x4A: case 0x58: case 0x60:
    case 0x68: case 0x6A: case 0x78: case 0x88: case 0x8A: case 0x98:
    case 0x9A: case 0xA8: case 0xAA: case 0xB8: case 0xBA: case 0xC8:
    case 0xCA: case 0xD8: case 0xE8: case 0xEA: case 0xF8:
    // 65C02: INC/DEC A, PHX/PLX/PHY/PLY, WAI/STP
    case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xFA:
    case 0xCB: case 0xDB:
        return 1;
    case 0x01: case 0x05: case 0x06: case 0x09: case 0x10: case 0x11:
    case 0x15: case 0x16: case 0x21: case 0x24: case 0x25: case 0x26:
    case 0x29: case 0x30: case 0x31: case 0x35: case 0x36: case 0x41:
    case 0x45: case 0x46: case 0x49: case 0x50: case 0x51: case 0x55:
    case 0x56: case 0x61: case 0x65: case 0x66: case 0x69: case 0x70:
    case 0x71: case 0x75: case 0x76: case 0x81: case 0x84: case 0x85:
    case 0x86: case 0x90: case 0x91: case 0x94: case 0x95: case 0x96:
    case 0xA0: case 0xA1: case 0xA2: case 0xA4: case 0xA5: case 0xA6:
    case 0xA9: case 0xB0: case 0xB1: case 0xB4: case 0xB5: case 0xB6:
    case 0xC0: case 0xC1: case 0xC4: case 0xC5: case 0xC6: case 0xC9:
    case 0xD0: case 0xD1: case 0xD5: case 0xD6: case 0xE0: case 0xE1:
    case 0xE4: case 0xE5: case 0xE6: case 0xE9: case 0xF0: case 0xF1:
    case 0xF5: case 0xF6:
    // 65C02: TSB/TRB zp, (zp) ALU/STA/LDA, BIT #/zp,x, STZ zp/zp,x, BRA
    case 0x04: case 0x14: case 0x34: case 0x64: case 0x74: case 0x80:
    case 0x89: case 0x12: case 0x32: case 0x52: case 0x72: case 0x92:
    case 0xB2: case 0xD2: case 0xF2:
        return 2;
    case 0x0D: case 0x0E: case 0x19: case 0x1D: case 0x1E: case 0x20:
    case 0x2C: case 0x2D: case 0x2E: case 0x39: case 0x3D: case 0x3E:
    case 0x4C: case 0x4D: case 0x4E: case 0x59: case 0x5D: case 0x5E:
    case 0x6C: case 0x6D: case 0x6E: case 0x79: case 0x7D: case 0x7E:
    case 0x8C: case 0x8D: case 0x8E: case 0x99: case 0x9D: case 0xAC:
    case 0xAD: case 0xAE: case 0xB9: case 0xBC: case 0xBD: case 0xBE:
    case 0xCC: case 0xCD: case 0xCE: case 0xD9: case 0xDD: case 0xDE:
    case 0xEC: case 0xED: case 0xEE: case 0xF9: case 0xFD: case 0xFE:
    // 65C02: TSB/TRB abs, BIT abs,x, JMP (abs,x), STZ abs/abs,x
    case 0x0C: case 0x1C: case 0x3C: case 0x7C: case 0x9C: case 0x9E:
        return 3;
    default:
        return 0;
    }
}

static bool cg6502_branch(uint8_t op) {
    return op == 0x10 || op == 0x30 || op == 0x50 || op == 0x70 ||
           op == 0x90 || op == 0xB0 || op == 0xD0 || op == 0xF0 ||
           op == 0x80;
}

// 6502 の点数と (参考) 解いた命令数
static int cg_score6502(const uint8_t *d, uint32_t n, uint32_t *instr_out) {
    uint32_t p = 0, instr = 0;
    int score = 0;
    uint32_t limit = n < 4096u ? n : 4096u;
    while (p < limit && instr < 500u) {
        uint8_t op = d[p];
        uint8_t ln = cg6502_len(op);
        if (ln == 0 || p + ln > n) {
            score -= 6;
            break;
        }
        instr++;
        score += 2;
        if (cg6502_branch(op)) {
            int8_t rel = (int8_t)d[p + 1u];
            int32_t tgt = (int32_t)p + 2 + (int32_t)rel;
            if (tgt >= 0 && (uint32_t)tgt < n) score += 1;
        } else if (op == 0x20 || op == 0x4C) {
            score += 2;
        } else if (op == 0x60 || op == 0x40 || op == 0x00) {
            score += 2;
        }
        p += ln;
    }
    if (instr_out) *instr_out = instr;
    return score;
}

// 8086/286 の命令の長さを 1 つ読む。読めなければ false。
// control: 0 普通、1 相対分岐（rel_target にファイル内の相対先）、2 INT、3 RET
static bool cg_x86_modrm(const uint8_t *d, uint32_t n, uint32_t *pp,
                         bool addr32, bool *is_mem) {
    uint32_t p = *pp;
    if (p >= n) return false;
    uint8_t m = d[p++];
    uint8_t mod = (uint8_t)(m >> 6);
    uint8_t rm = (uint8_t)(m & 7u);
    if (is_mem) *is_mem = (mod != 3);
    if (mod != 3) {
        if (!addr32) {
            if (mod == 0 && rm == 6) {
                if (p + 2 > n) return false;
                p += 2;
            } else if (mod == 1) {
                if (p + 1 > n) return false;
                p += 1;
            } else if (mod == 2) {
                if (p + 2 > n) return false;
                p += 2;
            }
        } else {
            if (rm == 4) {
                if (p + 1 > n) return false;
                p++; // SIB
            }
            if (mod == 0 && rm == 5) {
                if (p + 4 > n) return false;
                p += 4;
            } else if (mod == 1) {
                if (p + 1 > n) return false;
                p += 1;
            } else if (mod == 2) {
                if (p + 4 > n) return false;
                p += 4;
            }
        }
    }
    if (p > n) return false;
    *pp = p;
    return true;
}

static bool cg_x86_one(const uint8_t *d, uint32_t n, uint32_t p,
                       uint32_t *next, int *control, int *imm8,
                       int32_t *rel_target) {
    uint32_t pref = 0;
    bool opsz32 = false, addr32 = false;
    while (p < n && pref < 4) {
        uint8_t c = d[p];
        if (c == 0x66) { opsz32 = true; p++; pref++; continue; }
        if (c == 0x67) { addr32 = true; p++; pref++; continue; }
        if (c == 0x26 || c == 0x2E || c == 0x36 || c == 0x3E ||
            c == 0xF0 || c == 0xF2 || c == 0xF3) {
            p++; pref++; continue;
        }
        break;
    }
    if (p >= n) return false;
    uint8_t op = d[p++];
    int kind = 0;
    int iv = 0;
    int32_t rt = 0;
    bool mem = false;
    uint32_t iw = opsz32 ? 4u : 2u; // 16-bit が基本、66h で 32-bit
    uint32_t iw_imm = iw;

    if (op == 0x0F) {
        if (p >= n) return false;
        uint8_t op2 = d[p++];
        if (op2 == 0x05 || op2 == 0x06 || op2 == 0x07 || op2 == 0x08 ||
            op2 == 0x09 || op2 == 0x0B || op2 == 0x30 || op2 == 0x31 ||
            op2 == 0x32 || op2 == 0x33 || op2 == 0xA0 || op2 == 0xA1 ||
            op2 == 0xA2 || op2 == 0xA8 || op2 == 0xA9 || op2 == 0xAA ||
            op2 == 0xAB || op2 == 0xB2 || op2 == 0xB3 || op2 == 0xB4 ||
            op2 == 0xB5 || op2 == 0xBB || op2 == 0xBC || op2 == 0xBD ||
            op2 == 0xBE || op2 == 0xBF) {
            *next = p;
            *control = 0;
            *imm8 = 0;
            *rel_target = 0;
            return true;
        }
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (op2 >= 0x80 && op2 <= 0x8F) {
            if (p + 2 > n) return false;
            int16_t rel = (int16_t)(d[p] | (d[p + 1u] << 8));
            p += 2;
            kind = 1;
            rt = (int32_t)p + rel;
        }
        *next = p;
        *control = kind;
        *imm8 = iv;
        *rel_target = rt;
        return true;
    }

    if (op <= 0x3B) {
        uint8_t lo = (uint8_t)(op & 7u);
        if (lo <= 3) {
            if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        } else if (lo == 4) {
            if (p + 1 > n) return false;
            p += 1;
        } else if (lo == 5) {
            if (p + iw > n) return false;
            p += iw;
        } else {
            return false;
        }
    } else if (op == 0x06 || op == 0x07 || op == 0x0E || op == 0x16 ||
               op == 0x17 || op == 0x1E || op == 0x1F || op == 0x27 ||
               op == 0x2F || op == 0x37 || op == 0x3F) {
        // 押し/引き・フラグ操作
    } else if (op >= 0x40 && op <= 0x5F) {
        // INC/DEC/PUSH/POP レジスタ
    } else if (op == 0x60 || op == 0x61 || op == 0x6C || op == 0x6D ||
               op == 0x6E || op == 0x6F) {
        // 186 の pusha/popa・ins/outs
    } else if (op == 0x62 || op == 0x63) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else if (op == 0x68) {
        if (p + iw > n) return false;
        p += iw;
    } else if (op == 0x69) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + iw > n) return false;
        p += iw;
    } else if (op == 0x6A) {
        if (p + 1 > n) return false;
        p += 1;
    } else if (op == 0x6B) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + 1 > n) return false;
        p += 1;
    } else if (op >= 0x70 && op <= 0x7F) {
        if (p + 1 > n) return false;
        int8_t rel = (int8_t)d[p++];
        kind = 1;
        rt = (int32_t)p + rel;
    } else if (op == 0x80 || op == 0x82) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + 1 > n) return false;
        p += 1;
    } else if (op == 0x81) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + iw > n) return false;
        p += iw;
    } else if (op == 0x83) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + 1 > n) return false;
        p += 1;
    } else if (op >= 0x84 && op <= 0x8F) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else if (op >= 0x90 && op <= 0x9F) {
        if (op == 0x9A) {
            if (p + 4 > n) return false;
            p += 4;
        }
    } else if (op >= 0xA0 && op <= 0xA3) {
        uint32_t moff = addr32 ? 4u : 2u;
        if (p + moff > n) return false;
        p += moff;
    } else if (op >= 0xA4 && op <= 0xA7) {
        // movs/cmps
    } else if (op == 0xA8) {
        if (p + 1 > n) return false;
        p += 1;
    } else if (op == 0xA9) {
        if (p + iw > n) return false;
        p += iw;
    } else if (op >= 0xAA && op <= 0xAF) {
        // stos/lods/scas
    } else if (op >= 0xB0 && op <= 0xB7) {
        if (p + 1 > n) return false;
        p += 1;
    } else if (op >= 0xB8 && op <= 0xBF) {
        if (p + iw > n) return false;
        p += iw;
    } else if (op == 0xC0 || op == 0xC1) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (p + 1 > n) return false;
        p += 1;
    } else if (op == 0xC2) {
        if (p + iw > n) return false;
        p += iw;
        kind = 3;
    } else if (op == 0xC3) {
        kind = 3;
    } else if (op == 0xC4 || op == 0xC5) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else if (op == 0xC6 || op == 0xC7) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        uint32_t imm = (op == 0xC6) ? 1u : iw_imm;
        if (p + imm > n) return false;
        p += imm;
    } else if (op == 0xC8) {
        if (p + iw + 1u > n) return false;
        p += iw + 1u;
    } else if (op == 0xC9 || op == 0xCC || op == 0xCE || op == 0xCF ||
               op == 0xD7 || op == 0xE4 || op == 0xE5 || op == 0xE6 ||
               op == 0xE7 || op == 0xEC || op == 0xED || op == 0xEE ||
               op == 0xEF || op == 0xF4 || op == 0xF5 || op == 0xF8 ||
               op == 0xF9 || op == 0xFA || op == 0xFB || op == 0xFC ||
               op == 0xFD) {
        if (op == 0xE4 || op == 0xE5 || op == 0xE6 || op == 0xE7) {
            if (p + 1 > n) return false;
            p += 1;
        }
    } else if (op == 0xCA) {
        if (p + iw > n) return false;
        p += iw;
        kind = 3;
    } else if (op == 0xCB) {
        kind = 3;
    } else if (op == 0xCD) {
        if (p + 1 > n) return false;
        iv = d[p++];
        kind = 2;
    } else if (op == 0xD0 || op == 0xD1 || op == 0xD2 || op == 0xD3) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else if (op == 0xD4 || op == 0xD5) {
        if (p + 1 > n) return false;
        p += 1;
    } else if (op >= 0xD8 && op <= 0xDF) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else if (op >= 0xE0 && op <= 0xE3) {
        if (p + 1 > n) return false;
        int8_t rel = (int8_t)d[p++];
        kind = 1;
        rt = (int32_t)p + rel;
    } else if (op == 0xE8 || op == 0xE9) {
        if (p + iw > n) return false;
        int16_t rel = (int16_t)(d[p] | (d[p + 1u] << 8));
        p += 2;
        kind = 1;
        rt = (int32_t)p + rel;
    } else if (op == 0xEA) {
        if (p + 4 > n) return false;
        p += 4;
    } else if (op == 0xEB) {
        if (p + 1 > n) return false;
        int8_t rel = (int8_t)d[p++];
        kind = 1;
        rt = (int32_t)p + rel;
    } else if (op == 0xF6 || op == 0xF7) {
        if (p >= n) return false;
        uint8_t m = d[p];
        uint8_t ext = (uint8_t)((m >> 3) & 7u);
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
        if (ext == 0) {
            uint32_t imm = (op == 0xF6) ? 1u : iw_imm;
            if (p + imm > n) return false;
            p += imm;
        } else if (ext == 1) {
            return false;
        }
    } else if (op == 0xFE || op == 0xFF) {
        if (!cg_x86_modrm(d, n, &p, addr32, &mem)) return false;
    } else {
        return false;
    }
    if (p > n) return false;
    *next = p;
    *control = kind;
    *imm8 = iv;
    *rel_target = rt;
    return true;
}

static bool cg_at(const uint8_t *d, uint32_t n, uint32_t i,
                  const uint8_t *pat, uint32_t plen) {
    if (i + plen > n) return false;
    for (uint32_t k = 0; k < plen; k++) {
        if (d[i + k] != pat[k]) return false;
    }
    return true;
}

static int cg_score86(const uint8_t *d, uint32_t n, uint32_t *instr_out,
                      uint32_t *fail_out) {
    int score = 0;
    uint32_t p = 0, cnt = 0, fail = 0;
    uint32_t limit = n < 4096u ? n : 4096u;
    while (p < limit && cnt < 500u) {
        uint32_t next = p;
        int control = 0, imm8 = 0;
        int32_t rt = 0;
        if (!cg_x86_one(d, n, p, &next, &control, &imm8, &rt)) {
            fail++;
            if (cnt == 0) score -= 4;
            break;
        }
        if (next <= p) break;
        cnt++;
        score += 1;
        if (control == 1) {
            if (rt >= 0 && (uint32_t)rt < n) score += 3;
            else score -= 1;
        } else if (control == 2) {
            score += (imm8 == 0x21) ? 6 : 3;
        } else if (control == 3) {
            score += 1;
        }
        p = next;
    }

    // はっきりした x86 の手掛かり
    static const uint8_t pat_prolog1[3] = {0x55, 0x89, 0xE5};
    static const uint8_t pat_prolog2[3] = {0x55, 0x8B, 0xEC};
    static const uint8_t pat_movbp1[2] = {0x89, 0xE5};
    static const uint8_t pat_movbp2[2] = {0x8B, 0xEC};
    static const uint8_t pat_subsp[2] = {0x83, 0xEC};
    static const uint8_t pat_addsp[2] = {0x83, 0xC4};
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (b == 0xCD && i + 1 < n) {
            uint8_t v = d[i + 1];
            if (v == 0x21 || v == 0x20) score += 12;
            else if (v == 0x10 || v == 0x13 || v == 0x16 || v == 0x17) score += 5;
            else if (v == 0x1A || v == 0x2F) score += 2;
        }
        if (b == 0xB4 && i + 1 < n) {
            uint8_t v = d[i + 1];
            if (v == 0x4C) score += 8;
            else if (v == 0x09 || v == 0x02 || v == 0x3D ||
                     v == 0x3F || v == 0x40) score += 3;
        }
        if (cg_at(d, n, i, pat_prolog1, 3) || cg_at(d, n, i, pat_prolog2, 3))
            score += 8;
        if (cg_at(d, n, i, pat_movbp1, 2) || cg_at(d, n, i, pat_movbp2, 2))
            score += 3;
        if (cg_at(d, n, i, pat_subsp, 2) || cg_at(d, n, i, pat_addsp, 2))
            score += 2;
        if ((b == 0xF3 || b == 0xF2) && i + 1 < n) {
            uint8_t v = d[i + 1];
            if (v == 0xA4 || v == 0xA5 || v == 0xAA || v == 0xAB ||
                v == 0xAC || v == 0xAD || v == 0xAE || v == 0xAF)
                score += 4;
        }
        if (b >= 0xD8 && b <= 0xDF && i + 1 < n) {
            uint8_t m = d[i + 1];
            if (m == 0xE0 || m == 0xE1 || m == 0xE2 || m == 0xE3 ||
                m == 0xE4 || m == 0xE5 || m == 0xE8 || m == 0xE9 ||
                m == 0xEA || m == 0xEB || m == 0xEC || m == 0xED ||
                m == 0xEE || m == 0xF0 || m == 0xF1 || m == 0xF2 ||
                m == 0xF3 || m == 0xF4 || m == 0xF6 || m == 0xF7 ||
                m == 0xF8 || m == 0xF9 || m == 0xFA || m == 0xFB ||
                m == 0xFC || m == 0xFD || m == 0xC0 || m == 0xC1 ||
                m == 0xC8 || m == 0xC9 || m == 0xD0 || m == 0xD8 ||
                m == 0xD9)
                score += 2;
            else if ((m & 0xC0u) == 0xC0u)
                score += 1;
            else
                score += 1;
        }
    }
    if (instr_out) *instr_out = cnt;
    if (fail_out) *fail_out = fail;
    return score;
}

// CP/M-65 の .COM（再配置できる 6502 の実行ファイル）の頭か。
//   0     : 使うゼロページのバイト数
//   1     : 必要な TPA のページ数（ファイル全体がこのページ数に収まる）
//   2..3  : 再配置表の位置（ファイルの先頭から。ここからコードとデータの後）
//   4..6  : 4C 00 00（BDOS を呼ぶ JMP。読み込むときに 5..6 を書き換える）
//   7..   : 6502 のコード（入口）
// 再配置表は 4 ビットずつ並び、0x0F で終わる（elftocpm65 / cpm65 の relocate.S）。
static bool cg_cpm65_relocs(const uint8_t *d, uint32_t n, uint32_t rel) {
    uint32_t p = rel;
    for (int stream = 0; stream < 2; stream++) {
        bool done = false;
        while (p < n) {
            uint8_t b = d[p++];
            if ((b >> 4) == 0x0Fu || (b & 0x0Fu) == 0x0Fu) {
                done = true;
                break;
            }
        }
        if (!done) return false;
    }
    return true;
}

static bool cg_is_cpm65(const uint8_t *d, uint32_t n) {
    if (n < 10u) return false;
    if (d[4] != 0x4C || d[5] != 0x00 || d[6] != 0x00) return false;
    uint32_t pages = d[1];
    uint32_t rel = (uint32_t)d[2] | ((uint32_t)d[3] << 8);
    if (pages == 0u || rel < 8u || rel >= n) return false;
    if (rel > pages * 256u) return false;
    if (cg6502_len(d[7]) == 0) return false;
    return cg_cpm65_relocs(d, n, rel);
}

// CP/M-80 の .COM は 0x0100 から始まり、先頭が 3 バイトの JP（C3）であることが多い。
// DOS の .COM が C3 で始まるのは RET だけなので、飛び先が TPA の中にあり、
// 近くに DOS の INT 21h/20h が無ければ CP/M-80 とみなす。8080 のコードも
// Z80 の器でそのまま動くため、Z80 として扱う。
static bool cg_is_cpm80(const uint8_t *d, uint32_t n) {
    if (n < 4u || d[0] != 0xC3u) return false;
    const uint32_t target = (uint32_t)d[1] | ((uint32_t)d[2] << 8);
    if (target < 0x0100u || target >= 0x0100u + n) return false;
    // DOS の呼び出しは「MOV AH,imm …; INT 21h / 20h」（8 バイト以内に B4）で見る。
    // CD 21 だけで見ると、Z80 の CALL xx21h（CD 21 xx）を DOS と取り違えて x86 として走らせ、
    // 先頭の C3（x86 の RET）ですぐ終わっていた（2026-12-18、sgcc の意地悪テスト a07b）
    const uint32_t lim = n < 256u ? n : 256u;
    for (uint32_t i = 0; i + 1u < lim; i++) {
        if (d[i] != 0xCDu || (d[i + 1u] != 0x20u && d[i + 1u] != 0x21u))
            continue;
        for (uint32_t k = (i > 8u) ? (i - 8u) : 0u; (k + 1u) < i; k++)
            if (d[k] == 0xB4u) return false;
    }
    return true;
}

static int cg_score_z80(const uint8_t *d, uint32_t n) {
    int score = 0;
    uint32_t limit = n < 4096u ? n : 4096u;
    for (uint32_t i = 0; i < limit; i++) {
        const uint8_t op = d[i];
        if (op == 0xEDu && i + 1u < limit) {
            const uint8_t op2 = d[i + 1u];
            if ((op2 >= 0x40u && op2 <= 0x7Fu) ||
                (op2 >= 0xA0u && op2 <= 0xBBu)) {
                score += 4;
                i++;
            }
        } else if ((op == 0xDDu || op == 0xFDu) && i + 1u < limit) {
            const uint8_t op2 = d[i + 1u];
            if (op2 != 0xDDu && op2 != 0xFDu && op2 != 0xEDu) {
                score += 3;
                i++;
            }
        } else if (op == 0xCBu && i + 1u < limit) {
            score += 1;
            i++;
        } else if (op == 0x08u || op == 0x10u || op == 0x18u ||
                   op == 0x20u || op == 0x28u || op == 0x30u ||
                   op == 0x38u || op == 0xD9u) {
            score += 2;
        }
    }
    return score;
}


static uint16_t cg_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static uint32_t cg_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// OS-9/68K のモジュール（先頭 4AFC、標準ヘッダ 0x48 バイト、プログラム/オブジェクト）。
static bool cg_is_os9_68k(const uint8_t *d, uint32_t n) {
    if (n < 0x48u || cg_be16(d) != 0x4AFCu) return false;
    if (d[0x12] != 1u || d[0x13] != 1u) return false; // Prgm / Objct
    const uint32_t size = cg_be32(d + 4u);
    if (size < 0x48u || size > n) return false;
    uint16_t x = 0u;
    for (uint32_t i = 0u; i < 0x30u; i += 2u) x ^= cg_be16(d + i);
    if (x != 0xFFFFu) return false; // ヘッダのパリティ
    return true;
}

// CP/M-68K のコマンドファイル（先頭 601A/601B、28 または 36 バイトの頭）。
static bool cg_is_cpm68k(const uint8_t *d, uint32_t n) {
    if (n < 28u) return false;
    const uint16_t magic = cg_be16(d);
    if (magic != 0x601Au && magic != 0x601Bu) return false;
    const uint32_t text = cg_be32(d + 2u), data = cg_be32(d + 6u);
    const uint32_t bss = cg_be32(d + 10u), sym = cg_be32(d + 14u);
    const uint32_t start = cg_be32(d + 22u);
    const uint16_t rel = cg_be16(d + 26u);
    const uint32_t hdr = (magic == 0x601Au) ? 28u : 36u;
    if (data > 0x1000000u || bss > 0x1000000u || sym > 0x1000000u)
        return false;
    if (text == 0u || text > 0x1000000u || (text & 1u) || (data & 1u))
        return false;
    if ((start & 1u) || (start != 0u && (start < 0x100u || start > 0x1000000u)))
        return false;
    const uint64_t need = (uint64_t)hdr + text + data + sym;
    if (need > n) return false;
    if (rel == 0u) {
        // 再配置の語がテキストとデータの語数ぶん並ぶ
        if (need + (uint64_t)text + data > n) return false;
    }
    return true;
}

// Human68k の .X 実行ファイル（先頭 4855、64 バイトのヘッダ）。
static bool cg_is_human68k_x(const uint8_t *d, uint32_t n) {
    if (n < 0x40u || cg_be16(d) != 0x4855u) return false;
    if (d[3] > 2u) return false; // loadMode 0..2
    const uint32_t base = cg_be32(d + 4u);
    const uint32_t entry = cg_be32(d + 8u);
    const uint32_t text = cg_be32(d + 12u), data = cg_be32(d + 16u);
    const uint32_t bss = cg_be32(d + 20u), rel = cg_be32(d + 24u);
    const uint32_t sym = cg_be32(d + 28u);
    if (text == 0u || text > 0x1000000u || (text & 1u)) return false;
    if (data > 0x1000000u || bss > 0x1000000u || rel > 0x1000000u ||
        sym > 0x1000000u)
        return false;
    if ((base & 1u) || (entry & 1u) || entry < base) return false;
    if (entry >= base + text + data) return false;
    if ((uint64_t)0x40u + text + data + rel > n) return false;
    return true;
}

// sgcc --target=68000 のフラットイメージ（0x0000 の固定ベクタ表）。
static bool cg_is_sgcc_68k(const uint8_t *d, uint32_t n) {
    if (n < 0x100u) return false;
    const uint32_t ssp = cg_be32(d);
    const uint32_t pc = cg_be32(d + 4u);
    const uint32_t trap = cg_be32(d + 0xBCu);
    if ((ssp & 1u) || (pc & 1u) || (trap & 1u)) return false;
    if (ssp < 0x100u || ssp > 0x1000000u) return false;
    if (pc < 0x100u || pc >= n || pc >= ssp) return false;
    if (trap < 0x100u || trap >= n || trap >= ssp) return false;
    return true;
}

int cpu_guess_binary(const uint8_t *data, uint32_t len) {
    if (!data || len < 2u) return CPU_GUESS_UNKNOWN;
    if (cg_is_os9_68k(data, len)) return CPU_GUESS_68000;
    if (cg_is_cpm68k(data, len)) return CPU_GUESS_68000;
    if (cg_is_human68k_x(data, len)) return CPU_GUESS_68000;
    if (cg_is_cpm65(data, len)) return CPU_GUESS_6502;
    if (cg_is_cpm80(data, len)) return CPU_GUESS_Z80;
    if (cg_is_sgcc_68k(data, len)) return CPU_GUESS_68000;
    int s6502 = cg_score6502(data, len, NULL);
    int s86 = cg_score86(data, len, NULL, NULL);
    int s_z80 = cg_score_z80(data, len);
    if (s_z80 >= 6 && s_z80 > s6502 && s86 < 20) return CPU_GUESS_Z80;
    if (s86 > s6502 && s86 >= 3) return CPU_GUESS_X86;
    if (s6502 > s86 && s6502 >= 2) return CPU_GUESS_6502;
    if (s6502 == s86 && s6502 >= 4) return CPU_GUESS_6502;
    return CPU_GUESS_UNKNOWN;
}

// 順番は cpu_guess_binary と同じ（68000 の 4 形式は印で決まる）
const char *cpu_guess_format(const uint8_t *data, uint32_t len) {
    switch (cpu_guess_binary(data, len)) {
    case CPU_GUESS_X86:
        return "x86 DOS";
    case CPU_GUESS_6502:
        return (cg_is_cpm65(data, len) ? "6502 CP/M-65" : "6502");
    case CPU_GUESS_Z80:
        return "Z80 CP/M-80";
    case CPU_GUESS_68000:
        if (cg_is_os9_68k(data, len)) return "68000 OS-9";
        if (cg_is_cpm68k(data, len)) return "68000 CP/M-68K";
        if (cg_is_human68k_x(data, len)) return "68000 Human68k";
        return "68000 flat";
    default:
        return NULL;
    }
}
