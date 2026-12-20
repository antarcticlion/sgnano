// malloc の切り分け（sgx_heap_trace_min）で呼び出しの道筋を出すための部品（2026-12-18、sgx_libc.c から分けた）。
// 巻き戻しの表（.ARM.exidx）を libgcc の _Unwind_Backtrace で読む。使うプログラムだけがこのファイルを
// 一緒に組む（CMake の sgx_add_program の SOURCES に足す）。組まなければ番地なしで大きさだけを出す
#include <stdint.h>
#include <unwind.h>

struct bt_acc {
    uintptr_t *pc;
    unsigned n, max;
};

static _Unwind_Reason_Code bt_cb(struct _Unwind_Context *c, void *a) {
    struct bt_acc *b = a;
    if ((b->n >= b->max))
        return _URC_END_OF_STACK;
    b->pc[(b->n++)] = (uintptr_t)_Unwind_GetIP(c);
    return _URC_NO_REASON;
}

unsigned sgx_heap_backtrace(uintptr_t *pc, unsigned max);
unsigned sgx_heap_backtrace(uintptr_t *pc, unsigned max) {
    struct bt_acc b = {pc, 0u, max};
    (void)_Unwind_Backtrace(bt_cb, (&b));
    return b.n;
}
