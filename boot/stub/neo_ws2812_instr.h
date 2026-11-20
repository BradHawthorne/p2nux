/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The PIO program for the Fruit Jam's five status LEDs (LED1-LED5 on the schematic, data from GPIO32).
 *
 * The contract. The schematic names the WS2812B, in the 3535 package; 3535 parts of that family also ship as the
 * SK6812MINI, so the waveform keeps both datasheets' windows. WS2812B: T0H 0.4 us, T1H 0.8 us, T0L 0.85 us, T1L
 * 0.45 us, each +-150 ns, and a reset low above 50 us. SK6812MINI (rev. 01-1-2): 0.3, 0.6, 0.9 and 0.6 us, each
 * +-150 ns, and 80 us. Both: T0H 250-450 ns, T1H 650-750 ns, T0L 750-1000 ns, T1L 450-600 ns, a reset of 80 us.
 *
 * The arithmetic. At the parts' 800 kHz a bit is 1.25 us, 405 cycles of the stub's 324 MHz clk_sys. 27 PIO cycles
 * of 15 clk_sys each (46.3 ns, an integer divider) put every edge at least 44 ns inside its window:
 *   high for every bit   8 cycles   T0H 370 ns
 *   high for a 1         7 more     T1H 694 ns
 *   low tail            12 cycles   T1L 556 ns; a 0's low is 7 + 12 = 19 cycles, T0L 880 ns
 *
 * The program has no branch and no side-set: each bit is high, then the bit itself, then low.
 *   0x6021  out x, 1          OUT, destination X, 1 bit: the next bit. With the FIFO empty it stalls here, and
 *                             the line stays low: that is the reset.
 *   0xe701  set pins, 1 [7]   SET, destination PINS, 1: 8 cycles high
 *   0xa601  mov pins, x [6]   MOV, destination PINS, source X: 7 cycles of the bit
 *   0xea00  set pins, 0 [10]  SET, destination PINS, 0: 11 cycles low, and the next bit's OUT is the twelfth
 * RP2350 datasheet 11.4 (the instruction set: opcode in 15:13, delay in 12:8 with no side-set, then the operands),
 * 11.4.10 (MOV to PINS drives the OUT pins) and 11.5.4 (autopull stalls an OUT while the FIFO is empty). With no
 * JMP, nothing in the program depends on where it is loaded.
 */
#ifndef P2NUX_NEO_WS2812_INSTR_H
#define P2NUX_NEO_WS2812_INSTR_H

#include <stdint.h>

#define NEO_BIT_HZ		800000u
#define NEO_CYCLES_PER_BIT	27u
#define NEO_HIGH_CYCLES		8u	/* every bit */
#define NEO_DATA_CYCLES		7u	/* a 1 stays high */
#define NEO_LOW_CYCLES		12u
_Static_assert(NEO_HIGH_CYCLES + NEO_DATA_CYCLES + NEO_LOW_CYCLES == NEO_CYCLES_PER_BIT, "a bit's cycles");

/* The words above; tools/tests/test_neo_ws2812.py decodes them and runs them against the windows. */
static const uint16_t neo_ws2812_instructions[] = { 0x6021, 0xe701, 0xa601, 0xea00 };
#define NEO_WS2812_LENGTH	4u

#endif
