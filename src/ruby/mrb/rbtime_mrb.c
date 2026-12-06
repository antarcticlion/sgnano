// Time（2026-10-16、ファイルの日時のため）。mruby の中核に Time は無く、mruby-time は newlib の localtime・mktime（と TZ の仕組み）を
// SRAM へ引き込むので、日本時間（+09:00）だけの小さな Time を C で書く。中身は @t（1970 年からの UTC の秒、Integer）と @u（µs）。
// いまの日時は rbm_utc_us()（rbmach.h。時計を合わせていなければ 2026-10-04 12:00 + 起動からの時間）。暦の計算は src/fs/fstime.h。
// 整数は 32 ビットなので 2038-01-19 まで（越えると RangeError）。本体とホスト試験で共通
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/numeric.h>
#include <mruby/string.h>
#include <mruby/variable.h>
#include "rbmach.h"
#include "rbvm_internal.h"
#include "fs/fstime.h"

#define TZ_SEC (FS_TZ_MIN * 60)

#define cls_time (rb_vm_ctx(mrb)->cls_time)

typedef struct {
    int year;
    unsigned mon, day, hour, min, sec, wday, yday;
} tparts_t;

static mrb_value time_new(mrb_state *mrb, int64_t sec, int64_t usec) {
    sec += ((usec / 1000000));
    usec %= 1000000;
    if ((usec < 0)) {
        usec += 1000000;
        sec--;
    }
    if (((sec < MRB_INT_MIN) || (sec > MRB_INT_MAX)))
        mrb_raise(mrb, E_RANGE_ERROR, "time out of range");
    mrb_value o = mrb_obj_new(mrb, cls_time, 0, NULL);
    mrb_iv_set(mrb, o, mrb_intern_lit(mrb, "@t"),
               mrb_int_value(mrb, (mrb_int)sec));
    mrb_iv_set(mrb, o, mrb_intern_lit(mrb, "@u"),
               mrb_int_value(mrb, (mrb_int)usec));
    return o;
}
mrb_value rbtime_mrb_at(mrb_state *mrb, uint32_t utc) {
    return time_new(mrb, utc, 0);
} // ファイルの日時から（rbfile_mrb.c）

static int64_t t_sec(mrb_state *mrb, mrb_value t) {
    const mrb_value v = mrb_iv_get(mrb, t, mrb_intern_lit(mrb, "@t"));
    return ((mrb_integer_p(v) ? mrb_integer(v) : 0));
}
static int64_t t_usec(mrb_state *mrb, mrb_value t) {
    const mrb_value v = mrb_iv_get(mrb, t, mrb_intern_lit(mrb, "@u"));
    return ((mrb_integer_p(v) ? mrb_integer(v) : 0));
}
static bool is_time(mrb_state *mrb, mrb_value v) {
    return mrb_obj_is_kind_of(mrb, v, cls_time);
}

static tparts_t parts(mrb_state *mrb, mrb_value self) {
    const int64_t local = ((t_sec(mrb, self) + TZ_SEC));
    int64_t days = ((local / 86400)), rem = ((local % 86400));
    if ((rem < 0)) {
        rem += 86400;
        days--;
    }
    tparts_t p;
    fs_civil_from_days((int32_t)days, (&p.year), (&p.mon), (&p.day));
    p.hour = (unsigned)(rem / 3600);
    p.min = (unsigned)((rem / 60) % 60);
    p.sec = (unsigned)(rem % 60);
    p.wday = (unsigned)(((days % 7) + 11) % 7); // 1970-01-01 は木曜（4）
    p.yday = (unsigned)((days - fs_days_from_civil(p.year, 1, 1)) + 1);
    return p;
}

// ---- 作る ----
static mrb_value t_s_now(mrb_state *mrb, mrb_value self) {
    const uint64_t u = rbm_utc_us();
    return time_new(mrb, (int64_t)(u / 1000000u), (int64_t)(u % 1000000u));
}

