/*
 * value.c - MBF-flavoured numbers and the original FOUT number format
 */
#include "sgbasic/vm.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * MS 6502 BASIC with ADDPRC=1 keeps a 32-bit binary significand.  We use
 * IEEE doubles internally, but round every stored/resulting number to the
 * same 32 significant bits and print the original nine decimal digits.
 */
#define MBF_MAX 1.7014118346046923e38
#define MBF_MIN 2.938735877055719e-39

double num_round(double x) {
    if (((x == 0.0) || isnan(x)))
        return 0.0;
    if ((!isfinite(x)))
        return x;
    double a = fabs(x);
    if ((a < MBF_MIN))
        return ((signbit(x) ? -0.0 : 0.0));
    if ((a > MBF_MAX))
        return x;
    /* Keep 32 significant bits, rounding the guard bit up (as MS ROUND does):
     * on the IEEE bits that is "add 2^20 to the fraction, clear the low 21
     * bits"; a carry out of the fraction bumps the exponent, exactly like the
     * original frexp / floor / ldexp version (which cost three library calls). */
    uint64_t u;
    memcpy((&u), (&x), sizeof u);
    u = (((u + (UINT64_C(1) << 20)) & (~((UINT64_C(1) << 21) - 1u))));
    memcpy((&x), (&u), sizeof x);
    return x;
}

static double check_range(double x) {
    if ((!isfinite(x)))
        return x;
    if ((fabs(x) > MBF_MAX))
        return x;
    return num_round(x);
}

Value value_num(double n) {
    Value v;
    v.num = 0.0;
    v.len = 0;
    v.obj = 0;
    v.s = sg_empty_str;
    v.type = VT_FLOAT;
    v.num = check_range(n);
    return v;
}

Value value_double(double n) {
    Value v;
    v.num = 0.0;
    v.len = 0;
    v.obj = 0;
    v.s = sg_empty_str;
    v.type = VT_DOUBLE;
    v.num = n;
    return v;
}

Value value_int(int n) {
    Value v = value_num((double)n);
    v.type = VT_INT;
    return v;
}

Value value_empty(void) {
    Value v;
    v.num = 0.0;
    v.len = 0;
    v.obj = 0;
    v.s = sg_empty_str;
    v.type = VT_EMPTY;
    return v;
}

Value value_null(void) {
    Value v;
    v.num = 0.0;
    v.len = 0;
    v.obj = 0;
    v.s = sg_empty_str;
    v.type = VT_NULL;
    return v;
}

Value value_object(int handle) {
    Value v;
    v.num = 0.0;
    v.len = 0;
    v.obj = 0;
    v.s = sg_empty_str;
    v.type = VT_OBJECT;
    v.obj = handle;
    return v;
}

Value value_str(const char *s, int len) {
    Value v;
    v.num = 0.0;
    v.obj = 0;
    v.type = VT_STRING;
    if ((len < 0))
        len = 0;
    if ((len > BASIC_MAX_STR))
        len = BASIC_MAX_STR;
    if ((len == 0)) {
        v.s = sg_empty_str;
        v.len = 0;
        return v;
    }
    char *p = sg_str_new(len);
    if ((!p)) { /* out of memory: an empty string rather than a crash */
        v.s = sg_empty_str;
        v.len = 0;
        return v;
    }
    if (s)
        memcpy(p, s, (size_t)len);
    else
        memset(p, 0, (size_t)len);
    p[len] = 0;
    v.s = p;
    v.len = len;
    return v;
}

Value value_str_cstr(const char *s) {
    return value_str(s, (s ? (int)strlen(s) : 0));
}

Value value_copy(const Value *v) {
    return (*v);
}

bool value_truth(const Value *v) {
    if ((v->type == VT_EMPTY))
        return false;
    if ((v->type == VT_NULL))
        return false;
    if ((v->type == VT_OBJECT))
        return ((v->obj != 0));
    return (((v->type != VT_STRING) && (v->num != 0.0)));
}

void value_to_int16(VM *vm, const Value *v, int16_t *out) {
    if ((((v->type == VT_STRING) || (v->type == VT_NULL)) ||
         (v->type == VT_OBJECT)))
        vm_error(vm, ERR_TM);
    double t = trunc(v->num);
    if (((t < -32768.0) || (t > 32767.0)))
        vm_error(vm, ERR_FC);
    *out = (int16_t)t;
}

