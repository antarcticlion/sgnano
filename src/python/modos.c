// MicroPython の os モジュール（2026-10-30、sgnano）。S: と USB ストレージのファイル。
#include "py/runtime.h"
#include "py/objlist.h"
#include "py/objtuple.h"
#include "py/misc.h"
#include "py/mperrno.h"
#include "sgnano_py.h"
#include <string.h>

static void list_cb(const char *name, unsigned len, bool is_dir, uint32_t size,
                    void *user) {
    (void)is_dir;
    (void)size;
    mp_obj_list_append(
        MP_OBJ_FROM_PTR(user),
        mp_obj_new_str(
            name,
            len)); // user = リストの番地（REPR_D では mp_obj_t は 64 ビット）
}

static mp_obj_t os_listdir(size_t n_args, const mp_obj_t *args) {
    const char *path = ((n_args ? mp_obj_str_get_str(args[0]) : "."));
    mp_obj_t list = mp_obj_new_list(0, NULL);
    const int e = sgnano_py_os_list(path, list_cb, MP_OBJ_TO_PTR(list));
    if (e)
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    return list;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(os_listdir_obj, 0, 1, os_listdir);

static mp_obj_t os_stat(mp_obj_t path_in) {
    bool is_dir = false;
    uint32_t size = 0, mtime = 0;
    const int e = sgnano_py_os_stat(mp_obj_str_get_str(path_in), (&is_dir),
                                    (&size), (&mtime));
    if (e)
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    mp_obj_t t[10] = {
        mp_obj_new_int((is_dir ? 0x4000 : 0x8000)),
        mp_obj_new_int(0),
        mp_obj_new_int(0),
        mp_obj_new_int(1),
        mp_obj_new_int(0),
        mp_obj_new_int(0),
        mp_obj_new_int_from_uint(size),
        mp_obj_new_int_from_uint(mtime),
        mp_obj_new_int_from_uint(mtime),
        mp_obj_new_int_from_uint(mtime),
    };
    return mp_obj_new_tuple(10, t);
}
static MP_DEFINE_CONST_FUN_OBJ_1(os_stat_obj, os_stat);

static mp_obj_t os_remove(mp_obj_t path_in) {
    if (sgnano_py_os_remove(mp_obj_str_get_str(path_in)))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(os_remove_obj, os_remove);

static mp_obj_t os_rename(mp_obj_t a, mp_obj_t b) {
    if (sgnano_py_os_rename(mp_obj_str_get_str(a), mp_obj_str_get_str(b)))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(os_rename_obj, os_rename);

static mp_obj_t os_mkdir(mp_obj_t path_in) {
    if (sgnano_py_os_mkdir(mp_obj_str_get_str(path_in)))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(os_mkdir_obj, os_mkdir);

static mp_obj_t os_read_file(mp_obj_t path_in) {
    const char *path = mp_obj_str_get_str(path_in);
    bool is_dir = false;
    uint32_t size = 0, mtime = 0;
    if (sgnano_py_os_stat(path, (&is_dir), (&size), (&mtime)))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    if (is_dir)
        mp_raise_OSError(MP_EISDIR);
    byte *buf = m_malloc((size ? size : 1));
    uint32_t got = 0;
    if (sgnano_py_os_read_file(path, buf, size, (&got))) {
        m_free(buf);
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    }
    mp_obj_t v = mp_obj_new_bytes(buf, got);
    m_free(buf);
    return v;
}
static MP_DEFINE_CONST_FUN_OBJ_1(os_read_file_obj, os_read_file);

static mp_obj_t os_write_file(mp_obj_t path_in, mp_obj_t data) {
    size_t n = 0;
    const char *p = mp_obj_str_get_data(data, (&n));
    if (sgnano_py_os_write_file(mp_obj_str_get_str(path_in), p, (uint32_t)n))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_os_error());
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(os_write_file_obj, os_write_file);

static mp_obj_t os_getcwd(void) {
    char b[300];
    sgnano_py_os_getcwd(b, sizeof b);
    return mp_obj_new_str(b, strlen(b));
}
static MP_DEFINE_CONST_FUN_OBJ_0(os_getcwd_obj, os_getcwd);

static const mp_rom_map_elem_t os_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_os)},
    {MP_ROM_QSTR(MP_QSTR_listdir), MP_ROM_PTR((&os_listdir_obj))},
    {MP_ROM_QSTR(MP_QSTR_stat), MP_ROM_PTR((&os_stat_obj))},
    {MP_ROM_QSTR(MP_QSTR_remove), MP_ROM_PTR((&os_remove_obj))},
    {MP_ROM_QSTR(MP_QSTR_rename), MP_ROM_PTR((&os_rename_obj))},
    {MP_ROM_QSTR(MP_QSTR_mkdir), MP_ROM_PTR((&os_mkdir_obj))},
    {MP_ROM_QSTR(MP_QSTR_read_file), MP_ROM_PTR((&os_read_file_obj))},
    {MP_ROM_QSTR(MP_QSTR_write_file), MP_ROM_PTR((&os_write_file_obj))},
    {MP_ROM_QSTR(MP_QSTR_getcwd), MP_ROM_PTR((&os_getcwd_obj))},
};
static MP_DEFINE_CONST_DICT(os_module_globals, os_module_globals_table);

const mp_obj_module_t mp_module_os = {
    .base = {(&mp_type_module)},
    .globals = (mp_obj_dict_t *)(&os_module_globals),
};

MP_REGISTER_MODULE(MP_QSTR_os, mp_module_os);
