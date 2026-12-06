#include <stddef.h>
#include <stdint.h>

// エラー（Traceback など）はシェルの stderr へ（2026-11-02）。sgnano_py_error_print は pyrun.c で定義する
struct _mp_print_t;
extern const struct _mp_print_t sgnano_py_error_print;
#define MICROPY_ERROR_PRINTER (&sgnano_py_error_print)

// options to control how MicroPython is built

// Use the minimal starting configuration (disables all optional features).
#define MICROPY_CONFIG_ROM_LEVEL (MICROPY_CONFIG_ROM_LEVEL_CORE_FEATURES)
// 深い再帰を RecursionError にする（2026-12-05、意地悪テスト。CORE_FEATURES では切れていて、
// 終わりの無い再帰でタスクのスタック 64KB があふれ、本体が再起動した）。上限は pyrun.c の py_task で決める
#define MICROPY_STACK_CHECK (1)

// You can disable the built-in MicroPython compiler by setting the following
// config option to 0.  If you do this then you won't get a REPL prompt, but you
// will still be able to execute pre-compiled scripts, compiled with mpy-cross.
#define MICROPY_ENABLE_COMPILER (1)

#define MICROPY_ENABLE_GC (1)
// ヒープは 64KB の面をいくつもつなぐ（2026-11-03）。空きが 32KB を切ると 64KB 増やし、
// 空いた面は GC の掃除で返す。面の確保はファームの PSRAM から（MP_PLAT_ALLOC_HEAP）。
#define MICROPY_GC_SPLIT_HEAP (1)
#define MICROPY_GC_SPLIT_HEAP_AUTO (1)
#define MICROPY_GC_SPLIT_HEAP_MIN_NEW (64u * 1024u)
#ifdef __thumb__
#define MICROPY_PER_TASK_STATE (1)
void *sgnano_py_gc_heap_alloc(size_t n);
void sgnano_py_gc_heap_free(void *p);
void sgnano_py_vm_hook_loop(void);
int sgnano_py_gc_can_shrink(const void *area);
#define MP_PLAT_ALLOC_HEAP(size) sgnano_py_gc_heap_alloc(size)
#define MP_PLAT_FREE_HEAP(ptr) sgnano_py_gc_heap_free(ptr)
#define MICROPY_GC_SHRINK_ALLOWED(area) sgnano_py_gc_can_shrink(area)
#define MICROPY_VM_HOOK_LOOP sgnano_py_vm_hook_loop();
#endif
#define MICROPY_HELPER_REPL (1)
#define MICROPY_MODULE_FROZEN_MPY (0)
#define MICROPY_ENABLE_EXTERNAL_IMPORT (1)

#define MICROPY_ALLOC_PATH_MAX (256)

// Use the minimum headroom in the chunk allocator for parse nodes.
#define MICROPY_ALLOC_PARSE_CHUNK_INIT (16)

// Disable all optional sys module features.
#define MICROPY_PY_SYS_MODULES (1)
#define MICROPY_PY_SYS_EXIT (1)
#define MICROPY_PY_SYS_PATH (1)
#define MICROPY_PY_SYS_ARGV (1)
#define MICROPY_PY_SYS_STDFILES                                                \
    (1) // sys.stdin / stdout / stderr（2026-11-06、sys_stdio.c。stderr はシェルの stderr へ）

// sgnano: float は倍精度（2026-10-31。計算はファームが --wrap で pico_double の DCP の版へ向ける。mruby と同じ精度）
#define MICROPY_FLOAT_IMPL (MICROPY_FLOAT_IMPL_DOUBLE)
#define MICROPY_OBJ_REPR                                                       \
    (MICROPY_OBJ_REPR_D) // NaN boxing: 値は 64 ビット、倍精度の数を確保せずに値のまま持つ（2026-10-31）
// os.stat の日時（32 ビット）を small int に収めるため long int を有効にする
#define MICROPY_LONGINT_IMPL                                                   \
    (MICROPY_LONGINT_IMPL_MPZ) // REPR_D では LONGLONG は使えない（mp_int_t が 64 ビット）。小さな整数は 47 ビット
#define MICROPY_PY_TIME (1)
#define MICROPY_PY_FRAMEBUF (1)
#define MICROPY_PY_RANDOM (1)
#define MICROPY_PY_JSON (1)  // 2026-11-01: io を入れたので有効に
#define MICROPY_PY_ERRNO (1) // OSError の番号を名前で（2026-11-01）
#define MICROPY_PY_BINASCII                                                    \
    (1) // hexlify / a2b_base64 など。crc32 は deflate が要るので無し（2026-11-01）
#define MICROPY_PY_BUILTINS_BYTES_HEX                                          \
    (1) // binascii.hexlify / unhexlify と bytes.hex / fromhex
#define MICROPY_PY_HEAPQ (1)
#define MICROPY_PY_CMATH (1)
#define MICROPY_PY_BUILTINS_COMPLEX (1) // cmath の前提
#ifdef __arm__
// hashlib はファームの mbedTLS（sha1.c・sha256.c、src/net/mbedtls_sgnano_config.h）を使う。ホストには mbedTLS が無いので入れない
#define MICROPY_PY_HASHLIB (1)
#define MICROPY_PY_HASHLIB_SHA256 (1)
#define MICROPY_PY_HASHLIB_SHA1 (1)
#define MICROPY_PY_HASHLIB_MD5 (0)
#define MICROPY_SSL_MBEDTLS (1)
#endif
#define MICROPY_PY_MACHINE (1)
#define MICROPY_PY_FFT (1)
#define MICROPY_PY_SOCKET (1)
#define MICROPY_PY_OS (1)
#define MICROPY_PY_IO                                                          \
    (1) // StringIO / BytesIO。open は prelude.py の _sg_open（中身を丸ごと持ち、閉じるとき書き戻す。VFS は使わない。2026-11-01）
#define MICROPY_KBD_EXCEPTION                                                  \
    (1) // ESC で KeyboardInterrupt（計算だけのループも VM の分岐で止まる。2026-10-31）
// 速さ（2026-10-31、mandel.py が mandel.rb より遅かった）: VM の分岐を計算型 goto に、大域変数・属性の辞書引きの結果を覚える
#define MICROPY_OPT_COMPUTED_GOTO (1)
#define MICROPY_OPT_MAP_LOOKUP_CACHE (1)
#define MICROPY_OPT_LOAD_ATTR_FAST_PATH (1)

// type definitions for the specific machine

typedef long mp_off_t;

// We need to provide a declaration/definition of alloca()
#include <alloca.h>

#define MICROPY_HW_BOARD_NAME "sgnano"
#define MICROPY_HW_MCU_NAME "RP2350"

#if defined(__linux__) || defined(__APPLE__)
#define MICROPY_MIN_USE_STDOUT (1)
#define MICROPY_HEAP_SIZE (25600) // heap size 25 kilobytes
#endif

#ifdef __thumb__
#define MICROPY_MIN_USE_CORTEX_CPU (1)
#define MICROPY_MIN_USE_STM32_MCU (1)
#define MICROPY_HEAP_SIZE (2048) // heap size 2 kilobytes
#endif

#define MP_STATE_PORT MP_STATE_VM
