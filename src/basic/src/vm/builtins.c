/*
 * builtins.c - register VM built-in functions
 *
 * Arguments are already evaluated into the VM register file.  This file
 * contains only value semantics; expression parsing belongs to the compiler.
 */
#include "sgbasic/vm.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------- MBF conversion */

typedef struct {
    uint8_t mantissa[3];
    uint8_t exponent;
} MbfSingle;
typedef struct {
    uint8_t mantissa[7];
    uint8_t exponent;
} MbfDouble;

static float mbf_to_single(MbfSingle m) {
    if ((m.exponent == 0))
        return 0.0f;
    uint8_t sign = ((m.mantissa[2] & 0x80));
    uint32_t mant = (((((uint32_t)(m.mantissa[2] | 0x80) << 16) |
                       ((uint32_t)m.mantissa[1] << 8)) |
                      m.mantissa[0]));
    int exp = (((((int)m.exponent - 128) - 1) + 127));
    if (((exp < 0) || (exp > 254)))
        return 0.0f;
    uint32_t bits = (((((uint32_t)sign << 24) | ((uint32_t)exp << 23)) |
                      (mant & 0x7FFFFFu)));
    float f;
    memcpy((&f), (&bits), sizeof(f));
    return f;
}

static double mbf_to_double(MbfDouble m) {
    if ((m.exponent == 0))
        return 0.0;
    uint8_t sign = ((m.mantissa[6] & 0x80));
    uint64_t mant = 0;
    for (int i = 6; (i >= 0); (i--))
        mant = (((mant << 8) |
                 ((i == 6) ? (m.mantissa[i] | 0x80) : m.mantissa[i])));
    int exp = (((((int)m.exponent - 128) - 1) + 1023));
    if ((exp > 2046)) /* exp >= 895: the MBF exponent is 1..255 */
        return 0.0;
    uint64_t bits = (((((uint64_t)sign << 56) | ((uint64_t)exp << 52)) |
                      ((mant >> 3) & 0x000FFFFFFFFFFFFFull)));
    double d;
    memcpy((&d), (&bits), sizeof(d));
    return d;
}

static MbfSingle single_to_mbf(float f) {
    MbfSingle m = {{0}, 0};
    if ((f == 0.0f))
        return m;
    uint32_t bits;
    memcpy((&bits), (&f), sizeof(bits));
    uint8_t sign = (((bits >> 31) & 1));
    int exp = (((((int)((bits >> 23) & 0xFF) - 127) + 128) + 1));
    uint32_t mant = (((bits & 0x7FFFFF) | 0x800000));
    if ((exp < 0))
        return m;
    if ((exp > 255))
        exp = 255;
    m.exponent = (uint8_t)exp;
    m.mantissa[0] = (uint8_t)(mant & 0xFF);
    m.mantissa[1] = (uint8_t)((mant >> 8) & 0xFF);
    m.mantissa[2] = (uint8_t)(((mant >> 16) & 0x7F) | (sign << 7));
    return m;
}

static MbfDouble double_to_mbf(double d) {
    MbfDouble m = {{0}, 0};
    if ((d == 0.0))
        return m;
    uint64_t bits;
    memcpy((&bits), (&d), sizeof(bits));
    uint8_t sign = (((bits >> 63) & 1));
    int exp = (((((int)((bits >> 52) & 0x7FF) - 1023) + 128) + 1));
    uint64_t mant = (((bits & 0x000FFFFFFFFFFFFFull) | 0x0010000000000000ull));
    if ((exp < 0))
        return m;
    if ((exp > 255))
        exp = 255;
    m.exponent = (uint8_t)exp;
    mant <<= 3;
    for (int i = 0; (i < 7); (i++)) {
        if ((i == 6))
            m.mantissa[i] = (uint8_t)(((mant >> (i * 8)) & 0x7F) | (sign << 7));
        else
            m.mantissa[i] = (uint8_t)((mant >> (i * 8)) & 0xFF);
    }
    return m;
}