static mrb_value t_s_at(mrb_state *mrb, mrb_value self) {
    mrb_value x;
    mrb_int us = 0;
    mrb_get_args(mrb, "o|i", (&x), (&us));
    if (is_time(mrb, x))
        return time_new(mrb, t_sec(mrb, x), t_usec(mrb, x));
    if (mrb_float_p(x)) {
        const mrb_float f = mrb_float(x);
        const mrb_float fl = ((((f < 0) && ((mrb_float)(int64_t)f != f))
                                   ? ((mrb_float)(int64_t)f - 1)
                                   : (mrb_float)(int64_t)f));
        return time_new(mrb, (int64_t)fl,
                        ((int64_t)(((f - fl) * 1e6) + 0.5) + us));
    }
    return time_new(mrb, mrb_as_int(mrb, x), us);
}

// Time.local(年, 月 = 1, 日 = 1, 時 = 0, 分 = 0, 秒 = 0)（日本時間）。Time.new も、引数があればこれ（無ければ now）
static mrb_value t_s_local(mrb_state *mrb, mrb_value self) {
    mrb_int y, mo = 1, d = 1, h = 0, mi = 0;
    mrb_value sv = mrb_fixnum_value(0);
    mrb_get_args(mrb, "i|iiiio", (&y), (&mo), (&d), (&h), (&mi), (&sv));
    if (((((((((mo < 1) || (mo > 12)) || (d < 1)) || (d > 31)) || (h < 0)) ||
           (h > 24)) ||
          (mi < 0)) ||
         (mi > 59)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "argument out of range");
    const mrb_float sf =
        ((mrb_float_p(sv) ? mrb_float(sv) : (mrb_float)mrb_as_int(mrb, sv)));
    if (((sf < 0) || (sf >= 61)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "argument out of range");
    const int64_t days = fs_days_from_civil((int)y, (unsigned)mo, (unsigned)d);
    const int64_t s = (int64_t)sf;
    return time_new(
        mrb, (((((days * 86400) + (h * 3600)) + (mi * 60)) + s) - TZ_SEC),
        (int64_t)(((sf - (mrb_float)s) * 1e6) + 0.5));
}
static mrb_value t_s_new(mrb_state *mrb, mrb_value self) {
    return ((mrb_get_argc(mrb) ? t_s_local(mrb, self) : t_s_now(mrb, self)));
}

// ---- 読む ----
static mrb_value t_to_i(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)t_sec(mrb, self));
}
static mrb_value t_to_f(mrb_state *mrb, mrb_value self) {
    return mrb_float_value(mrb, ((mrb_float)t_sec(mrb, self) +
                                 ((mrb_float)t_usec(mrb, self) / 1e6)));
}
static mrb_value t_usec_m(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)t_usec(mrb, self));
}
static mrb_value t_year(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, parts(mrb, self).year);
}
static mrb_value t_mon(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).mon);
}
static mrb_value t_day(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).day);
}
static mrb_value t_hour(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).hour);
}
static mrb_value t_min(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).min);
}
static mrb_value t_sec_m(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).sec);
}
static mrb_value t_wday(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).wday);
}
static mrb_value t_yday(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, (mrb_int)parts(mrb, self).yday);
}
static mrb_value t_offset(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(mrb, TZ_SEC);
}
static mrb_value t_zone(mrb_state *mrb, mrb_value self) {
    return mrb_str_new_lit(mrb, "JST");
}
static mrb_value t_false(mrb_state *mrb, mrb_value self) {
    return mrb_false_value();
}
static mrb_value t_self(mrb_state *mrb, mrb_value self) {
    return self;
}

