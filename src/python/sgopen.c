// 組み込みの open()（2026-11-01）。中身は prelude.py の _sg_open（ファイルを丸ごと読んで StringIO / BytesIO に持ち、
// 閉じるとき書き戻す。sgnano は VFS を使わないので、ファイルの下回りは os.read_file / os.write_file）。
// prelude は __main__ で走るので、プログラムの open は prelude の open を指す。ここは別のモジュールの中など、
// 組み込みの名前から引かれたときの口
#include "py/runtime.h"

static mp_obj_t sg_builtin_open(size_t n_args, const mp_obj_t *args,
                                mp_map_t *kw) {
    mp_obj_t fn = mp_obj_dict_get(MP_OBJ_FROM_PTR((&MP_STATE_VM(dict_main))),
                                  MP_OBJ_NEW_QSTR(MP_QSTR__sg_open));
    mp_obj_t a[8];
    if (((n_args + (2 * kw->used)) > MP_ARRAY_SIZE(a)))
        mp_raise_TypeError(MP_ERROR_TEXT("too many args"));
    size_t k = 0;
    for (size_t i = 0; (i < n_args); (i++))
        a[(k++)] = args[i];
    for (size_t i = 0; (i < kw->alloc); (i++)) {
        if (mp_map_slot_is_filled(kw, i)) {
            a[(k++)] = kw->table[i].key;
            a[(k++)] = kw->table[i].value;
        }
    }
    return mp_call_function_n_kw(fn, n_args, kw->used, a);
}
MP_DEFINE_CONST_FUN_OBJ_KW(mp_builtin_open_obj, 1, sg_builtin_open);
