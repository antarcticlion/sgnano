// MicroPython の fft モジュール（2026-10-30、sgnano）。array('f') の実部・虚数をその場で変換する。
#include "py/runtime.h"
#include "py/objarray.h"
#include "py/misc.h"
#include "sgx/sgx_fft.h"
#include "dsp/fft_work.h"

static mp_obj_t modfft_fft(size_t n_args, const mp_obj_t *args) {
    if (((!mp_obj_is_type(args[0], (&mp_type_array))) ||
         (!mp_obj_is_type(args[1], (&mp_type_array))))) {
        mp_raise_TypeError(MP_ERROR_TEXT("fft needs array('f')"));
    }
    mp_obj_array_t *re = MP_OBJ_TO_PTR(args[0]);
    mp_obj_array_t *im = MP_OBJ_TO_PTR(args[1]);
    if ((((re->typecode != 'f') || (im->typecode != 'f')) ||
         (re->len != im->len))) {
        mp_raise_ValueError(
            MP_ERROR_TEXT("fft needs two array('f') of the same length"));
    }
    const uint32_t n = (uint32_t)re->len;
    if ((!sgx_fft_size_ok(n))) {
        mp_raise_ValueError(
            MP_ERROR_TEXT("fft size must be a power of two from 2 to 4096"));
    }
    const bool inverse = (((n_args > 2) && mp_obj_is_true(args[2])));
    float *w = fft_work_get(
        n); // SRAM に取れればそこ（2026-10-31。計算は src/dsp/fft_f32 のアセンブラ）
    if ((!w))
        mp_raise_msg((&mp_type_MemoryError),
                     MP_ERROR_TEXT("no memory for the fft work area"));
    const int r = sgx_fft_core(re->items, im->items, n, inverse, w);
    fft_work_put(w, n);
    if (r)
        mp_raise_ValueError(MP_ERROR_TEXT("fft failed"));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(modfft_fft_obj, 2, 3, modfft_fft);

static const mp_rom_map_elem_t modfft_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_fft)},
    {MP_ROM_QSTR(MP_QSTR_fft), MP_ROM_PTR((&modfft_fft_obj))},
};
static MP_DEFINE_CONST_DICT(modfft_globals, modfft_globals_table);

const mp_obj_module_t mp_module_fft = {
    .base = {(&mp_type_module)},
    .globals = (mp_obj_dict_t *)(&modfft_globals),
};

MP_REGISTER_MODULE(MP_QSTR_fft, mp_module_fft);
