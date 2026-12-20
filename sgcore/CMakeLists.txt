# sgcore（2026-12-19）: 画面・音・MIDI の無いヘッドレス構成。説明は docs/notes/sgcore.md
#   cmake -S sgcore -B build_sgcore/b -G Ninja -DSGCORE_CHIP=B
# 2 種類（a / b）をまとめて組むのは scripts/build_sgcore.sh
# PSRAM の CS ピンはファームを分けず S:/SystemSettings/sgcore.cfg（psram = gp0|gp8|gp19|gp47|none）で指定する
cmake_minimum_required(VERSION 3.13)
set(SGCORE_CHIP "B" CACHE STRING "RP2350 package: A (QFN60) or B (QFN80)")
option(SGCORE_NO_LANGS "Build without SG BASIC, MicroPython, and mruby (SGX-only minimal)" OFF)
if(SGCORE_NO_LANGS)
    set(SGCORE_FW_KB "1024" CACHE STRING "Firmware region in KB (512..4096 in 512 KB steps)")
else()
    set(SGCORE_FW_KB "2560" CACHE STRING "Firmware region in KB (512..4096 in 512 KB steps)")
endif()
option(SGCORE_NO_PSRAM "Never look for a PSRAM (to test the SRAM-only mode)" OFF)
set(SGCORE_VERSION "alpha4-2026.12" CACHE STRING "Version shown by 'board'")

if(NOT SGCORE_FW_KB MATCHES "^(512|1024|1536|2048|2560|3072|3584|4096)$")
    message(FATAL_ERROR "sgcore: SGCORE_FW_KB must be 512..4096 in 512 KB steps (got ${SGCORE_FW_KB})")
endif()
math(EXPR SGCORE_FW_BYTES "${SGCORE_FW_KB} * 1024")

if(SGCORE_CHIP STREQUAL "A")
    set(TX 26)
    set(RX 27)
elseif(SGCORE_CHIP STREQUAL "B")
    set(TX 44)
    set(RX 45)
else()
    message(FATAL_ERROR "sgcore: SGCORE_CHIP must be A or B (got ${SGCORE_CHIP})")
