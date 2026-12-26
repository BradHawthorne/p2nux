// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The LEDs' state machine, set register by register (11.7, rp2350.h): the program at instruction 0, its wrap over the
 * four words, SET and OUT on GPIO32, 24 bits a word pulled automatically, the FIFOs joined, and the divider 15
 * (neo_ws2812_instr.h's arithmetic at 324 MHz). PIO1's window starts at GPIO16, so GPIO32 is its pin 16.
 */
#include "clocks.h"
#include "leds.h"
#include "neo_ws2812_instr.h"
#include "rp2350.h"

#define LEDS			5u
#define LEDS_PIN		16u	/* GPIO32, from PIO1's GPIOBASE of 16 */
#define LEDS_RESET_US		80u	/* the longer of the two parts' reset lows (SK6812MINI) */
/* Bounds on the waits below: a reset is done within a few cycles, and a full PIO TX FIFO drains one word per
 * 24-bit LED frame (LEDS_FRAME_US / LEDS), so 1 ms and one frame are far beyond either. */
#define LEDS_RESET_WAIT_US	1000u
#define LEDS_FIFO_WAIT_US	LEDS_FRAME_US
#define LEDS_FRAME_US		(LEDS * 24u * 1000000u / NEO_BIT_HZ)
#define LEDS_DIV		(CLOCKS_SYS_KHZ * 1000u / (NEO_BIT_HZ * NEO_CYCLES_PER_BIT))
_Static_assert(LEDS_DIV * NEO_BIT_HZ * NEO_CYCLES_PER_BIT == CLOCKS_SYS_KHZ * 1000u, "a whole divider");

#define PIO_SET_PINDIRS_1	0xe081u	/* SET, destination PINDIRS, 1 (11.4.12) */

void leds_start(void)
{
	const uintptr_t pio = PIO1_BASE;
	const uint32_t want = RESETS_RESET_PIO1 | RESETS_RESET_IO_BANK0 | RESETS_RESET_PADS_BANK0;
	unsigned int i;
	uint32_t t0;

	reg_set(RESETS_BASE + RESETS_RESET, RESETS_RESET_PIO1);
	reg_clr(RESETS_BASE + RESETS_RESET, want);
	t0 = time_us();
	while ((readl(RESETS_BASE + RESETS_RESET_DONE) & want) != want)
		if (time_us() - t0 >= LEDS_RESET_WAIT_US)
			return;	/* the LEDs stay dark; the boot goes on */
	writel(PIO_GPIOBASE_GPIOBASE, pio + PIO_GPIOBASE);
	for (i = 0; i < NEO_WS2812_LENGTH; i++)
		writel(neo_ws2812_instructions[i], pio + PIO_INSTR_MEM0 + i * PIO_INSTR_MEM_STRIDE);
	writel(FIELD_PREP(PIO_SM0_CLKDIV_INT, LEDS_DIV), pio + PIO_SM0_CLKDIV);
	writel(FIELD_PREP(PIO_SM0_EXECCTRL_WRAP_TOP, NEO_WS2812_LENGTH - 1) | FIELD_PREP(PIO_SM0_EXECCTRL_WRAP_BOTTOM, 0),
	       pio + PIO_SM0_EXECCTRL);
	writel(PIO_SM0_SHIFTCTRL_FJOIN_TX | FIELD_PREP(PIO_SM0_SHIFTCTRL_PULL_THRESH, 24) | PIO_SM0_SHIFTCTRL_AUTOPULL,
	       pio + PIO_SM0_SHIFTCTRL);	/* OUT_SHIFTDIR clear: most significant bit first */
	writel(FIELD_PREP(PIO_SM0_PINCTRL_SET_COUNT, 1) | FIELD_PREP(PIO_SM0_PINCTRL_SET_BASE, LEDS_PIN) |
	       FIELD_PREP(PIO_SM0_PINCTRL_OUT_COUNT, 1) | FIELD_PREP(PIO_SM0_PINCTRL_OUT_BASE, LEDS_PIN),
	       pio + PIO_SM0_PINCTRL);
	writel(PIO_SET_PINDIRS_1, pio + PIO_SM0_INSTR);
	writel(0, pio + PIO_SM0_INSTR);		/* jmp 0: the program from its start */
	writel(FIELD_PREP(IO_BANK0_GPIO_CTRL_FUNCSEL, IO_BANK0_GPIO32_CTRL_FUNCSEL_PIO1_32),
	       IO_BANK0_BASE + IO_BANK0_GPIO32_CTRL);
	reg_clr(PADS_BANK0_BASE + PADS_BANK0_GPIO32, PADS_BANK0_GPIO_ISO | PADS_BANK0_GPIO_OD);
	writel(FIELD_PREP(PIO_CTRL_SM_ENABLE, 1), pio + PIO_CTRL);
	delay_us(LEDS_RESET_US);
}

void leds_show(uint8_t r, uint8_t g, uint8_t b)
{
	const uint32_t word = (uint32_t)g << 24 | (uint32_t)r << 16 | (uint32_t)b << 8;	/* green, red, blue */
	unsigned int i;

	for (i = 0; i < LEDS; i++) {
		uint32_t t0 = time_us();

		while (readl(PIO1_BASE + PIO_FSTAT) & FIELD_PREP(PIO_FSTAT_TXFULL, 1))
			if (time_us() - t0 >= LEDS_FIFO_WAIT_US)
				return;	/* the FIFO is not draining: stop rather than hang the stub */
		writel(word, PIO1_BASE + PIO_TXF0);
	}
	delay_us(LEDS_FRAME_US + LEDS_RESET_US);
}