// ---- 計算・比べる ----
static mrb_value t_plus(mrb_state *mrb, mrb_value self) {
    mrb_value x;
    mrb_get_args(mrb, "o", (&x));
    if (is_time(mrb, x))
        mrb_raise(mrb, E_TYPE_ERROR, "time + time?");
    const mrb_float f =
        ((mrb_float_p(x) ? mrb_float(x) : (mrb_float)mrb_as_int(mrb, x)));
    const int64_t whole = (int64_t)f;
    return time_new(
        mrb, (t_sec(mrb, self) + whole),
        (t_usec(mrb, self) + (int64_t)((f - (mrb_float)whole) * 1e6)));
}
static mrb_value t_minus(mrb_state *mrb, mrb_value self) {
    mrb_value x;
    mrb_get_args(mrb, "o", (&x));
    if (is_time(mrb, x)) // 時刻の差は秒（Float）
        return mrb_float_value(
            mrb, ((mrb_float)(t_sec(mrb, self) - t_sec(mrb, x)) +
                  ((mrb_float)(t_usec(mrb, self) - t_usec(mrb, x)) / 1e6)));
    const mrb_float f =
        ((mrb_float_p(x) ? mrb_float(x) : (mrb_float)mrb_as_int(mrb, x)));
    const int64_t whole = (int64_t)f;
    return time_new(
        mrb, (t_sec(mrb, self) - whole),
        (t_usec(mrb, self) - (int64_t)((f - (mrb_float)whole) * 1e6)));
}
static mrb_value t_cmp(mrb_state *mrb, mrb_value self) {
    mrb_value x;
    mrb_get_args(mrb, "o", (&x));
    if ((!is_time(mrb, x)))
        return mrb_nil_value();
    const int64_t a = t_sec(mrb, self), b = t_sec(mrb, x),
                  ua = t_usec(mrb, self), ub = t_usec(mrb, x);
    return mrb_fixnum_value(((a != b)
                                 ? ((a < b) ? -1 : 1)
                                 : ((ua != ub) ? ((ua < ub) ? -1 : 1) : 0)));
}
static mrb_value t_eq(mrb_state *mrb, mrb_value self) {
    mrb_value x;
    mrb_get_args(mrb, "o", (&x));
    return mrb_bool_value(
        ((is_time(mrb, x) && (t_sec(mrb, self) == t_sec(mrb, x))) &&
         (t_usec(mrb, self) == t_usec(mrb, x))));
}
static mrb_value t_hash(mrb_state *mrb, mrb_value self) {
    return mrb_int_value(
        mrb, (mrb_int)(t_sec(mrb, self) ^ (t_usec(mrb, self) << 7)));
}

// ---- 文字にする ----
static const char *const WDAY[7] = {"Sunday",    "Monday",   "Tuesday",
                                    "Wednesday", "Thursday", "Friday",
                                    "Saturday"};
static const char *const MON[12] = {
    "January", "February", "March",     "April",   "May",      "June",
    "July",    "August",   "September", "October", "November", "December"};

