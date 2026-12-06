// Machine::GPIO と Machine::PIO2 の mruby binding（2026-11-11、ABI 5.0）。
// 下回りは gpio/userio.c。PIO2 は 1 つのプログラムが占有し、終わるとファームが片づける。
#include "gpio/userio.h"
#include "audio/adcin.h"
#include "sgx_api.h"

#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/hash.h>
#include <string.h>

static unsigned io_uarg(mrb_state *mrb, mrb_int v, unsigned max,
                        const char *what) {
    if (((v < 0) || ((mrb_int)max < v)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "%s %i is out of range (0..%i)", what,
                   v, (mrb_int)max);
    return (unsigned)v;
}

// ---- GPIO ----
static mrb_value g_init(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_get_args(mrb, "i", (&pin));
    return mrb_fixnum_value(userio_gpio_init(io_uarg(mrb, pin, 47, "pin")));
}
static mrb_value g_set_dir(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_bool out;
    mrb_get_args(mrb, "ib", (&pin), (&out));
    return mrb_fixnum_value(
        userio_gpio_set_dir(io_uarg(mrb, pin, 47, "pin"), (out != 0)));
}
static mrb_value g_set_pull(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin, pull;
    mrb_get_args(mrb, "ii", (&pin), (&pull));
    return mrb_fixnum_value(
        userio_gpio_set_pull(io_uarg(mrb, pin, 47, "pin"), (int)pull));
}
static mrb_value g_set_function(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin, func;
    mrb_get_args(mrb, "ii", (&pin), (&func));
    return mrb_fixnum_value(
        userio_gpio_set_function(io_uarg(mrb, pin, 47, "pin"), (unsigned)func));
}
static mrb_value g_put(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_bool v;
    mrb_get_args(mrb, "ib", (&pin), (&v));
    userio_gpio_put(io_uarg(mrb, pin, 47, "pin"), (v != 0));
    return mrb_nil_value();
}
static mrb_value g_get(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_get_args(mrb, "i", (&pin));
    return mrb_bool_value(userio_gpio_get(io_uarg(mrb, pin, 47, "pin")));
}

// ---- PIO2 ----
static mrb_value p_available(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value((userio_pio2_available() != 0));
}
static mrb_value p_load(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_value ary;
    mrb_get_args(mrb, "A", (&ary));
    const mrb_int n = RARRAY_LEN(ary);
    if (((n < 1) || (n > 32)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "a PIO program is 1..32 instructions, not %i", n);
    uint16_t insns[32] = {0};
    for (mrb_int i = 0; (i < n); (i++)) {
        const mrb_value e = mrb_ary_ref(mrb, ary, i);
        if ((!mrb_integer_p(e)))
            mrb_raise(mrb, E_ARGUMENT_ERROR,
                      "a PIO instruction must be an integer");
        const mrb_int v = mrb_integer(e);
        if (((v < 0) || (v > 0xFFFF)))
            mrb_raisef(mrb, E_ARGUMENT_ERROR,
                       "PIO instruction %i is not 16 bits", v);
        insns[i] = (uint16_t)v;
    }
    return mrb_fixnum_value(userio_pio2_load(insns, (unsigned)n));
}
static mrb_value p_insn(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int i, insn;
    mrb_get_args(mrb, "ii", (&i), (&insn));
    return mrb_fixnum_value(
        userio_pio2_insn(io_uarg(mrb, i, 31, "index"), (unsigned)insn));
}
static mrb_value p_load_staged(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int n;
    mrb_get_args(mrb, "i", (&n));
    return mrb_fixnum_value(
        userio_pio2_load_staged(io_uarg(mrb, n, 32, "count")));
}
static mrb_value p_gpio_init(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_get_args(mrb, "i", (&pin));
    return mrb_fixnum_value(
        userio_pio2_gpio_init(io_uarg(mrb, pin, 47, "pin")));
}
static mrb_value p_sm_claim(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_fixnum_value(
        userio_pio2_sm_claim(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_unclaim(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_fixnum_value(
        userio_pio2_sm_unclaim(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_config(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, off, div = 1, frac = 0, top = 31, bottom = 0, join = 0;
    mrb_get_args(mrb, "ii|iiiii", (&sm), (&off), (&div), (&frac), (&top),
                 (&bottom), (&join));
    return mrb_fixnum_value(
        userio_pio2_sm_config(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"),
                              (unsigned)off, (unsigned)div, (unsigned)frac,
                              (unsigned)top, (unsigned)bottom, (unsigned)join));
}
static mrb_value p_sm_pins(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, out_base = SGX_PIO2_PIN_MIN, out_count = 0,
                set_base = SGX_PIO2_PIN_MIN, set_count = 0;
    mrb_int in_base = SGX_PIO2_PIN_MIN, ss_base = SGX_PIO2_PIN_MIN,
            ss_count = 0, ss_opt = 0, ss_dir = 0, jmp = SGX_PIO2_PIN_MIN;
    mrb_get_args(mrb, "i|iiiiiiiiii", (&sm), (&out_base), (&out_count),
                 (&set_base), (&set_count), (&in_base), (&ss_base), (&ss_count),
                 (&ss_opt), (&ss_dir), (&jmp));
    return mrb_fixnum_value(userio_pio2_sm_pins(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (unsigned)out_base,
        (unsigned)out_count, (unsigned)set_base, (unsigned)set_count,
        (unsigned)in_base, (unsigned)ss_base, (unsigned)ss_count,
        (unsigned)ss_opt, (unsigned)ss_dir, (unsigned)jmp));
}
static mrb_value p_sm_shift(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, out_dir = 0, out_auto = 0, out_th = 32, in_dir = 0, in_auto = 0,
                in_th = 32;
    mrb_get_args(mrb, "i|iiiiii", (&sm), (&out_dir), (&out_auto), (&out_th),
                 (&in_dir), (&in_auto), (&in_th));
    return mrb_fixnum_value(userio_pio2_sm_shift(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (unsigned)out_dir,
        (unsigned)out_auto, (unsigned)out_th, (unsigned)in_dir,
        (unsigned)in_auto, (unsigned)in_th));
}
static mrb_value p_sm_clkdiv(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, div, frac = 0;
    mrb_get_args(mrb, "ii|i", (&sm), (&div), (&frac));
    return mrb_fixnum_value(
        userio_pio2_sm_clkdiv(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"),
                              (unsigned)div, (unsigned)frac));
}
static mrb_value p_sm_enable(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_bool on;
    mrb_get_args(mrb, "ib", (&sm), (&on));
    return mrb_fixnum_value(userio_pio2_sm_enable(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (on != 0)));
}
static mrb_value p_sm_restart(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    userio_pio2_sm_restart(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"));
    return mrb_nil_value();
}
static mrb_value p_sm_clear_fifos(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    userio_pio2_sm_clear_fifos(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"));
    return mrb_nil_value();
}
static mrb_value p_sm_exec(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, insn;
    mrb_get_args(mrb, "ii", (&sm), (&insn));
    userio_pio2_sm_exec(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"),
                        (unsigned)insn);
    return mrb_nil_value();
}
static mrb_value p_sm_put(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, v;
    mrb_get_args(mrb, "ii", (&sm), (&v));
    const int r = userio_pio2_sm_put(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (uint32_t)v);
    return (((r < 0) ? mrb_fixnum_value(r) : mrb_bool_value((r != 0))));
}
static mrb_value p_sm_get(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    uint32_t v = 0;
    const int r = userio_pio2_sm_get(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (&v));
    if ((r == 1))
        return mrb_int_value(mrb, (mrb_int)v);
    if ((r == 0))
        return mrb_nil_value();
    return mrb_fixnum_value(r);
}
static mrb_value p_sm_tx_level(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_fixnum_value(userio_pio2_sm_tx_level(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_rx_level(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_fixnum_value(userio_pio2_sm_rx_level(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_tx_full(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_bool_value(
        userio_pio2_sm_tx_full(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_rx_empty(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    return mrb_bool_value(userio_pio2_sm_rx_empty(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm")));
}
static mrb_value p_sm_set_pins(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, base, values, count;
    mrb_get_args(mrb, "iiii", (&sm), (&base), (&values), (&count));
    return mrb_fixnum_value(userio_pio2_sm_set_pins(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (unsigned)base,
        (uint32_t)values, io_uarg(mrb, count, 32, "count")));
}
static mrb_value p_sm_set_pindirs(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm, base, dirs, count;
    mrb_get_args(mrb, "iiii", (&sm), (&base), (&dirs), (&count));
    return mrb_fixnum_value(userio_pio2_sm_set_pindirs(
        io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"), (unsigned)base,
        (uint32_t)dirs, io_uarg(mrb, count, 32, "count")));
}
static mrb_value p_sm_drain_tx(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int sm;
    mrb_get_args(mrb, "i", (&sm));
    userio_pio2_sm_drain_tx(io_uarg(mrb, sm, (SGX_PIO2_SM_MAX - 1u), "sm"));
    return mrb_nil_value();
}
static mrb_value p_irq_flags(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_int_value(mrb, userio_pio2_irq_flags());
}
static mrb_value p_irq_clear(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int mask;
    mrb_get_args(mrb, "i", (&mask));
    userio_pio2_irq_clear((uint32_t)mask);
    return mrb_nil_value();
}

// ---- ADC（ABI 5.1）----
static int adc_reason(const char *why) {
    if ((!why))
        return 0;
    if ((!strcmp(why, "bad ADC pins")))
        return -SGX_EINVAL;
    if ((!strcmp(why, "no memory")))
        return -SGX_ENOMEM;
    if ((!strcmp(why, "no audio")))
        return -SGX_ENODEV;
    if (((!strcmp(why, "already running")) || strstr(why, "busy")))
        return -SGX_EBUSY;
    return -SGX_EIO;
}
static mrb_value adc_pins(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint8_t pins[SGX_ADC_MAX_PINS];
    const unsigned n = adcin_pin_list(pins, SGX_ADC_MAX_PINS);
    mrb_value a = mrb_ary_new_capa(mrb, (mrb_int)n);
    for (unsigned i = 0; (i < n); (i++))
        mrb_ary_push(mrb, a, mrb_fixnum_value(pins[i]));
    return a;
}
static mrb_value adc_can_read(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_get_args(mrb, "i", (&pin));
    return mrb_bool_value(
        (((pin >= 0) && (pin <= 47)) && adcin_pin_ok((unsigned)pin)));
}
static mrb_value adc_read(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int pin;
    mrb_get_args(mrb, "i", (&pin));
    const int r = adcin_read((unsigned)pin);
    return mrb_fixnum_value(
        ((r == -1) ? -SGX_EINVAL : ((r == -2) ? -SGX_EBUSY : r)));
}
static mrb_value adc_start(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int l = 0, r = 0;
    mrb_get_args(mrb, "|ii", (&l), (&r));
    const char *why =
        ((((l == 0) && (r == 0)) ? adcin_start()
                                 : adcin_start_pins((unsigned)l, (unsigned)r)));
    return mrb_fixnum_value(adc_reason(why));
}
static mrb_value adc_stop(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    adcin_stop();
    return mrb_nil_value();
}
static mrb_value adc_active(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(adcin_active());
}
static void adc_hset(mrb_state *mrb, mrb_value h, const char *k, mrb_value v) {
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_cstr(mrb, k)), v);
}
static mrb_value adc_temperature(mrb_state *mrb, mrb_value self) {
    (void)self;
    int32_t mc = 0;
    if ((!adcin_temperature_mc((&mc))))
        return mrb_nil_value();
    return mrb_float_value(mrb, ((mrb_float)mc / 1000.0f));
}
static mrb_value adc_stats(mrb_state *mrb, mrb_value self) {
    (void)self;
    adcin_stats_t st;
    memset((&st), 0, sizeof st);
    adcin_stats((&st));
    mrb_value h = mrb_hash_new(mrb);
    adc_hset(mrb, h, "frames", mrb_int_value(mrb, (mrb_int)st.frames));
    adc_hset(mrb, h, "dropped", mrb_int_value(mrb, (mrb_int)st.dropped));
    adc_hset(mrb, h, "underruns", mrb_int_value(mrb, (mrb_int)st.underruns));
    adc_hset(mrb, h, "fifo_over", mrb_int_value(mrb, (mrb_int)st.fifo_over));
    adc_hset(mrb, h, "peak0", mrb_fixnum_value(st.peak[0]));
    adc_hset(mrb, h, "peak1", mrb_fixnum_value(st.peak[1]));
    adc_hset(mrb, h, "dc0", mrb_fixnum_value(st.dc[0]));
    adc_hset(mrb, h, "dc1", mrb_fixnum_value(st.dc[1]));
    return h;
}

bool rbmachine_io_mrb_init(mrb_state *mrb) {
    struct RClass *machine = mrb_class_get(mrb, "Machine");

    struct RClass *g =
        mrb_define_class_under(mrb, machine, "GPIO", mrb->object_class);
    mrb_define_const(mrb, g, "IN", mrb_fixnum_value(SGX_GPIO_IN));
    mrb_define_const(mrb, g, "OUT", mrb_fixnum_value(SGX_GPIO_OUT));
    mrb_define_const(mrb, g, "PULL_NONE", mrb_fixnum_value(SGX_GPIO_PULL_NONE));
    mrb_define_const(mrb, g, "PULL_UP", mrb_fixnum_value(SGX_GPIO_PULL_UP));
    mrb_define_const(mrb, g, "PULL_DOWN", mrb_fixnum_value(SGX_GPIO_PULL_DOWN));
    mrb_define_const(mrb, g, "FUNC_HSTX", mrb_fixnum_value(SGX_GPIO_FUNC_HSTX));
    mrb_define_const(mrb, g, "FUNC_SPI", mrb_fixnum_value(SGX_GPIO_FUNC_SPI));
    mrb_define_const(mrb, g, "FUNC_UART", mrb_fixnum_value(SGX_GPIO_FUNC_UART));
    mrb_define_const(mrb, g, "FUNC_I2C", mrb_fixnum_value(SGX_GPIO_FUNC_I2C));
    mrb_define_const(mrb, g, "FUNC_PWM", mrb_fixnum_value(SGX_GPIO_FUNC_PWM));
    mrb_define_const(mrb, g, "FUNC_SIO", mrb_fixnum_value(SGX_GPIO_FUNC_SIO));
    mrb_define_const(mrb, g, "FUNC_PIO0", mrb_fixnum_value(SGX_GPIO_FUNC_PIO0));
    mrb_define_const(mrb, g, "FUNC_PIO1", mrb_fixnum_value(SGX_GPIO_FUNC_PIO1));
    mrb_define_const(mrb, g, "FUNC_PIO2", mrb_fixnum_value(SGX_GPIO_FUNC_PIO2));
    mrb_define_const(mrb, g, "FUNC_GPCK", mrb_fixnum_value(SGX_GPIO_FUNC_GPCK));
    mrb_define_const(mrb, g, "FUNC_USB", mrb_fixnum_value(SGX_GPIO_FUNC_USB));
    mrb_define_const(mrb, g, "FUNC_UART_AUX",
                     mrb_fixnum_value(SGX_GPIO_FUNC_UART_AUX));
    mrb_define_const(mrb, g, "FUNC_NULL", mrb_fixnum_value(SGX_GPIO_FUNC_NULL));
    mrb_define_class_method(mrb, g, "init", g_init, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, g, "set_dir", g_set_dir, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, g, "set_pull", g_set_pull, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, g, "set_function", g_set_function,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, g, "put", g_put, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, g, "get", g_get, MRB_ARGS_REQ(1));

    struct RClass *p =
        mrb_define_class_under(mrb, machine, "PIO2", mrb->object_class);
    mrb_define_const(mrb, p, "SM_MAX", mrb_fixnum_value(SGX_PIO2_SM_MAX));
    mrb_define_const(mrb, p, "PIN_MIN", mrb_fixnum_value(SGX_PIO2_PIN_MIN));
    mrb_define_const(mrb, p, "PIN_MAX", mrb_fixnum_value(SGX_PIO2_PIN_MAX));
    mrb_define_const(mrb, p, "FIFO_JOIN_NONE",
                     mrb_fixnum_value(SGX_PIO_FIFO_JOIN_NONE));
    mrb_define_const(mrb, p, "FIFO_JOIN_TX",
                     mrb_fixnum_value(SGX_PIO_FIFO_JOIN_TX));
    mrb_define_const(mrb, p, "FIFO_JOIN_RX",
                     mrb_fixnum_value(SGX_PIO_FIFO_JOIN_RX));
    mrb_define_const(mrb, p, "SHIFT_RIGHT",
                     mrb_fixnum_value(SGX_PIO_SHIFT_RIGHT));
    mrb_define_const(mrb, p, "SHIFT_LEFT",
                     mrb_fixnum_value(SGX_PIO_SHIFT_LEFT));
    mrb_define_class_method(mrb, p, "available?", p_available, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, p, "load", p_load, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "insn", p_insn, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, p, "load_staged", p_load_staged,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "gpio_init", p_gpio_init, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_claim", p_sm_claim, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_unclaim", p_sm_unclaim,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_config", p_sm_config,
                            MRB_ARGS_ARG(2, 5));
    mrb_define_class_method(mrb, p, "sm_pins", p_sm_pins, MRB_ARGS_ARG(1, 10));
    mrb_define_class_method(mrb, p, "sm_shift", p_sm_shift, MRB_ARGS_ARG(1, 6));
    mrb_define_class_method(mrb, p, "sm_clkdiv", p_sm_clkdiv,
                            MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, p, "sm_enable", p_sm_enable, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, p, "sm_restart", p_sm_restart,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_clear_fifos", p_sm_clear_fifos,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_exec", p_sm_exec, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, p, "sm_put", p_sm_put, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, p, "sm_get", p_sm_get, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_tx_level", p_sm_tx_level,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_rx_level", p_sm_rx_level,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_tx_full?", p_sm_tx_full,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_rx_empty?", p_sm_rx_empty,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "sm_set_pins", p_sm_set_pins,
                            MRB_ARGS_REQ(4));
    mrb_define_class_method(mrb, p, "sm_set_pindirs", p_sm_set_pindirs,
                            MRB_ARGS_REQ(4));
    mrb_define_class_method(mrb, p, "sm_drain_tx", p_sm_drain_tx,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, p, "irq_flags", p_irq_flags, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, p, "irq_clear", p_irq_clear, MRB_ARGS_REQ(1));

    struct RClass *ad =
        mrb_define_class_under(mrb, machine, "ADC", mrb->object_class);
    mrb_define_const(mrb, ad, "MAX_PINS", mrb_fixnum_value(SGX_ADC_MAX_PINS));
    mrb_define_class_method(mrb, ad, "pins", adc_pins, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, ad, "can_read?", adc_can_read,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, ad, "read", adc_read, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, ad, "start", adc_start, MRB_ARGS_OPT(2));
    mrb_define_class_method(mrb, ad, "stop", adc_stop, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, ad, "active?", adc_active, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, ad, "stats", adc_stats, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, ad, "temperature", adc_temperature,
                            MRB_ARGS_NONE());
    return true;
}
