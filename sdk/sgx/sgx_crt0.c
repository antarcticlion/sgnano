// SGX の始まり（2026-10-24、docs/sgx_abi.md）。見出しと入口。プログラムごとに一緒に組む（CMake の sgx_add_program）。
// 名前・印・スタックの大きさは組むときの定義（SGX_APP_NAME・SGX_APP_FLAGS・SGX_APP_STACK）から
#include "sgx_api.h"

#ifndef SGX_APP_NAME
#define SGX_APP_NAME "program"
#endif
#ifndef SGX_APP_FLAGS
#define SGX_APP_FLAGS 0u
#endif
#ifndef SGX_APP_STACK
#define SGX_APP_STACK 0u
#endif
#ifndef SGX_APP_ABI_MINOR
#define SGX_APP_ABI_MINOR SGX_ABI_MINOR
#endif

extern char __sgx_image_size[],
    __sgx_bss_size[]; // リンカの台本の値（番地として読む）
extern void (*__sgx_init_array_start[])(void), (*__sgx_init_array_end[])(void);
int sgx_main(const sgx_api_t *api, int argc, char **argv); // プログラムが書く
void sgx_libc_init(const sgx_api_t *api);                  // sgx_libc.c

const sgx_api_t *sgx; // どこからでも使える表（sgx_libc.c も使う）
extern const void *const *__sgx_dtab; // 倍精度の表（sgx_libc.c）

// libgcc の 64 ビットの割り算などの .ARM.exidx が名前で指す、例外の後始末の手続き（2026-12-18）。
// SGX は例外を投げない（C は -fno-exceptions 相当）ので空でよい。定義が無いと unwind-arm・pr-support・
// libunwind（約 4KB）がすべての SGX に入った。弱い定義なので、C++ で例外を使うプログラムは libgcc の
// 本物が勝つ
__attribute__((weak)) void __aeabi_unwind_cpp_pr0(void);
__attribute__((weak)) void __aeabi_unwind_cpp_pr1(void);
__attribute__((weak)) void __aeabi_unwind_cpp_pr2(void);
__attribute__((weak)) void __aeabi_unwind_cpp_pr0(void) {}
__attribute__((weak)) void __aeabi_unwind_cpp_pr1(void) {}
__attribute__((weak)) void __aeabi_unwind_cpp_pr2(void) {}

int sgx_start(const sgx_api_t *api, int argc, char **argv);
int sgx_start(const sgx_api_t *api, int argc, char **argv) {
    sgx = api;
    sgx_libc_init(api);
    // 倍精度の表が無いファームでは計算できない（sgx_dmath.S に素の版への逃げ道は無い。2026-12-18）
    if ((!__sgx_dtab)) {
        static const char msg[] = "sgx: this firmware has no double table\n";
        api->term_write(msg, (unsigned)(sizeof msg - 1u));
        return 1;
    }
    for (void (**f)(void) = __sgx_init_array_start; (f < __sgx_init_array_end);
         (f++))
        (*f)();
    return sgx_main(api, argc, argv);
}

__attribute__((section(".sgx_header"), used)) const sgx_header_t sgx_header = {
    .magic = SGX_MAGIC,
    .abi_major = SGX_ABI_MAJOR,
    .abi_minor = SGX_APP_ABI_MINOR,
    .header_size = sizeof(sgx_header_t),
    .link_base = SGX_LINK_BASE,
    .image_size = (uint32_t)__sgx_image_size,
    .bss_size = (uint32_t)__sgx_bss_size,
    .entry = (uint32_t)sgx_start,
    .stack_size = SGX_APP_STACK,
    .flags = SGX_APP_FLAGS,
    .name = SGX_APP_NAME,
};