static Value mbf_from_string(VM *vm, const Value *v, VarType type) {
    if ((v->type != VT_STRING))
        vm_error(vm, ERR_TM);
    if ((type == VT_INT)) {
        if ((v->len < 2))
            vm_error(vm, ERR_FC);
        uint16_t u = (uint16_t)((uint8_t)v->s[0] | ((uint8_t)v->s[1] << 8));
        return value_int((int16_t)u);
    }
    if ((type == VT_FLOAT)) {
        if ((v->len < 4))
            vm_error(vm, ERR_FC);
        MbfSingle m;
        memcpy(m.mantissa, v->s, 3);
        m.exponent = (uint8_t)v->s[3];
        return value_num(mbf_to_single(m));
    }
    if ((v->len < 8))
        vm_error(vm, ERR_FC);
    MbfDouble m;
    memcpy(m.mantissa, v->s, 7);
    m.exponent = (uint8_t)v->s[7];
    return value_double(mbf_to_double(m));
}

static Value mbf_to_string(VM *vm, const Value *v, VarType type) {
    if (((v->type == VT_STRING) || (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((type == VT_INT)) {
        int16_t i;
        value_to_int16(vm, v, (&i));
        uint16_t u = (uint16_t)i;
        const char s[2] = {(char)(u & 0xFF), (char)(u >> 8)};
        return value_str(s, 2);
    }
    if ((type == VT_FLOAT)) {
        MbfSingle m = single_to_mbf((float)v->num);
        char s[4];
        memcpy(s, m.mantissa, 3);
        s[3] = (char)m.exponent;
        return value_str(s, 4);
    }
    MbfDouble m = double_to_mbf(v->num);
    char s[8];
    memcpy(s, m.mantissa, 7);
    s[7] = (char)m.exponent;
    return value_str(s, 8);
}

/* ------------------------------------------------------------- helpers */

static void req_string(VM *vm, const Value *v) {
    if (((v->type != VT_STRING) && (v->type != VT_EMPTY)))
        vm_error(vm, ERR_TM);
}

static void req_num(VM *vm, const Value *v) {
    if ((((v->type == VT_STRING) || (v->type == VT_NULL)) ||
         (v->type == VT_OBJECT)))
        vm_error(vm, ERR_TM);
}

static int arg_byte(VM *vm, const Value *v) {
    req_num(vm, v);
    double d = trunc(v->num);
    if (((d < 0.0) || (d > 255.0)))
        vm_error(vm, ERR_FC);
    return (int)d;
}

static Value mknum(VM *vm, double x) {
    if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
        vm_error(vm, ERR_OV);
    return value_num(x);
}

static Value mknumeric(VM *vm, double x) {
    if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
        vm_error(vm, ERR_OV);
    return value_num(x);
}

static Value eval_extended(VM *vm, BuiltinId id, const Value *args, int argc) {
    if ((((id == BI_CVI) || (id == BI_CVS)) || (id == BI_CVD)))
        return mbf_from_string(vm, (&args[0]),
                               ((id == BI_CVI)
                                    ? VT_INT
                                    : ((id == BI_CVS) ? VT_FLOAT : VT_DOUBLE)));
    if ((((id == BI_MKI) || (id == BI_MKS)) || (id == BI_MKD)))
        return mbf_to_string(vm, (&args[0]),
                             ((id == BI_MKI)
                                  ? VT_INT
                                  : ((id == BI_MKS) ? VT_FLOAT : VT_DOUBLE)));
    if ((id == BI_INPUTS)) {
        req_num(vm, (&args[0]));
        int n = (int)trunc(args[0].num);
        if (((n < 0) || (n > BASIC_MAX_STR)))
            vm_error(vm, ERR_FC);
        char buf[BASIC_MAX_STR + 1] = {0};
        int got = 0;
        while ((got < n)) {
            int ch = vm_getkey(vm);
            if ((ch < 0))
                break;
            buf[(got++)] = (char)ch;
        }
        return value_str(buf, got);
    }

    req_num(vm, (&args[0]));
    int n = (int)trunc(args[0].num);
    if (((n < 1) || (n > BASIC_MAX_FILES)))
        vm_error(vm, ERR_FC);
    BasicFile *f = (&vm->files[(n - 1)]);
    if ((!f->open))
        vm_error(vm, ERR_FC);
    if ((f->mode != 0)) {
        if ((id == BI_LOC))
            return value_num(
                (double)vm->target->file_tell(vm->target->ctx, f->fp));
        long size = vm->target->file_size(vm->target->ctx, f->fp);
        if ((id == BI_LOF))
            return value_num((double)size);
        int ch = vm->target->file_getc(vm->target->ctx, f->fp);
        if ((ch < 0))
            return value_int(-1);
        vm->target->file_seek(vm->target->ctx, f->fp, -1, SEEK_CUR);
        return value_int(0);
    }
    if ((id == BI_LOC))
        return value_int((int)f->record);
    if ((id == BI_LOF))
        return value_num((double)vm->target->file_size(vm->target->ctx, f->fp));
    long size = vm->target->file_size(vm->target->ctx, f->fp);
    return value_int(((((f->record - 1) * f->record_len) >= size) ? -1 : 0));
}

// COMMAND$（2026-11-02、PLAN_shell_lang.md 段 5）。sgbasic のプログラムの後ろの語を空白でつないだもの
#ifdef SGB_MULTI_INST
static char *command_lines[SGB_MAX_INST];
void vm_command_line_forget(void) {
    command_lines[sgb_slot()] = NULL;
}
void vm_set_command_line(const char *s) {
    const unsigned slot = sgb_slot();
    if ((!command_lines[slot])) {
        command_lines[slot] = malloc((BASIC_MAX_STR + 1u));
        if ((!command_lines[slot]))
            return;
    }
    snprintf(command_lines[slot], (BASIC_MAX_STR + 1u), "%s", (s ? s : ""));
}
static const char *vm_get_command_line(void) {
    const char *s = command_lines[sgb_slot()];
    return ((s ? s : ""));
}
#else
static char command_line[BASIC_MAX_STR + 1];
void vm_set_command_line(const char *s) {
    snprintf(command_line, sizeof command_line, "%s", (s ? s : ""));
}
static const char *vm_get_command_line(void) {
    return command_line;
}
#endif

Value vm_builtin(VM *vm, BuiltinId id, Value *args, int argc) {
    (void)argc;
    switch (id) {
    case BI_COMMAND:
        return value_str_cstr(vm_get_command_line());
    case BI_ERR:
        return value_int(vm->errcode);
    case BI_ERL:
        return value_num((double)vm->err_line);
    case BI_INKEY: {
        int ch = vm_pollkey(vm);
        if ((ch < 0))
            return value_str("", 0);
        char c = (char)ch;
        return value_str((&c), 1);
    }
    case BI_DATE:
    case BI_TIME:
    case BI_TIMER: {
        int year, month, day, hour, min, sec;
        vm->target->local_time(vm->target->ctx, (&year), (&month), (&day),
                               (&hour), (&min), (&sec));
        if ((id == BI_DATE)) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%02d-%02d-%04d", month, day, year);
            return value_str_cstr(buf);
        }
        if ((id == BI_TIME)) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hour, min, sec);
            return value_str_cstr(buf);
        }
        return value_num((double)(((hour * 3600) + (min * 60)) + sec));
    }
    case BI_CSRLIN:
        return value_num(1.0);
    case BI_LPOS:
        return value_num(0.0);
    case BI_ENVIRONS: {
        req_string(vm, (&args[0]));
        char name[BASIC_MAX_STR + 1];
        int n = (((args[0].len < BASIC_MAX_STR) ? args[0].len : BASIC_MAX_STR));
        memcpy(name, args[0].s, (size_t)n);
        name[n] = 0;
        const char *v = vm->target->getenv(vm->target->ctx, name);
        return value_str_cstr((v ? v : ""));
    }
    case BI_INP:
    case BI_STICK:
    case BI_STRIG:
    case BI_PEN:
        req_num(vm, (&args[0]));
        return value_num(0.0);
    case BI_VARTYPE: {
        VarType t = args[0].type;
        int n = (((t == VT_EMPTY)
                      ? 0
                      : ((t == VT_NULL)
                             ? 1
                             : ((t == VT_INT)
                                    ? 2
                                    : ((t == VT_FLOAT)
                                           ? 4
                                           : ((t == VT_DOUBLE)
                                                  ? 5
                                                  : ((t == VT_STRING)
                                                         ? 8
                                                         : ((t == VT_OBJECT)
                                                                ? 9
                                                                : 12))))))));
        return value_int(n);
    }
    case BI_ISEMPTY:
        return value_int(((args[0].type == VT_EMPTY) ? -1 : 0));
    case BI_ISNULL:
        return value_int(((args[0].type == VT_NULL) ? -1 : 0));
    case BI_TYPENAME: {
        if ((args[0].type == VT_OBJECT)) {
            if ((args[0].obj == 0))
                return value_str_cstr("Nothing");
            int tid = vm_object_type(vm, args[0].obj);
            return value_str_cstr(vm_type_name(vm, tid));
        }
        const char *s =
            (((args[0].type == VT_EMPTY)
                  ? "Empty"
                  : ((args[0].type == VT_NULL)
                         ? "Null"
                         : ((args[0].type == VT_INT)
                                ? "Integer"
                                : ((args[0].type == VT_FLOAT)
                                       ? "Single"
                                       : ((args[0].type == VT_DOUBLE)
                                              ? "Double"
                                              : ((args[0].type == VT_STRING)
                                                     ? "String"
                                                     : "Variant")))))));
        return value_str_cstr(s);
    }
    case BI_CVAR:
        return args[0];
    case BI_RGB: {
        req_num(vm, (&args[0]));
        req_num(vm, (&args[1]));
        req_num(vm, (&args[2]));
        unsigned r = (unsigned)arg_byte(vm, (&args[0]));
        unsigned g = (unsigned)arg_byte(vm, (&args[1]));
        unsigned b = (unsigned)arg_byte(vm, (&args[2]));
        if ((!vm->target->rgb))
            return value_num(0.0);
        return value_num((double)vm->target->rgb(vm->target->ctx, r, g, b));
    }
    default:
        break;
    }

    if (((((((((((id == BI_CVI) || (id == BI_CVS)) || (id == BI_CVD)) ||
               (id == BI_MKI)) ||
              (id == BI_MKS)) ||
             (id == BI_MKD)) ||
            (id == BI_INPUTS)) ||
           (id == BI_EOF)) ||
          (id == BI_LOC)) ||
         (id == BI_LOF)))
        return eval_extended(vm, id, args, argc);

    if (((id == BI_LEFT) || (id == BI_RIGHT))) {
        req_string(vm, (&args[0]));
        int n = arg_byte(vm, (&args[1]));
        if ((n > args[0].len))
            n = args[0].len;
        if ((id == BI_LEFT))
            return value_str(args[0].s, n);
        return value_str(((args[0].s + args[0].len) - n), n);
    }
    if ((id == BI_MID)) {
        req_string(vm, (&args[0]));
        int start = arg_byte(vm, (&args[1]));
        if ((start == 0))
            vm_error(vm, ERR_FC);
        int len = (((argc >= 3) ? arg_byte(vm, (&args[2])) : BASIC_MAX_STR));
        if (((start > args[0].len) || (len == 0)))
            return value_str("", 0);
        int off = ((start - 1));
        int av = ((args[0].len - off));
        if ((len > av))
            len = av;
        return value_str((args[0].s + off), len);
    }
    if ((id == BI_INSTR)) {
        int start = 1;
        int base = 0;
        if ((args[0].type != VT_STRING)) {
            start = arg_byte(vm, (&args[0]));
            if ((start == 0))
                vm_error(vm, ERR_FC);
            base = 1;
        }
        req_string(vm, (&args[base]));
        req_string(vm, (&args[(base + 1)]));
        const Value *s1 = (&args[base]), *s2 = (&args[(base + 1)]);
        if ((s2->len == 0))
            return value_num((double)start);
        if ((start > s1->len))
            return value_num(0);
        for (int i = (start - 1); ((i + s2->len) <= s1->len); (i++))
            if ((memcmp((s1->s + i), s2->s, (size_t)s2->len) == 0))
                return value_num(((double)i + 1));
        return value_num(0);
    }
    if ((id == BI_STRING)) {
        int n = arg_byte(vm, (&args[0]));
        int ch;
        if ((args[1].type == VT_STRING)) {
            if ((args[1].len == 0))
                vm_error(vm, ERR_FC);
            ch = (unsigned char)args[1].s[0];
        } else {
            ch = arg_byte(vm, (&args[1]));
        }
        char buf[BASIC_MAX_STR + 1];
        memset(buf, ch, (size_t)n);
        return value_str(buf, n);
    }

    const Value *av = (&args[0]);
    switch (id) {
    case BI_LEN:
        req_string(vm, av);
        return value_num((double)av->len);
    case BI_STR:
        req_num(vm, av);
        {
            char buf[64];
            num_format_value(av, buf);
            return value_str_cstr(buf);
        }
    case BI_VAL: {
        req_string(vm, av);
        double x;
        val_parse_string(av->s, av->len, (&x));
        if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
            vm_error(vm, ERR_OV);
        return value_num(x);
    }
    case BI_ASC:
        req_string(vm, av);
        if ((av->len == 0))
            vm_error(vm, ERR_FC);
        return value_num((double)(unsigned char)av->s[0]);
    case BI_CHR: {
        int n = arg_byte(vm, av);
        char ch = (char)n;
        return value_str((&ch), 1);
    }
    case BI_SPACE: {
        int n = arg_byte(vm, av);
        char buf[BASIC_MAX_STR + 1];
        memset(buf, ' ', (size_t)n);
        return value_str(buf, n);
    }
    case BI_HEX: {
        int16_t i;
        value_to_int16(vm, av, (&i));
        char buf[16];
        snprintf(buf, sizeof(buf), "%X", (unsigned)(uint16_t)i);
        return value_str_cstr(buf);
    }
    case BI_OCT: {
        int16_t i;
        value_to_int16(vm, av, (&i));
        char buf[16];
        snprintf(buf, sizeof(buf), "%o", (unsigned)(uint16_t)i);
        return value_str_cstr(buf);
    }
    case BI_FRE: {
        long freeb = ((65536L - (long)basic_used_memory(vm)));
        if ((freeb < 0))
            freeb = 0;
        return value_num((double)freeb);
    }
    default:
        break;
    }

    if ((id == BI_POS)) {
        req_num(vm, av);
        return value_num((double)vm->out_col);
    }

    req_num(vm, av);
    double x = av->num;
    switch (id) {
    case BI_SGN:
        return value_num(((x > 0) ? 1.0 : ((x < 0) ? -1.0 : 0.0)));
    case BI_INT:
        return mknum(vm, floor(x));
    case BI_FIX:
        return mknum(vm, trunc(x));
    case BI_CINT: {
        double r = round(x);
        if (((r < -32768.0) || (r > 32767.0)))
            vm_error(vm, ERR_FC);
        return value_int((int)r);
    }
    case BI_CSNG:
        return value_num(x);
    case BI_CDBL:
        return value_double(x);
    case BI_ABS:
        return mknum(vm, fabs(x));
    case BI_USR:
        return value_num(0.0);
    case BI_SQR:
        if ((x < 0))
            vm_error(vm, ERR_FC);
        return mknum(vm, sqrt(x));
    case BI_RND:
        if ((x < 0)) {
            union {
                double d;
                uint32_t u[2];
            } u;
            u.d = fabs(x);
            vm->rnd_state = ((u.u[0] ^ (u.u[1] * 2654435761u)));
        }
        if ((x != 0.0)) {
            vm->rnd_state = (((vm->rnd_state * 1103515245u) + 12345u));
            double r =
                (((double)((vm->rnd_state >> 8) & 0xFFFFFFu) / 16777216.0));
            vm->rnd_last = num_round(r);
        }
        return value_num(vm->rnd_last);
    case BI_LOG:
        if ((x <= 0))
            vm_error(vm, ERR_FC);
        return mknum(vm, log(x));
    case BI_EXP:
        if ((x > 88.722839))
            vm_error(vm, ERR_OV);
        return mknum(vm, exp(x));
    case BI_COS:
        return mknum(vm, cos(x));
    case BI_SIN:
        return mknum(vm, sin(x));
    case BI_TAN:
        return mknum(vm, tan(x));
    case BI_ATN:
        return mknum(vm, atan(x));
    case BI_PEEK: {
        double a = trunc(x);
        if (((a < 0) || (a > 65535)))
            vm_error(vm, ERR_FC);
        return value_num((double)vm->mem[(unsigned)a]);
    }
    default:
        break;
    }
    (void)mknumeric;
    vm_error(vm, ERR_SN);
    return value_num(0);
}
