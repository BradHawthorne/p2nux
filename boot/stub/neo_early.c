// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The Fruit Jam's five status LEDs, through neo_ws2812_instr.h's program on PIO1's state machine 0, which is left
 * running when Linux starts.
 */
#include "neo_early.h"

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "pico/stdlib.h"
#include "neo_ws2812_instr.h"

static const struct pio_program neo_ws2812_program = {
	.instructions = neo_ws2812_instructions,
	.length = NEO_WS2812_LENGTH,
	.origin = -1,
	.pio_version = 0,
#if PICO_PIO_VERSION > 0
	.used_gpio_ranges = 0x0
#endif
};

/*
 * The state machine for the program at `offset` driving `pin`, with clk_sys at `sys_hz`: SET and OUT both mapped
 * to the pin, a word's top 24 bits sent most significant first and pulled as each runs out, the two FIFOs one
 * eight-word queue, and the divider clk_sys / (800 kHz x 27) in 8.8 fixed point, rounded (15 at 324 MHz).
 */
static inline pio_sm_config neo_ws2812_config(uint offset, uint pin, uint32_t sys_hz)
{
	const uint32_t pio_hz = NEO_BIT_HZ * NEO_CYCLES_PER_BIT;
	uint32_t div256 = (uint32_t)(((uint64_t)sys_hz * 256u + pio_hz / 2u) / pio_hz);
	pio_sm_config c = pio_get_default_sm_config();

	sm_config_set_wrap(&c, offset, offset + 3);
	sm_config_set_set_pins(&c, pin, 1);
	sm_config_set_out_pins(&c, pin, 1);
	sm_config_set_out_shift(&c, false, true, 24);
	sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
	sm_config_set_clkdiv_int_frac8(&c, div256 >> 8, (uint8_t)div256);
	return c;
}

#define NEO_PIN		32u
#define NEO_COUNT	5u
#define NEO_PIO		pio1
#define NEO_SM		0u
#define NEO_FRAME_US	(NEO_COUNT * 24u * 1000000u / NEO_BIT_HZ)	/* 150 us: 24 bits a LED */
#define NEO_RESET_US	80u	/* the longer of the two parts' reset lows (SK6812MINI) */

static bool neo_running;

static void neo_start(void)
{
	pio_sm_config c;
	uint offset;

	if (neo_running)
		return;
	pio_sm_claim(NEO_PIO, NEO_SM);	/* so an SDK user of PIO1 after this one takes another */
#if PICO_PIO_USE_GPIO_BASE
	pio_set_gpio_base(NEO_PIO, 16);	/* the RP2350B: a PIO reaches GPIO32 only from base 16 */
#endif
	offset = pio_add_program(NEO_PIO, &neo_ws2812_program);
	c = neo_ws2812_config(offset, NEO_PIN, clock_get_hz(clk_sys));
	pio_sm_init(NEO_PIO, NEO_SM, offset, &c);
	pio_sm_set_consecutive_pindirs(NEO_PIO, NEO_SM, NEO_PIN, 1, true);
	pio_gpio_init(NEO_PIO, NEO_PIN);
	pio_sm_set_enabled(NEO_PIO, NEO_SM, true);
	sleep_us(NEO_RESET_US);		/* a reset low before the first frame */
	neo_running = true;
}

void p2nux_neo_show_rgb(uint8_t r, uint8_t g, uint8_t b)
{
	/* A LED takes green, red, then blue: the word's top 24 bits. */
	const uint32_t word = (uint32_t)g << 24 | (uint32_t)r << 16 | (uint32_t)b << 8;

	neo_start();
	for (unsigned int i = 0; i < NEO_COUNT; i++)
		pio_sm_put_blocking(NEO_PIO, NEO_SM, word);
	sleep_us(NEO_FRAME_US + NEO_RESET_US);	/* the frame goes out, then the low that latches it */
}