/*
 * Convert a number to the exact textual form used by FOUT:
 *   - positive numbers begin with a space, negative with '-'
 *   - nine significant digits
 *   - no leading zero before the decimal point (".5")
 *   - scientific notation outside [.01, 1e9), e.g. "1E+09"
 *   - trailing fractional zeroes removed
 */
static void format_sig(double x, int sig, char out[static 64]) {
    char digits[24];
    char sign = ' ';
    size_t o = 0;

    if ((x == 0.0)) {
        strcpy(out, " 0");
        return;
    }
    if (signbit(x)) {
        sign = '-';
        x = (-x);
    }

    /*
     * The original FOUT scales the number into a fixed-point integer,
     * adds 0.5 and truncates.  Doing the same in decimal gives the same
     * half-up rounding without depending on printf's ties-to-even.
     */
    int e = (int)floor(log10(x));
    double scale = pow(10.0, ((sig - 1) - e));
    double scaled = ((x * scale));
    if ((scaled >= pow(10.0, sig))) {
        scaled /= 10.0;
        e++;
    } else if ((scaled < pow(10.0, (sig - 1)))) {
        scaled *= 10.0;
        e--;
    }
    double q = floor((scaled + 0.5));
    if ((q >= pow(10.0, sig))) {
        q = pow(10.0, (sig - 1));
        e++;
    }
    /* the digits by hand: the firmware's printf writes a float over 1e9
     * with an exponent, so "%.0f" of a 16-digit DOUBLE came out as
     * "1.000000e+15" (sgnano, 2026-11-01; q < 10^sig <= 10^16 fits) */
    {
        unsigned long long iq = (unsigned long long)q;
        for (int i = (sig - 1); (i >= 0); (i--)) {
            digits[i] = (char)('0' + (int)(iq % 10u));
            iq /= 10u;
        }
        digits[sig] = 0;
    }

    int nd = sig;
    while (((nd > 1) && (digits[(nd - 1)] == '0')))
        nd--;

    out[(o++)] = sign;

    if (((e >= -2) && (e <= 8))) {
        if ((e >= 0)) {
            int ip = ((e + 1));
            for (int i = 0; (i < ip); (i++))
                out[(o++)] = (((i < nd) ? digits[i] : '0'));
            if ((nd > ip)) {
                int fe = nd;
                while (((fe > ip) && (digits[(fe - 1)] == '0')))
                    fe--;
                if ((fe > ip)) {
                    out[(o++)] = '.';
                    for (int i = ip; (i < fe); (i++))
                        out[(o++)] = digits[i];
                }
            }
        } else {
            out[(o++)] = '.';
            for (int i = 0; (i < ((-e) - 1)); (i++))
                out[(o++)] = '0';
            int fe = nd;
            while (((fe > 1) && (digits[(fe - 1)] == '0')))
                fe--;
            for (int i = 0; (i < fe); (i++))
                out[(o++)] = digits[i];
        }
    } else {
        out[(o++)] = digits[0];
        int fe = nd;
        while (((fe > 1) && (digits[(fe - 1)] == '0')))
            fe--;
        if ((fe > 1)) {
            out[(o++)] = '.';
            for (int i = 1; (i < fe); (i++))
                out[(o++)] = digits[i];
        }
        snprintf((out + o), (64 - o), "E%+03d", e);
        o += strlen((out + o));
    }
    out[o] = 0;
}

void num_format(double x, char out[static 64]) {
    format_sig(num_round(x), 7, out);
}

void num_format_value(const Value *v, char out[static 64]) {
    if ((v->type == VT_NULL)) {
        snprintf(out, 64, "Null");
        return;
    }
    if (((v->type == VT_EMPTY) || (v->type == VT_VARIANT))) {
        snprintf(out, 64, " 0");
        return;
    }
    if ((v->type == VT_OBJECT)) {
        snprintf(out, 64, "Object");
        return;
    }
    if ((v->type == VT_DOUBLE))
        format_sig(v->num, 16, out);
    else if ((v->type == VT_INT))
        format_sig((double)v->num, 7, out);
    else
        format_sig(num_round(v->num), 7, out);
}

/*
 * VAL scans a numeric prefix in the same permissive way as FIN: leading
 * spaces, optional sign, digits and a decimal point, optional E exponent.
 * Junk after the number is simply ignored.
 */
