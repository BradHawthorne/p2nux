/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_LEDS_H
#define P2NUX_LEDS_H

#include <stdint.h>

/*
 * The Fruit Jam's five status LEDs on GPIO32, all one colour, through neo_ws2812_instr.h's program on PIO1's state
 * machine 0, with clk_sys at 324 MHz. The machine keeps running when the stub hands over (docs/boot.md).
 */
void leds_start(void);
void leds_show(uint8_t r, uint8_t g, uint8_t b);

#endif
