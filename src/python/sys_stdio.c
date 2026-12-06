// sys.stdin / sys.stdout / sys.stderr（2026-11-06）。shared/runtime/sys_stdio_mphal.c に倣うが、stderr を stdout と分けて
// シェルの stderr（rbterm_write_err）へ出す（標準の版は両方を mp_hal_stdout_tx_strn へ出すので、`2>` で分けられない）。
// stdin は sgnano_py_key_read から読む（シェルの子ならパイプ・リダイレクト・端末。0x04 = 終わり）。端末から読むときは
// 打った字を映さない（行の入力で映したいなら input() を使う）
#include "py/obj.h"
#include "py/stream.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "sgnano_py.h"

#define STDIO_FD_IN (0)
#define STDIO_FD_OUT (1)
#define STDIO_FD_ERR (2)

typedef struct _sys_stdio_obj_t {
    mp_obj_base_t base;
    int fd;
} sys_stdio_obj_t;

static void stdio_obj_print(const mp_print_t *print, mp_obj_t self_in,
                            mp_print_kind_t kind) {
    (void)kind;
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_printf(print, "<io.%s %d>", mp_obj_get_type_str(self_in), self->fd);
}

// 終わり（0x04）までに読めた分を返す。0 を返すと read() / readline() が終わりとみなす
static mp_uint_t stdio_read(mp_obj_t self_in, void *buf, mp_uint_t size,
                            int *errcode) {
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if ((self->fd != STDIO_FD_IN)) {
        *errcode = MP_EPERM;
        return MP_STREAM_ERROR;
    }
    mp_uint_t i = 0;
    while ((i < size)) {
        int c = sgnano_py_key_read();
        if (((c == 0x04) || (c < 0)))
            break;
        if ((c == '\r'))
            c = '\n';
        ((byte *)buf)[(i++)] = (byte)c;
        if ((c == '\n'))
            break; // 行ごとに返す（readline が 1 字ずつ待ち続けない）
    }
    return i;
}

static mp_uint_t stdio_write(mp_obj_t self_in, const void *buf, mp_uint_t size,
                             int *errcode) {
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if ((self->fd == STDIO_FD_OUT)) {
        sgnano_py_term_write(buf, size);
        return size;
    }
    if ((self->fd == STDIO_FD_ERR)) {
        sgnano_py_term_write_err(buf, size);
        return size;
    }
    *errcode = MP_EPERM;
    return MP_STREAM_ERROR;
}

static mp_uint_t stdio_ioctl(mp_obj_t self_in, mp_uint_t request, uintptr_t arg,
                             int *errcode) {
    (void)self_in;
    (void)arg;
    if (((request == MP_STREAM_CLOSE) || (request == MP_STREAM_FLUSH)))
        return 0;
    *errcode = MP_EINVAL;
    return MP_STREAM_ERROR;
}

static const mp_rom_map_elem_t stdio_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR((&mp_stream_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR((&mp_stream_readinto_obj))},
    {MP_ROM_QSTR(MP_QSTR_readline),
     MP_ROM_PTR((&mp_stream_unbuffered_readline_obj))},
    {MP_ROM_QSTR(MP_QSTR_readlines),
     MP_ROM_PTR((&mp_stream_unbuffered_readlines_obj))},
    {MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR((&mp_stream_write_obj))},
    {MP_ROM_QSTR(MP_QSTR_flush), MP_ROM_PTR((&mp_stream_flush_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&mp_identity_obj))},
    {MP_ROM_QSTR(MP_QSTR___enter__), MP_ROM_PTR((&mp_identity_obj))},
    {MP_ROM_QSTR(MP_QSTR___exit__), MP_ROM_PTR((&mp_stream___exit___obj))},
};
static MP_DEFINE_CONST_DICT(stdio_locals_dict, stdio_locals_dict_table);

static const mp_stream_p_t stdio_obj_stream_p = {
    .read = stdio_read,
    .write = stdio_write,
    .ioctl = stdio_ioctl,
    .is_text = true,
};

MP_DEFINE_CONST_OBJ_TYPE(stdio_obj_type, MP_QSTR_TextIOWrapper,
                         MP_TYPE_FLAG_ITER_IS_STREAM, print, stdio_obj_print,
                         protocol, (&stdio_obj_stream_p), locals_dict,
                         (&stdio_locals_dict));

const sys_stdio_obj_t mp_sys_stdin_obj = {{(&stdio_obj_type)},
                                          .fd = STDIO_FD_IN};
const sys_stdio_obj_t mp_sys_stdout_obj = {{(&stdio_obj_type)},
                                           .fd = STDIO_FD_OUT};
const sys_stdio_obj_t mp_sys_stderr_obj = {{(&stdio_obj_type)},
                                           .fd = STDIO_FD_ERR};
