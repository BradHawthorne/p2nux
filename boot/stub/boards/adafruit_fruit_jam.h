/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The Adafruit Fruit Jam for the pico-sdk build of the boot stub (PICO_BOARD=adafruit_fruit_jam): only what the SDK
 * reads and the board's own facts behind it, from Adafruit's schematic (Adafruit-Fruit-Jam-PCB, "Adafruit Fruit
 * Jam.sch" at 252dc094). The stub's own pins live with their code: psram.h, neo_early.c, uart_early.c.
 *
 * The SDK includes this from assembly too, so it holds preprocessor lines only. The line below is read by the
 * SDK's CMake, not by the compiler.
 */

// pico_cmake_set PICO_PLATFORM=rp2350

#ifndef _BOARDS_ADAFRUIT_FRUIT_JAM_H
#define _BOARDS_ADAFRUIT_FRUIT_JAM_H

#define ADAFRUIT_FRUIT_JAM

/* The RP2350B (X4): the 80-pin part with GPIO0-47. */
#define PICO_RP2350A 0
/* The SDK's support for the chip's A2 stepping stays on: a board may carry one. */
#define PICO_RP2350_A2_SUPPORTED 1

/* Boot flash: a W25Q128 (U6), 16 MiB. */
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)

/* PSRAM's chip select, net PSRAM_CS: GPIO47 to U3. */
#define PICO_DEFAULT_PSRAM_CS_PIN 47

/* UART1 on the D8/TX1 and D9/RX1 header pins (JP3). The stub's stdio is USB, so nothing here opens it. */
#define PICO_DEFAULT_UART 1
#define PICO_DEFAULT_UART_TX_PIN 8
#define PICO_DEFAULT_UART_RX_PIN 9

/* The LED on net LED (through R11), and the five NeoPixels' data line (net NEOPIX, LED2 first). */
#define PICO_DEFAULT_LED_PIN 29
#define PICO_DEFAULT_WS2812_PIN 32

#endif