// strftime の書式（%Y %C %y %m %d %e %j %H %k %I %l %M %S %L %N %p %P %a %A %b %h %B %u %w %z %Z %s %F %T %D %R %c %x %X %n %t %%）。
// '-' で詰める（%-d）、'^' で大文字に
static mrb_value fmt(mrb_state *mrb, mrb_value self, const char *f,
                     mrb_int fl) {
    const tparts_t p = parts(mrb, self);
    const int64_t usec = t_usec(mrb, self);
    mrb_value out = mrb_str_new_capa(mrb, ((size_t)fl + 16u));
    char b[48];
    for (mrb_int i = 0; (i < fl); (i++)) {
        if (((f[i] != '%') || ((i + 1) >= fl))) {
            mrb_str_cat(mrb, out, (f + i), 1);
            continue;
        }
        bool nopad = false, upper = false;
        for ((i++); ((i < fl) && ((f[i] == '-') || (f[i] == '^'))); (i++)) {
            if ((f[i] == '-'))
                nopad = true;
            else
                upper = true;
        }
        if ((i >= fl))
            break;
        const char c = f[i];
        const char *z = ((nopad ? "%u" : "%02u"));
        b[0] = 0;
        switch (c) {
        case 'Y':
            snprintf(b, sizeof b, "%d", p.year);
            break;
        case 'C':
            snprintf(b, sizeof b, z, (unsigned)(p.year / 100));
            break;
        case 'y':
            snprintf(b, sizeof b, z, (unsigned)(p.year % 100));
            break;
        case 'm':
            snprintf(b, sizeof b, z, p.mon);
            break;
        case 'd':
            snprintf(b, sizeof b, z, p.day);
            break;
        case 'e':
            snprintf(b, sizeof b, (nopad ? "%u" : "%2u"), p.day);
            break;
        case 'j':
            snprintf(b, sizeof b, (nopad ? "%u" : "%03u"), p.yday);
            break;
        case 'H':
            snprintf(b, sizeof b, z, p.hour);
            break;
        case 'k':
            snprintf(b, sizeof b, (nopad ? "%u" : "%2u"), p.hour);
            break;
        case 'I':
            snprintf(b, sizeof b, z, ((p.hour % 12u) ? (p.hour % 12u) : 12u));
            break;
        case 'l':
            snprintf(b, sizeof b, (nopad ? "%u" : "%2u"),
                     ((p.hour % 12u) ? (p.hour % 12u) : 12u));
            break;
        case 'M':
            snprintf(b, sizeof b, z, p.min);
            break;
        case 'S':
            snprintf(b, sizeof b, z, p.sec);
            break;
        case 'L':
            snprintf(b, sizeof b, "%03u", (unsigned)(usec / 1000));
            break;
        case 'N':
            snprintf(b, sizeof b, "%06u000", (unsigned)usec);
            break;
        case 'p':
            snprintf(b, sizeof b, "%s", ((p.hour < 12u) ? "AM" : "PM"));
            break;
        case 'P':
            snprintf(b, sizeof b, "%s", ((p.hour < 12u) ? "am" : "pm"));
            break;
        case 'a':
            snprintf(b, sizeof b, "%.3s", WDAY[p.wday]);
            break;
        case 'A':
            snprintf(b, sizeof b, "%s", WDAY[p.wday]);
            break;
        case 'b':
        case 'h':
            snprintf(b, sizeof b, "%.3s", MON[(p.mon - 1u)]);
            break;
        case 'B':
            snprintf(b, sizeof b, "%s", MON[(p.mon - 1u)]);
            break;
        case 'u':
            snprintf(b, sizeof b, "%u", (p.wday ? p.wday : 7u));
            break;
        case 'w':
            snprintf(b, sizeof b, "%u", p.wday);
            break;
        case 'z':
            snprintf(b, sizeof b, "+%02d%02d", (FS_TZ_MIN / 60),
                     (FS_TZ_MIN % 60));
            break;
        case 'Z':
            snprintf(b, sizeof b, "JST");
            break;
        case 's':
            snprintf(b, sizeof b, "%lld", (long long)t_sec(mrb, self));
            break;
        case 'F':
            snprintf(b, sizeof b, "%d-%02u-%02u", p.year, p.mon, p.day);
            break;
        case 'T':
        case 'X':
            snprintf(b, sizeof b, "%02u:%02u:%02u", p.hour, p.min, p.sec);
            break;
        case 'D':
        case 'x':
            snprintf(b, sizeof b, "%02u/%02u/%02u", p.mon, p.day,
                     (unsigned)(p.year % 100));
            break;
        case 'R':
            snprintf(b, sizeof b, "%02u:%02u", p.hour, p.min);
            break;
        case 'c':
            snprintf(b, sizeof b, "%.3s %.3s %2u %02u:%02u:%02u %d",
                     WDAY[p.wday], MON[(p.mon - 1u)], p.day, p.hour, p.min,
                     p.sec, p.year);
            break;
        case 'n':
            snprintf(b, sizeof b, "\n");
            break;
        case 't':
            snprintf(b, sizeof b, "\t");
            break;
        case '%':
            snprintf(b, sizeof b, "%%");
            break;
        default:
            b[0] = '%';
            b[1] = c;
            b[2] = 0;
            break; // 知らない書式はそのまま
        }
        if (upper)
            for (char *q = b; (*q); (q++))
                if ((((*q) >= 'a') && ((*q) <= 'z')))
                    *q = (char)((*q) - 32);
        mrb_str_cat_cstr(mrb, out, b);
    }
    return out;
}
static mrb_value t_strftime(mrb_state *mrb, mrb_value self) {
    const char *f;
    mrb_int fl;
    mrb_get_args(mrb, "s", (&f), (&fl));
    return fmt(mrb, self, f, fl);
}
static mrb_value t_to_s(mrb_state *mrb, mrb_value self) {
    return fmt(mrb, self, "%Y-%m-%d %H:%M:%S %z", 20);
}
static mrb_value t_inspect(
    mrb_state *mrb,
    mrb_value
        self) { // CRuby と同じく、端数があれば秒の後ろに（末尾の 0 は除く）
    const int64_t us = t_usec(mrb, self);
    if ((!us))
        return t_to_s(mrb, self);
    char fr[12];
    snprintf(fr, sizeof fr, ".%06u", (unsigned)(us % 1000000));
    for (int k = 6; ((k > 1) && (fr[k] == '0')); (k--))
        fr[k] = 0;
    mrb_value s = fmt(mrb, self, "%Y-%m-%d %H:%M:%S", 17);
    mrb_str_cat_cstr(mrb, s, fr);
    mrb_str_cat_lit(mrb, s, " +0900");
    return s;
}
static mrb_value
t_to_a(mrb_state *mrb,
       mrb_value
           self) { // [秒, 分, 時, 日, 月, 年, 曜日, 年の何日目, 夏時間, 時間帯]
    const tparts_t p = parts(mrb, self);
    mrb_value v[10] = {mrb_fixnum_value((mrb_int)p.sec),
                       mrb_fixnum_value((mrb_int)p.min),
                       mrb_fixnum_value((mrb_int)p.hour),
                       mrb_fixnum_value((mrb_int)p.day),
                       mrb_fixnum_value((mrb_int)p.mon),
                       mrb_fixnum_value(p.year),
                       mrb_fixnum_value((mrb_int)p.wday),
                       mrb_fixnum_value((mrb_int)p.yday),
                       mrb_false_value(),
                       mrb_str_new_lit(mrb, "JST")};
    return mrb_ary_new_from_values(mrb, 10, v);
}

