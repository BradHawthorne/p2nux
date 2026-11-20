/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_CLOCKS_H
#define P2NUX_CLOCKS_H

#include <stdint.h>

#include "rp2350.h"

/*
 * The stub's one operating point (datasheet chapter 8): the core regulator at 1.30 V; clk_ref from the 12 MHz
 * crystal; clk_sys and clk_peri at 324 MHz from PLL_SYS; clk_usb at 48 MHz from PLL_USB. Every value is a
 * hypothesis until the frequency counter reads it back on the board (step 2).
 */
#define CLOCKS_XOSC_KHZ		12000u
#define CLOCKS_SYS_KHZ		324000u
#define CLOCKS_USB_KHZ		48000u

/*
 * The crystal's start, measured on every boot that finds it off, a power-on (the stub's step 2, the crystal's floor):
 * it is started with the shortest startup delay and sampled by the frequency counter against the ring oscillator
 * until it runs true, that is within CLOCKS_XOSC_TRUE_PPM of its settled count from then on. Times are in
 * microseconds, from the moment it is enabled; samples are in thousandths of the settled count.
 */
#define CLOCKS_XOSC_TRUE_PPM	2000u
#define CLOCKS_XOSC_SAMPLES	48u
#define CLOCKS_XOSC_NEVER	0xffffffffu

struct xosc_start {
	uint32_t status_at_entry;	/* XOSC STATUS as the ROM left it: running, it is kept, and not measured */
	uint32_t rosc_at_entry;		/* ROSC STATUS as the ROM left it */
	uint32_t measured;		/* the crystal was off, and this boot measured its start */
	uint32_t stable_us;		/* STATUS.STABLE: 256 crystal cycles counted */
	uint32_t true_us;		/* when the run of true samples to the last began; CLOCKS_XOSC_NEVER */
	uint32_t sample_us;		/* one sample's length */
	uint32_t rosc_khz;		/* the ring oscillator, measured once the crystal is clk_ref */
	uint16_t permille[CLOCKS_XOSC_SAMPLES];
};

struct vreg_step {
	uint32_t vreg_before, vreg_after;	/* POWMAN VREG */
	uint32_t ok_us;				/* from the write to VOUT_OK */
};

/*
 * Every wait in clocks_init() is bounded. One that runs out calls clocks_failed() with its stage, which the image
 * provides and does not return.
 */
enum clocks_stage {
	CLOCKS_STAGE_SYS_ON_REF = 1,	/* clk_sys onto clk_ref */
	CLOCKS_STAGE_ROSC,		/* the ring oscillator stable */
	CLOCKS_STAGE_REF_ON_ROSC,	/* clk_ref onto the ring oscillator */
	CLOCKS_STAGE_XOSC,		/* the crystal stable */
	CLOCKS_STAGE_FC0,		/* a frequency count done */
	CLOCKS_STAGE_REF_ON_XOSC,	/* clk_ref onto the crystal */
	CLOCKS_STAGE_RESET,		/* a block out of reset */
	CLOCKS_STAGE_VREG,		/* the regulator's update and VOUT_OK */
	CLOCKS_STAGE_PLL_SYS,		/* PLL_SYS locked */
	CLOCKS_STAGE_PLL_USB,		/* PLL_USB locked */
	CLOCKS_STAGE_SYS_ON_PLL,	/* clk_sys onto PLL_SYS */
	CLOCKS_STAGE_GENERATOR,		/* clk_peri or clk_usb stopped */
};

__attribute__((noreturn)) void clocks_failed(enum clocks_stage stage);
void clocks_init(struct xosc_start *xosc, struct vreg_step *vreg);

/*
 * The fewest clocks the log needs, for a boot after one whose bring-up stopped: the crystal (started with the
 * datasheet's delay if it is off), clk_ref on it, the timer's tick, PLL_USB, and clk_sys and clk_usb at 48 MHz from
 * it. No regulator step, no PLL_SYS, no measurement.
 */
void clocks_init_safe(void);
uint32_t clocks_measure_khz(uint32_t fc0_src);	/* against clk_ref, once it is the crystal */

/* TIMER0's microsecond count, running from clocks_init() on (8.5, 12.8) */
static inline uint32_t time_us(void)
{
	return readl(TIMER0_BASE + TIMER_TIMERAWL);
}

static inline void delay_us(uint32_t us)
{
	uint32_t t0 = time_us();

	while (time_us() - t0 < us)
		;
}

#endif
