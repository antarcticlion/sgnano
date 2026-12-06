# M33BEATOS の実機の試し（2026-10-17）。sgnano のボードの定義を借りる。
#   cmake -S scripts/rp2350_rtos -B build_rtos -G Ninja -Dpicotool_DIR=$PWD/build/_deps/picotool && ninja -C build_rtos
#   scripts/flash_swd.sh build_rtos/rtos_test.elf ; scripts/console.sh -t 20
# -DMB_HAS_DCP=0 で DCP の保存を外したもの（試しが失敗するのを確かめる）
cmake_minimum_required(VERSION 3.13)
set(SG ${CMAKE_CURRENT_LIST_DIR}/../..)
set(PICO_BOARD sgnano_rp2350b CACHE STRING "Board type")
set(PICO_BOARD_HEADER_DIRS ${SG}/boards)
set(PICO_PLATFORM rp2350-arm-s)
include(${SG}/pico_sdk_import.cmake)
project(rtos_test C CXX ASM)
pico_sdk_init()
set(MB_HAS_DCP 1 CACHE STRING "save the DCP state in PendSV")
add_executable(rtos_test main.c ${SG}/scripts/qemu_rtos/test_m33.c
    ${SG}/src/rtos/mb_kernel.c ${SG}/src/rtos/mb_port_m33.c ${SG}/src/rtos/mb_port_m33.S ${SG}/src/rtos/mb_port_rp2350.c)
target_include_directories(rtos_test PRIVATE ${SG}/src/rtos)
target_compile_definitions(rtos_test PRIVATE MB_HAS_DCP=${MB_HAS_DCP} MB_REAL_DCP=1
    PICO_DEFAULT_UART=0 PICO_DEFAULT_UART_TX_PIN=44 PICO_DEFAULT_UART_RX_PIN=45 PICO_DEFAULT_UART_BAUD_RATE=921600)
set_source_files_properties(${SG}/scripts/qemu_rtos/test_m33.c PROPERTIES COMPILE_DEFINITIONS "main=m33_test_main")
target_compile_options(rtos_test PRIVATE -Wall -Wextra)
target_link_libraries(rtos_test pico_stdlib pico_multicore hardware_irq)
pico_enable_stdio_uart(rtos_test 1)
pico_enable_stdio_usb(rtos_test 0)
pico_set_binary_type(rtos_test copy_to_ram)