endif()
string(TOLOWER "${SGCORE_CHIP}" chip)
set(PICO_BOARD sgcore_rp2350${chip})
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
set(ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
if(NOT PICO_TINYUSB_PATH AND NOT DEFINED ENV{PICO_TINYUSB_PATH})
    if(EXISTS "$ENV{HOME}/tinyusb-master/src/tusb.h")
        set(PICO_TINYUSB_PATH "$ENV{HOME}/tinyusb-master" CACHE PATH "TinyUSB checkout with the sgnano patch")
    endif()
endif()
include(${ROOT}/pico_sdk_import.cmake)
project(sgcore C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(M33BEATOS_PATH ${ROOT}/../M33BEATOS CACHE PATH "M33BEATOS (SMP kernel)")
add_subdirectory(${M33BEATOS_PATH} m33beatos)
# コア間の呼び出しの割り込みは flash.c と分け合う
target_compile_definitions(m33beatos PRIVATE MB_IPI_EXTERNAL=1)

if(SGCORE_NO_LANGS)
    set(NAME sgcore-nolang-rp2350${chip})
    set(_sgcore_lang_srcs nolang_stubs.c)
else()
    set(NAME sgcore-rp2350${chip})
    set(_sgcore_lang_srcs lang_stubs.c py_run.c rb_run.c)
endif()
add_executable(sgcore main.c console.c mem.c psram_probe.c flash.c disk.c
    term.c rbterm_headless.c api.c cmds.c stubs.c ${_sgcore_lang_srcs}
    userio_sgcore.c ${ROOT}/src/gpio/mculink_fw.c
    ${ROOT}/../mculink/src/core/ml_crc32.c
    ${ROOT}/../mculink/src/core/ml_ring.c
    ${ROOT}/../mculink/src/core/ml_frame.c
    ${ROOT}/../mculink/src/core/ml_link.c
    ${ROOT}/../mculink/src/ports/rp2/ml_port_rp2_pio.c
    ${ROOT}/../mculink/src/ports/rp2/ml_port_rp2_native.c
    clock.c xfer.c remote.c sgx_run.c
    ${ROOT}/src/filer/zmodem.c
    ${ROOT}/src/psram/psram.c
    ${ROOT}/src/storage/sysdisk.c
    ${ROOT}/src/input/usbmsc.c ${ROOT}/src/input/msc512.c
    ${ROOT}/src/input/usbpart.c ${ROOT}/src/input/usbfat.c
    ${ROOT}/src/fs/fscore.c ${ROOT}/src/fs/exfat.c ${ROOT}/src/fs/ntfs.c
    ${ROOT}/src/input/ansikey.c
    ${ROOT}/src/ruby/rbfs.c ${ROOT}/src/ruby/rbfsio.c ${ROOT}/src/ruby/rbpath.c
    ${ROOT}/src/app/rtc.c ${ROOT}/src/app/rtcsave.c
    ${ROOT}/src/ipc/ipc.c
    ${ROOT}/src/sgx/cpu_guess.c ${ROOT}/src/sgx/sgx_fmt.c
    ${ROOT}/src/sgx/sgx_strtod.c ${ROOT}/src/sgx/sgx_heap_fw.c
    ${ROOT}/src/sgx/sgx_fft.c
    ${ROOT}/src/dsp/fft_f32.c ${ROOT}/src/dsp/fft_f32.S
    ${ROOT}/src/dsp/fft_tab.c ${ROOT}/src/dsp/fft_work.c
    ${ROOT}/src/shell/sh_main.c ${ROOT}/src/shell/sh_cmds.c
    ${ROOT}/src/shell/sh_posix.c ${ROOT}/src/shell/sh_arc.c
    ${ROOT}/src/shell/sh_ipc.c ${ROOT}/src/shell/sh_edit.c
    ${ROOT}/src/shell/sh_mem.c ${ROOT}/src/shell/sh_spill.c
    ${ROOT}/src/shell/sh_child.c ${ROOT}/src/shell/sh_lang.c)
# shim を先に: "rtos/…" は M33BEATOS（SMP 版）へ、"tusb.h" は形だけのものへ
target_include_directories(sgcore PRIVATE ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/shim ${ROOT}/src ${ROOT}/src/shell
    ${ROOT}/src/ruby ${ROOT}/sdk/sgx/include ${ROOT}/../mculink/include)
target_compile_definitions(sgcore PRIVATE SGNANO_SGCORE=1 SGNANO_SYSDISK_DYNAMIC=1
    SGCORE_FW_BYTES=${SGCORE_FW_BYTES}u
    SGCORE_PSRAM_CS_DEFAULT=-1 ${SGCORE_TEST_DEFS}
    SGCORE_UART_TX=${TX} SGCORE_UART_RX=${RX}
    SGCORE_VERSION="${SGCORE_VERSION}$<$<BOOL:${SGCORE_NO_LANGS}>:-nolang>"
    PICO_STACK_SIZE=0x1000
    $<$<BOOL:${SGCORE_NO_LANGS}>:SGCORE_NO_LANGS=1>
    $<$<BOOL:${SGCORE_NO_PSRAM}>:SGCORE_NO_PSRAM=1>)
target_compile_options(sgcore PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter
    -ffunction-sections -fdata-sections)
target_link_libraries(sgcore m33beatos pico_stdlib pico_multicore pico_unique_id
    pico_bootrom hardware_dma hardware_flash hardware_xip_cache hardware_vreg hardware_clocks
    hardware_uart hardware_watchdog hardware_irq hardware_pio hardware_spi
    tinyusb_host)
m33beatos_use_pico_locks(sgcore)

# 圧縮と書庫（miniz MIT / bzip2 BSD / LZMA SDK PD）
set(_lz ${ROOT}/third_party/lzma/C)
set(_bz ${ROOT}/third_party/bzip2)
set(_arc_srcs
    ${ROOT}/src/archive/arc_codec.c ${ROOT}/src/archive/arc_crc.c
    ${ROOT}/src/archive/arc_util.c ${ROOT}/src/archive/arc_tar.c
    ${ROOT}/src/archive/arc_zip.c ${ROOT}/src/archive/arc_7z.c
    ${ROOT}/src/archive/arc_xz.c ${ROOT}/src/archive/arc_any.c
    ${ROOT}/src/archive/arcfw.c
    ${ROOT}/third_party/miniz/miniz_tdef.c
    ${ROOT}/third_party/miniz/miniz_tinfl.c)
set(_arc3_srcs
    ${_lz}/LzmaDec.c ${_lz}/LzmaEnc.c ${_lz}/LzFind.c ${_lz}/LzFindOpt.c
    ${_lz}/Lzma2Dec.c ${_lz}/Lzma2Enc.c ${_lz}/Xz.c ${_lz}/XzDec.c
    ${_lz}/XzEnc.c ${_lz}/XzIn.c ${_lz}/CpuArch.c ${_lz}/Sha256.c
    ${_lz}/Bra.c ${_lz}/Bra86.c ${_lz}/BraIA64.c ${_lz}/Delta.c
    ${_lz}/7zArcIn.c ${_lz}/7zDec.c ${_lz}/7zBuf.c ${_lz}/7zStream.c ${_lz}/Bcj2.c
    ${_bz}/blocksort.c ${_bz}/huffman.c ${_bz}/crctable.c ${_bz}/randtable.c
    ${_bz}/compress.c ${_bz}/decompress.c ${_bz}/bzlib.c)
target_sources(sgcore PRIVATE ${_arc_srcs} ${_arc3_srcs})
set_source_files_properties(${_arc3_srcs}
    ${ROOT}/third_party/miniz/miniz_tdef.c
    ${ROOT}/third_party/miniz/miniz_tinfl.c
    PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(${_lz}/Sha256.c PROPERTIES COMPILE_OPTIONS "-w;-U__ARM_FP")
target_include_directories(sgcore PRIVATE ${_lz} ${_bz} ${ROOT}/third_party/miniz)
target_compile_definitions(sgcore PRIVATE Z7_ST "LZMA2_UNPACK_SIZE_MAX=(1<<18)" BZ_NO_STDIO)

if(NOT SGCORE_NO_LANGS)
# SG BASIC（組み込み SGX アプリとして動作）
set(_sgb ${ROOT}/src/basic)
file(GLOB _sgb_src ${_sgb}/src/vm/*.c ${_sgb}/src/compiler/*.c)
find_package(BISON 3.0 REQUIRED)
find_package(FLEX 2.6 REQUIRED)
set(_sgb_gen ${CMAKE_CURRENT_BINARY_DIR}/sgbasic_gen)
file(MAKE_DIRECTORY ${_sgb_gen})
bison_target(sgb_parser ${_sgb}/src/compiler/parser.y ${_sgb_gen}/parser.c
             DEFINES_FILE ${_sgb_gen}/parser.h COMPILE_FLAGS "-Wall -Werror")
flex_target(sgb_lexer ${_sgb}/src/compiler/lexer.l ${_sgb_gen}/lexer.c)
add_flex_bison_dependency(sgb_lexer sgb_parser)
add_library(sgbasic_fw STATIC ${_sgb_src} ${BISON_sgb_parser_OUTPUTS}
    ${FLEX_sgb_lexer_OUTPUTS} ${_sgb}/src/main.c
    ${_sgb}/src/target/sgnano/target_sgnano.c
    ${_sgb}/src/target/sgnano/sgx_heap.c ${_sgb}/fw/sgb_fw.c)
target_include_directories(sgbasic_fw PRIVATE ${_sgb}/include
    ${_sgb}/src/compiler ${_sgb_gen} ${_sgb}/src/target/sgnano
    ${ROOT}/sdk/sgx/include)
target_compile_definitions(sgbasic_fw PRIVATE SG_TARGET_SGNANO
    SGX_TARGET_SGNANO _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
target_compile_options(sgbasic_fw PRIVATE -include ${_sgb}/fw/sgb_fw.h
    -O2 -std=c11 -w -ffunction-sections -fdata-sections)
target_link_libraries(sgcore sgbasic_fw)

# MicroPython（組み込み libmicropython.a + hashlib 用 mbedTLS SHA1/SHA256）
set(_mpy_build ${ROOT}/build_micropython/rp2350)
target_include_directories(sgcore PRIVATE
    ${ROOT}/src/python ${ROOT}/third_party/micropython
    ${_mpy_build} ${_mpy_build}/genhdr)
add_library(sgcore_mbedtls STATIC
    ${PICO_MBEDTLS_PATH}/library/sha1.c
    ${PICO_MBEDTLS_PATH}/library/sha256.c
    ${PICO_MBEDTLS_PATH}/library/platform_util.c)
target_include_directories(sgcore_mbedtls PUBLIC ${PICO_MBEDTLS_PATH}/include
    PRIVATE ${ROOT}/src)
target_compile_definitions(sgcore_mbedtls PRIVATE
    MBEDTLS_CONFIG_FILE="${ROOT}/src/net/mbedtls_sgnano_config.h")
target_link_libraries(sgcore_mbedtls PRIVATE pico_stdlib)
target_link_libraries(sgcore ${_mpy_build}/libmicropython.a sgcore_mbedtls)

# mruby 4.0.0（ヘッドレス構成: fb / bitmap / lowres / gfx / sound / sheet / socket を除く）
set(_mrb_out ${ROOT}/build_mruby/out)
set(_mrb_dir ${ROOT}/build_mruby)
set(_mrb_src
    ${ROOT}/src/ruby/mrb/rbcore_mrb.c
    ${ROOT}/src/ruby/mrb/rbmachine_mrb.c
    ${ROOT}/src/ruby/mrb/rbkernel_mrb.c
    ${ROOT}/src/ruby/mrb/rbfile_mrb.c
    ${ROOT}/src/ruby/mrb/rbtime_mrb.c
    ${ROOT}/src/ruby/mrb/rbarchive_mrb.c
    ${ROOT}/src/ruby/mrb/rbipc_mrb.c
    ${ROOT}/src/ruby/mrb/rbsysdisk_mrb.c
    ${ROOT}/src/ruby/mrb/rbmachine_io_mrb.c)
set(_mrb_defs MRB_USE_TASK_SCHEDULER MRB_UTF8_STRING MRB_NO_BOXING MRB_NO_STDIO
    MRB_INT32 MRB_USE_BIGINT MRB_USE_RATIONAL MRB_USE_COMPLEX)
set(_rb_alloc ${ROOT}/third_party/mrubyc/src/alloc.c)
set(_mrb_inc
    ${_mrb_out}/rp2350/include
    ${_mrb_dir}/mruby-4.0.0/include
    ${_mrb_dir}/mruby-4.0.0/mrbgems/mruby-task/include)
set(_rb_inc ${ROOT}/src/ruby/hal ${ROOT}/src/ruby ${ROOT}/third_party/mrubyc/src)
target_sources(sgcore PRIVATE ${_mrb_src} ${ROOT}/src/ruby/rbfh.c ${_rb_alloc})
set_source_files_properties(${_mrb_src} PROPERTIES
    COMPILE_DEFINITIONS "${_mrb_defs}"
    INCLUDE_DIRECTORIES "${_mrb_inc};${ROOT}/src/ruby;${ROOT}/src;${ROOT}/third_party/mrubyc/src;${ROOT}/src/ruby/hal"
    COMPILE_OPTIONS "-Wno-unused-parameter")
set_source_files_properties(${ROOT}/src/ruby/rbfh.c ${_rb_alloc} PROPERTIES
    INCLUDE_DIRECTORIES "${_rb_inc}")
set_source_files_properties(${_rb_alloc} PROPERTIES COMPILE_OPTIONS "-w;-Os")
target_compile_definitions(sgcore PRIVATE SGNANO_RUBY=1 SGNANO_RUBY_MRUBY=1)
target_link_libraries(sgcore ${_mrb_out}/rp2350/lib/libmruby.a pico_rand)
endif() # NOT SGCORE_NO_LANGS
pico_enable_stdio_uart(sgcore 0) # console.c が UART を受け持つ
pico_enable_stdio_usb(sgcore 0)
set_target_properties(sgcore PROPERTIES OUTPUT_NAME ${NAME})

# sgcore では PSRAM の常駐ヒープ（sgsh）と FS キャッシュを各 512 KB に抑える
target_compile_definitions(sgcore PRIVATE
    SH_HEAP_MAX=524288u
    FS_CACHE_BLOCKS_MAX=128u
)

# 複素数関数（libm の c* と libgcc の _muldc3/_divdc3）を SRAM (.data) からフラッシュへ移す
set(_sgcore_sdk_ld "${PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2350/memmap_default.ld")
file(READ "${_sgcore_sdk_ld}" _sgcore_ld)
string(REPLACE
    "        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a:) .text*)"
    "        *libm.a:lib_a-c*.o(.text* .rodata*)\n        *libgcc.a:_muldc3.o(.text* .rodata*)\n        *libgcc.a:_divdc3.o(.text* .rodata*)\n        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a:) .text*)"
    _sgcore_ld "${_sgcore_ld}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/memmap_sgcore.ld" "${_sgcore_ld}")
pico_set_linker_script(sgcore "${CMAKE_CURRENT_BINARY_DIR}/memmap_sgcore.ld")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_sgcore_sdk_ld}")

pico_add_extra_outputs(sgcore)
# ファームは SGCORE_FW_KB KB まで（その先は S:）
add_custom_command(TARGET sgcore POST_BUILD COMMAND ${CMAKE_COMMAND}
    -DBIN=$<TARGET_FILE_DIR:sgcore>/${NAME}.bin
    -DMAX_BYTES=${SGCORE_FW_BYTES}
    -P ${CMAKE_CURRENT_LIST_DIR}/check_size.cmake)
