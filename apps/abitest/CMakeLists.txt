# SGX ABI の試し（2026-10-30、ABI 1.7 で追加。2026-10-31 から ABI 2.0）。ファームの ABI（Socket / TLS・FFT）を実機で確かめる。
# 既存の apps/CMakeLists.txt は触らず、トップレベルからこのフォルダを add_subdirectory する。
include(${CMAKE_SOURCE_DIR}/sdk/sgx/sgx.cmake)

# Socket / TLS はハンドシェイクでスタックを使うので 32KB。終わったらキーを待つ（SGX_F_WAIT_KEY = 4）
sgx_add_program(sockettest NAME "socket ABI test" FLAGS 4 STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/sockettest.c)

# FFT は 1024 点まで。終わったらキーを待つ
sgx_add_program(ffttest NAME "FFT ABI test" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/ffttest.c)

# ブロックストア（ABI 4.0、2026-11-06）。シェルから `storetest.sgx A:/_s4` で走らせる（終わってもキーを待たない）
sgx_add_program(storetest NAME "store ABI test" STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/storetest.c)

# 約 1.5MB の像（2026-11-06）: ファイラー・シェルから大きな .sgx を直に読み込めるか
sgx_add_program(bigtest NAME "big image test" SOURCES ${CMAKE_CURRENT_LIST_DIR}/bigtest.c)

# 引数をそのまま出す（2026-11-06、ファイラーの拡張子の対応表の試し）
sgx_add_program(argecho NAME "argecho" SOURCES ${CMAKE_CURRENT_LIST_DIR}/argecho.c)

# C のファイルの口（SDK の sgx_libc.c、2026-11-06）
sgx_add_program(fiotest NAME "file I/O test" SOURCES ${CMAKE_CURRENT_LIST_DIR}/fiotest.c)

# LDREX / STREX が SRAM と PSRAM で効くか（2026-11-06）
sgx_add_program(excltest NAME "exclusive test" SOURCES ${CMAKE_CURRENT_LIST_DIR}/excltest.c)

# ABI 4.3: モード 7 でも貸す・貸している間のモードの切り替え（2026-11-07）
sgx_add_program(lendtest NAME "lend test" SOURCES ${CMAKE_CURRENT_LIST_DIR}/lendtest.c)

# スタックがあふれたらそのプログラムだけが終わる（2026-11-07）
sgx_add_program(stkoftest NAME "stack overflow test" STACK 16384 SOURCES ${CMAKE_CURRENT_LIST_DIR}/stkoftest.c)

# GPIO と PIO2（ABI 5.0、2026-11-11）。GP44 の回り込みと PIO2 の pull/push を確かめる。終わったらキーを待つ
sgx_add_program(gpiotest NAME "GPIO / PIO2 ABI test" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/gpiotest.c)
# 2026-11-13: C ボードの A0-A1・A2-A3・A4-A5・A6-A7 をジャンパーでつないだときの試し（gpioloop.c の頭の説明）
sgx_add_program(gpioloop NAME "GPIO jumper test" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/gpioloop.c)

# ADC（ABI 5.1、2026-11-11）。C は既定 L/R（46/47）と A6/A7（40/41）の両方。終わったらキーを待つ
sgx_add_program(adctest NAME "ADC ABI test" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/adctest.c)

# DAC -> ADC のループバックだけを見る診断（2026-11-11、音質テストの切り分け）
sgx_add_program(adctone NAME "ADC tone loopback" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/adctone.c)

# ADC の入力をそのまま見るモニタ（2026-11-11）。音を鳴らさず、AUDIO IN のレベルと周波数を出す
sgx_add_program(adcmon NAME "ADC input monitor" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/adcmon.c)

# ADC 入力を CD 品質（44.1kHz/16bit stereo）の WAV に録る（2026-11-11）
sgx_add_program(adcrec NAME "ADC WAV recorder" FLAGS 4 STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/adcrec.c)

# DIN MIDI のループバック（GP42 -> GP43、2026-11-11）
sgx_add_program(midiloop NAME "DIN MIDI loopback test" FLAGS 4 STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/midiloop.c)

# ABI 5.18: モード 2 フレームバッファの動的解放・再確保（2026-11-24）
sgx_add_program(fbreltest NAME "FB release ABI test" STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/fbreltest.c)

# ABI 5.19: Core 1 から Core 0 サブタスクを起動・並列計算・同期・描画影響検証（2026-11-24）
sgx_add_program(c0test NAME "Core 0 subtask ABI test" STACK 16384
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/c0test.c)
sgx_add_program(ipctest NAME "ipctest" SOURCES ${CMAKE_CURRENT_LIST_DIR}/ipctest.c)  # POSIX IPC（2026-12-12、ABI 5.42）
sgx_add_program(ipcabuse NAME "ipcabuse" FLAGS 4 SOURCES ${CMAKE_CURRENT_LIST_DIR}/ipcabuse.c)  # POSIX IPC の意地悪な試し（2026-12-12）
