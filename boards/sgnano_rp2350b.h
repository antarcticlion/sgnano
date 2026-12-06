/*
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

// -----------------------------------------------------
// NOTE: THIS HEADER IS ALSO INCLUDED BY ASSEMBLER SO
//       SHOULD ONLY CONSIST OF PREPROCESSOR DIRECTIVES
// -----------------------------------------------------

// sgnano 用ボードヘッダ。SDK の weact_studio_rp2350b_core.h を複製し、以下を変更している。
//  - フラッシュの SPI 分周を 3 に変更（clk_sys=378MHz で 126MHz。W25Q128 の 133MHz 定格内）
//  - sgnano の RGB/同期出力と衝突する UART/I2C/SPI の既定ピン定義を削除
//  - GP0 は PSRAM の CS 専用（stdio は USB-CDC を使う）

#ifndef _BOARDS_SGNANO_RP2350B_H
#define _BOARDS_SGNANO_RP2350B_H

pico_board_cmake_set(PICO_PLATFORM, rp2350)

// For board detection
#define WEACT_STUDIO_RP2350B_CORE

// --- BOARD SPECIFIC ---
#define WEACT_STUDIO_RP2350B_USER_SW_PIN 23
#define WEACT_STUDIO_RP2350B_PSRAM_CS_PIN 0

// --- LED ---
#ifndef PICO_DEFAULT_LED_PIN
#define PICO_DEFAULT_LED_PIN 25
#endif

// --- FLASH ---
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 3
#endif

pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (16 * 1024 * 1024))
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
#endif

// --- RP2350 VARIANT ---
// This means RP2350B.
#define PICO_RP2350A 0

pico_board_cmake_set_default(PICO_RP2350_A2_SUPPORTED, 1)
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif
