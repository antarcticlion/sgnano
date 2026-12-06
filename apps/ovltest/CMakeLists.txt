# オーバーレイの見本と試し（2026-11-06、SDK の部品 sdk/sgx/sgx_overlay.c）。できるもの: build/sgx/ovltest.sgx と build/sgx/ovltest.ovl（同じフォルダに置く）
# モジュールのソースは gen_modules.py が構成のときに作る（大きな定数の表）。QEMU の試しは scripts/test_overlay.py
include(${CMAKE_SOURCE_DIR}/sdk/sgx/sgx.cmake)
set(_ovl_gen ${CMAKE_BINARY_DIR}/ovltest_gen)
execute_process(COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/gen_modules.py ${_ovl_gen} RESULT_VARIABLE _r)
if(_r)
    message(FATAL_ERROR "gen_modules.py failed")
endif()
file(STRINGS ${_ovl_gen}/modules.txt _mods)
set(_pack_args "")
foreach(_l ${_mods})
    string(REGEX REPLACE " .*$" "" _n "${_l}")
    sgx_add_overlay_module(ovl_${_n} SOURCES ${_ovl_gen}/${_n}.c INCLUDES ${CMAKE_CURRENT_LIST_DIR})
    list(APPEND _pack_args "${_n}=ovl_${_n}")
endforeach()
sgx_add_overlay_pack(ovltest_pack OUTPUT ${CMAKE_BINARY_DIR}/sgx/ovltest.ovl MODULES ${_pack_args})
sgx_add_program(ovltest NAME "overlay test" STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/ovltest.c ${CMAKE_CURRENT_LIST_DIR}/ovl_driver.c ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_overlay.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR})
add_dependencies(ovltest ovltest_pack)