void val_parse_string(const char *s, int len, double *out) {
    char buf[320];
    size_t n = 0;
    int i = 0;
    bool seen_digit = false;

    while (((i < len) && ((s[i] == ' ') || (s[i] == '\t'))))
        i++;
    if (((i < len) && ((s[i] == '+') || (s[i] == '-')))) {
        if ((n < (sizeof(buf) - 1)))
            buf[(n++)] = s[i];
        i++;
    }
    while (((i < len) && isdigit((unsigned char)s[i]))) {
        if ((n < (sizeof(buf) - 1)))
            buf[(n++)] = s[i];
        seen_digit = true;
        i++;
    }
    if (((i < len) && (s[i] == '.'))) {
        if ((n < (sizeof(buf) - 1)))
            buf[(n++)] = '.';
        i++;
        while (((i < len) && isdigit((unsigned char)s[i]))) {
            if ((n < (sizeof(buf) - 1)))
                buf[(n++)] = s[i];
            seen_digit = true;
            i++;
        }
    }
    int epos = i;
    while (((epos < len) && (s[epos] == ' ')))
        epos++;
    if (((seen_digit && (epos < len)) &&
         ((s[epos] == 'E') || (s[epos] == 'e')))) {
        char exp[16];
        size_t en = 0;
        i = ((epos + 1));
        while (((i < len) && (s[i] == ' ')))
            i++;
        if (((i < len) && ((s[i] == '+') || (s[i] == '-'))))
            exp[(en++)] = s[(i++)];
        while (((i < len) && (s[i] == ' ')))
            i++;
        int digs = 0;
        while (((i < len) && isdigit((unsigned char)s[i]))) {
            if ((en < (sizeof(exp) - 1)))
                exp[(en++)] = s[i];
            digs++;
            i++;
        }
        if ((digs > 0)) {
            exp[en] = 0;
            if ((n < (sizeof(buf) - 1)))
                buf[(n++)] = 'E';
            for (size_t k = 0; ((k < en) && (n < (sizeof(buf) - 1))); (k++))
                buf[(n++)] = exp[k];
        }
    }
    buf[n] = 0;

    if ((!seen_digit)) {
        *out = 0.0;
        return;
    }
    *out = num_round(strtod(buf, NULL));
}

const char *error_short(int code) {
    switch (code) {
    case ERR_NF:
        return "NF";
    case ERR_SN:
        return "SN";
    case ERR_RG:
        return "RG";
    case ERR_OD:
        return "OD";
    case ERR_FC:
        return "FC";
    case ERR_OV:
        return "OV";
    case ERR_OM:
        return "OM";
    case ERR_US:
        return "US";
    case ERR_BS:
        return "BS";
    case ERR_DD:
        return "DD";
    case ERR_DV0:
        return "/0";
    case ERR_ID:
        return "ID";
    case ERR_TM:
        return "TM";
    case ERR_LS:
        return "LS";
    case ERR_ST:
        return "ST";
    case ERR_CN:
        return "CN";
    case ERR_UF:
        return "UF";
    case ERR_WH:
        return "WH";
    case ERR_WE:
        return "WE";
    case ERR_UL:
        return "UL";
    case ERR_NR:
        return "NR";
    case ERR_RW:
        return "RW";
    default:
        return "??";
    }
}

const char *error_long(int code) {
    switch (code) {
    case ERR_NF:
        return "NEXT WITHOUT FOR";
    case ERR_SN:
        return "SYNTAX";
    case ERR_RG:
        return "RETURN WITHOUT GOSUB";
    case ERR_OD:
        return "OUT OF DATA";
    case ERR_FC:
        return "ILLEGAL QUANTITY";
    case ERR_OV:
        return "OVERFLOW";
    case ERR_OM:
        return "OUT OF MEMORY";
    case ERR_US:
        return "UNDEF'D STATEMENT";
    case ERR_BS:
        return "BAD SUBSCRIPT";
    case ERR_DD:
        return "REDIM'D ARRAY";
    case ERR_DV0:
        return "DIVISION BY ZERO";
    case ERR_ID:
        return "ILLEGAL DIRECT";
    case ERR_TM:
        return "TYPE MISMATCH";
    case ERR_LS:
        return "STRING TOO LONG";
    case ERR_ST:
        return "FORMULA TOO COMPLEX";
    case ERR_CN:
        return "CAN'T CONTINUE";
    case ERR_UF:
        return "UNDEF'D FUNCTION";
    case ERR_WH:
        return "WHILE WITHOUT WEND";
    case ERR_WE:
        return "WEND WITHOUT WHILE";
    case ERR_UL:
        return "UNDEFINED LINE";
    case ERR_NR:
        return "NO RESUME";
    case ERR_RW:
        return "RESUME WITHOUT ERROR";
    default:
        return "UNKNOWN ERROR";
    }
}