bool rbtime_mrb_init(mrb_state *mrb) {
    cls_time = mrb_define_class(mrb, "Time", mrb->object_class);
    mrb_include_module(mrb, cls_time, mrb_module_get(mrb, "Comparable"));
    mrb_define_class_method(mrb, cls_time, "now", t_s_now, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, cls_time, "at", t_s_at, MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, cls_time, "local", t_s_local,
                            MRB_ARGS_ARG(1, 5));
    mrb_define_class_method(mrb, cls_time, "mktime", t_s_local,
                            MRB_ARGS_ARG(1, 5));
    mrb_define_class_method(mrb, cls_time, "new", t_s_new, MRB_ARGS_OPT(6));
    static const struct {
        const char *n;
        mrb_func_t f;
    } m0[] = {
        {"to_i", t_to_i},         {"tv_sec", t_to_i},
        {"to_f", t_to_f},         {"usec", t_usec_m},
        {"tv_usec", t_usec_m},    {"year", t_year},
        {"month", t_mon},         {"mon", t_mon},
        {"day", t_day},           {"mday", t_day},
        {"hour", t_hour},         {"min", t_min},
        {"sec", t_sec_m},         {"wday", t_wday},
        {"yday", t_yday},         {"utc_offset", t_offset},
        {"gmt_offset", t_offset}, {"gmtoff", t_offset},
        {"zone", t_zone},         {"utc?", t_false},
        {"gmt?", t_false},        {"localtime", t_self},
        {"getlocal", t_self},     {"hash", t_hash},
        {"to_s", t_to_s},         {"inspect", t_inspect},
        {"to_a", t_to_a},
    };
    for (unsigned i = 0; (i < (sizeof m0 / sizeof m0[0])); (i++))
        mrb_define_method(mrb, cls_time, m0[i].n, m0[i].f, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_time, "+", t_plus, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_time, "-", t_minus, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_time, "<=>", t_cmp, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_time, "==", t_eq, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_time, "eql?", t_eq, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_time, "strftime", t_strftime, MRB_ARGS_REQ(1));
    return true;
}
