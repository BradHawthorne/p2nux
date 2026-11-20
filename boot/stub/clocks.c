// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The stub's clocks (clocks.h), set in the datasheet's order: clk_sys onto clk_ref; on a power-on, clk_ref onto the
 * ring oscillator while the crystal is started and measured; clk_ref onto the crystal, the timer's tick, the core
 * voltage raised, both PLLs locked, then clk_sys, clk_peri and clk_usb onto them (8.1.6.1, 8.2, 8.6). Datasheet build
 * 80d627281ed5, as rp2350.h.
 */
#include "clocks.h"

/*
 * PLL_SYS: 12 MHz x 108 = 1296 MHz, / 4 / 1 = 324 MHz. PLL_USB: 12 MHz x 120 = 1440 MHz, / 6 / 5 = 48 MHz. Each VCO is
 * the highest that divides to its output, for the least jitter (8.6.3.1), inside 750-1600 MHz with FBDIV in 16-320
 * and the post dividers in 1-7, the larger first (8.6.3). 324 MHz is above the 150 MHz the datasheet gives for the
 * system PLL's clock generators (8.6.3): the board's measurements, not the datasheet, carry this operating point.
 */
#define PLL_SYS_FBDIV		108u
#define PLL_SYS_POSTDIV1	4u
#define PLL_SYS_POSTDIV2	1u
#define PLL_USB_FBDIV		120u
#define PLL_USB_POSTDIV1	6u
#define PLL_USB_POSTDIV2	5u

#define VCO_OK(fbdiv)		(CLOCKS_XOSC_KHZ * (fbdiv) >= 750000u && CLOCKS_XOSC_KHZ * (fbdiv) <= 1600000u)
_Static_assert(VCO_OK(PLL_SYS_FBDIV) && VCO_OK(PLL_USB_FBDIV), "a VCO outside 750-1600 MHz");
_Static_assert(CLOCKS_XOSC_KHZ * PLL_SYS_FBDIV / PLL_SYS_POSTDIV1 / PLL_SYS_POSTDIV2 == CLOCKS_SYS_KHZ, "clk_sys");
_Static_assert(CLOCKS_XOSC_KHZ * PLL_USB_FBDIV / PLL_USB_POSTDIV1 / PLL_USB_POSTDIV2 == CLOCKS_USB_KHZ, "clk_usb");
_Static_assert(PLL_SYS_POSTDIV1 >= PLL_SYS_POSTDIV2 && PLL_USB_POSTDIV1 >= PLL_USB_POSTDIV2, "the larger first");

#define FC0_SAMPLE_INTERVAL	7u	/* about 128 us: some 1,500 crystal cycles a sample */
#define FC0_MEASURE_INTERVAL	10u	/* about 1 ms */
/*
 * A bound on every wait, in polls: some 20 million, a few seconds at the slowest clk_sys the ROM can leave (18.4 MHz,
 * 8.1.2.2), and far inside the watchdog's first load (first_light.c)
 */
#define WAIT_POLLS		20000000u
#define WAIT(cond, stage)						\
	do {								\
		for (uint32_t polls_ = 0; !(cond); polls_++)		\
			if (polls_ > WAIT_POLLS)			\
				clocks_failed(stage);			\
	} while (0)
#define XOSC_RUNNING		(XOSC_STATUS_ENABLED | XOSC_STATUS_STABLE)
#define XOSC_STARTUP_DEFAULT	47u		/* 1 ms at 12 MHz, the datasheet's (8.2.4), for any later start */

/* SysTick on the processor clock, as a cycle count while clk_sys runs from the ring oscillator */
static uint32_t cyc_last, cyc_total;

static void cyc_start(void)
{
	writel(0xffffff, PPB_BASE + M33_SYST_RVR);
	writel(0, PPB_BASE + M33_SYST_CVR);
	writel(M33_SYST_CSR_CLKSOURCE | M33_SYST_CSR_ENABLE, PPB_BASE + M33_SYST_CSR);
	cyc_last = readl(PPB_BASE + M33_SYST_CVR);
	cyc_total = 0;
}

static uint32_t cyc(void)
{
	uint32_t now = readl(PPB_BASE + M33_SYST_CVR);

	cyc_total += (cyc_last - now) & 0xffffff;
	cyc_last = now;
	return cyc_total;
}

static void cyc_stop(void)
{
	writel(0, PPB_BASE + M33_SYST_CSR);	/* SysTick off, as the kernel's contract has it */
	writel(0, PPB_BASE + M33_SYST_CVR);
}

static void fc0_start(uint32_t src, uint32_t interval)
{
	WAIT(!(readl(CLOCKS_BASE + CLOCKS_FC0_STATUS) & CLOCKS_FC0_STATUS_RUNNING), CLOCKS_STAGE_FC0);
	writel(CLOCKS_XOSC_KHZ, CLOCKS_BASE + CLOCKS_FC0_REF_KHZ);
	writel(interval, CLOCKS_BASE + CLOCKS_FC0_INTERVAL);
	writel(src, CLOCKS_BASE + CLOCKS_FC0_SRC);
}

static int fc0_done(void)
{
	return !!(readl(CLOCKS_BASE + CLOCKS_FC0_STATUS) & CLOCKS_FC0_STATUS_DONE);
}

static uint32_t fc0_result(void)
{
	return readl(CLOCKS_BASE + CLOCKS_FC0_RESULT);	/* KHZ and FRAC: 1/32 kHz units */
}

uint32_t clocks_measure_khz(uint32_t fc0_src)
{
	fc0_start(fc0_src, FC0_MEASURE_INTERVAL);
	WAIT(fc0_done(), CLOCKS_STAGE_FC0);
	return FIELD_GET(CLOCKS_FC0_RESULT_KHZ, fc0_result());
}

static void unreset(uint32_t bits)
{
	reg_clr(RESETS_BASE + RESETS_RESET, bits);
	WAIT((readl(RESETS_BASE + RESETS_RESET_DONE) & bits) == bits, CLOCKS_STAGE_RESET);
}

/* a generator without a glitchless mux: stopped, and seen stopped, before its aux mux changes (8.1.3.2) */
static void generator_stop(uint32_t ctrl, uint32_t enable, uint32_t enabled)
{
	reg_clr(CLOCKS_BASE + ctrl, enable);
	WAIT(!(readl(CLOCKS_BASE + ctrl) & enabled), CLOCKS_STAGE_GENERATOR);
}

static void generator_start(uint32_t ctrl, uint32_t enable, uint32_t auxsrc)
{
	writel(auxsrc, CLOCKS_BASE + ctrl);
	reg_set(CLOCKS_BASE + ctrl, enable);
}

/*
 * The glitchless mux moves alone, its aux mux untouched: the source it leaves must keep running until SELECTED shows
 * the switch done, and an aux mux changes only while its glitchless mux is away from it (8.1.3.2). The first first
 * light wrote SRC and AUXSRC together, moving the aux mux under a running clk_sys onto a PLL that was off: the likely
 * cause of the chip it stopped, the watchdog with it (step 2's notes).
 */
static void sys_on_ref(void)
{
	reg_clr(CLOCKS_BASE + CLOCKS_CLK_SYS_CTRL, CLOCKS_CLK_SYS_CTRL_SRC);	/* SRC 0: clk_ref */
	WAIT(readl(CLOCKS_BASE + CLOCKS_CLK_SYS_SELECTED) & BIT(CLOCKS_CLK_SYS_CTRL_SRC_CLK_REF), CLOCKS_STAGE_SYS_ON_REF);
	generator_stop(CLOCKS_CLK_PERI_CTRL, CLOCKS_CLK_PERI_CTRL_ENABLE, CLOCKS_CLK_PERI_CTRL_ENABLED);
	generator_stop(CLOCKS_CLK_USB_CTRL, CLOCKS_CLK_USB_CTRL_ENABLE, CLOCKS_CLK_USB_CTRL_ENABLED);
}

/*
 * clk_ref must not pass 25 MHz (8.2.3). An A3 ROM runs the ring oscillator four times faster, up to 96 MHz, and keeps
 * clk_ref near 11 MHz with a larger divisor (8.3 note): on the ring oscillator clk_ref is divided by 4, at most 24 MHz.
 * A larger divisor is set before the switch, a smaller one after, so clk_ref is never over its limit in between.
 */
#define REF_DIV_ROSC		4u

static void ref_on(uint32_t src, uint32_t div, enum clocks_stage stage)
{
	const uintptr_t ctrl = CLOCKS_BASE + CLOCKS_CLK_REF_CTRL, divr = CLOCKS_BASE + CLOCKS_CLK_REF_DIV;
	const uint32_t want = FIELD_PREP(CLOCKS_CLK_REF_DIV_INT, div);

	if (want > readl(divr))
		writel(want, divr);
	writel((readl(ctrl) & ~CLOCKS_CLK_REF_CTRL_SRC) | FIELD_PREP(CLOCKS_CLK_REF_CTRL_SRC, src), ctrl);
	WAIT(readl(CLOCKS_BASE + CLOCKS_CLK_REF_SELECTED) & BIT(src), stage);
	writel(want, divr);
}

/* clk_sys onto its aux mux's source: set while the glitchless mux holds clk_ref, which sys_on_ref() saw done */
static void sys_on_aux(uint32_t auxsrc)
{
	const uintptr_t ctrl = CLOCKS_BASE + CLOCKS_CLK_SYS_CTRL;

	writel(FIELD_PREP(CLOCKS_CLK_SYS_DIV_INT, 1), CLOCKS_BASE + CLOCKS_CLK_SYS_DIV);
	writel(FIELD_PREP(CLOCKS_CLK_SYS_CTRL_AUXSRC, auxsrc) |
	       FIELD_PREP(CLOCKS_CLK_SYS_CTRL_SRC, CLOCKS_CLK_SYS_CTRL_SRC_CLK_REF), ctrl);
	reg_set(ctrl, FIELD_PREP(CLOCKS_CLK_SYS_CTRL_SRC, CLOCKS_CLK_SYS_CTRL_SRC_CLKSRC_CLK_SYS_AUX));
	WAIT(readl(CLOCKS_BASE + CLOCKS_CLK_SYS_SELECTED) & BIT(CLOCKS_CLK_SYS_CTRL_SRC_CLKSRC_CLK_SYS_AUX),
	     CLOCKS_STAGE_SYS_ON_PLL);
}

/* a sample is done; STATUS.STABLE is watched while it runs */
static int sample_done(uint32_t *stable, uint32_t t0)
{
	if (!*stable && (readl(XOSC_BASE + XOSC_STATUS) & XOSC_STATUS_STABLE))
		*stable = cyc() - t0;
	return fc0_done();
}

/*
 * A crystal the ROM left running is kept: it is not stopped to be measured, since nothing may run from it then
 * (Table 631). One the ROM left off, a power-on's, is started with the shortest delay and sampled from the moment it is
 * enabled, with clk_ref on the ring oscillator.
 */
static void xosc_start(struct xosc_start *x)
{
	const uint32_t range = FIELD_PREP(XOSC_CTRL_FREQ_RANGE, XOSC_CTRL_FREQ_RANGE_1_15MHZ);
	uint32_t raw[CLOCKS_XOSC_SAMPLES], end[CLOCKS_XOSC_SAMPLES], t0, stable = 0, settled = 0, first, n, khz;

	x->status_at_entry = readl(XOSC_BASE + XOSC_STATUS);
	x->rosc_at_entry = readl(ROSC_BASE + ROSC_STATUS);
	if (x->status_at_entry & XOSC_STATUS_ENABLED) {
		WAIT((readl(XOSC_BASE + XOSC_STATUS) & XOSC_RUNNING) == XOSC_RUNNING, CLOCKS_STAGE_XOSC);
		ref_on(CLOCKS_CLK_REF_CTRL_SRC_XOSC_CLKSRC, 1, CLOCKS_STAGE_REF_ON_XOSC);
		if (x->rosc_at_entry & ROSC_STATUS_STABLE)
			x->rosc_khz = clocks_measure_khz(CLOCKS_FC0_SRC_ROSC_CLKSRC);
		return;
	}
	writel((readl(ROSC_BASE + ROSC_CTRL) & ~ROSC_CTRL_ENABLE) | FIELD_PREP(ROSC_CTRL_ENABLE, ROSC_CTRL_ENABLE_ENABLE),
	       ROSC_BASE + ROSC_CTRL);
	WAIT(readl(ROSC_BASE + ROSC_STATUS) & ROSC_STATUS_STABLE, CLOCKS_STAGE_ROSC);
	ref_on(CLOCKS_CLK_REF_CTRL_SRC_ROSC_CLKSRC_PH, REF_DIV_ROSC, CLOCKS_STAGE_REF_ON_ROSC);

	x->measured = 1;
	cyc_start();
	writel(FIELD_PREP(XOSC_STARTUP_DELAY, 1), XOSC_BASE + XOSC_STARTUP);	/* the shortest; X4 cleared */
	t0 = cyc();
	writel(range | FIELD_PREP(XOSC_CTRL_ENABLE, XOSC_CTRL_ENABLE_ENABLE), XOSC_BASE + XOSC_CTRL);
	for (n = 0; n < CLOCKS_XOSC_SAMPLES; n++) {
		fc0_start(CLOCKS_FC0_SRC_XOSC_CLKSRC, FC0_SAMPLE_INTERVAL);
		WAIT(sample_done(&stable, t0), CLOCKS_STAGE_FC0);
		raw[n] = fc0_result();
		end[n] = cyc() - t0;
	}
	WAIT(readl(XOSC_BASE + XOSC_STATUS) & XOSC_STATUS_STABLE, CLOCKS_STAGE_XOSC);
	if (!stable)
		stable = cyc() - t0;
	/* settled: the mean of four samples, taken after four times as long again */
	WAIT(cyc() - t0 >= 4u * end[CLOCKS_XOSC_SAMPLES - 1], CLOCKS_STAGE_XOSC);
	for (n = 0; n < 4; n++) {
		fc0_start(CLOCKS_FC0_SRC_XOSC_CLKSRC, FC0_SAMPLE_INTERVAL);
		WAIT(fc0_done(), CLOCKS_STAGE_FC0);
		settled += fc0_result() / 4u;
	}
	/* the first sample of the run of true ones that lasts to the end */
	first = CLOCKS_XOSC_SAMPLES;
	for (n = CLOCKS_XOSC_SAMPLES; n-- > 0;) {
		uint32_t off = raw[n] > settled ? raw[n] - settled : settled - raw[n];

		if ((uint64_t)off * 1000000u > (uint64_t)settled * CLOCKS_XOSC_TRUE_PPM)
			break;
		first = n;
	}
	for (n = 0; n < CLOCKS_XOSC_SAMPLES; n++)
		x->permille[n] = settled ? (uint16_t)(raw[n] * 1000u / settled) : 0;
	/* the crystal is clk_ref: the ring oscillator's speed turns cycles into microseconds */
	ref_on(CLOCKS_CLK_REF_CTRL_SRC_XOSC_CLKSRC, 1, CLOCKS_STAGE_REF_ON_XOSC);
	cyc_stop();
	x->rosc_khz = clocks_measure_khz(CLOCKS_FC0_SRC_ROSC_CLKSRC);
	khz = x->rosc_khz / REF_DIV_ROSC;	/* the cycles were clk_sys's, on clk_ref, on the ring oscillator */
	if (!khz)
		return;
	x->stable_us = stable * 1000u / khz;
	/* a true sample began when the one before it ended */
	x->true_us = first == CLOCKS_XOSC_SAMPLES ? CLOCKS_XOSC_NEVER : first ? end[first - 1] * 1000u / khz : 0;
	x->sample_us = (end[CLOCKS_XOSC_SAMPLES - 1] - end[0]) / (CLOCKS_XOSC_SAMPLES - 1) * 1000u / khz;
	writel(FIELD_PREP(XOSC_STARTUP_DELAY, XOSC_STARTUP_DEFAULT), XOSC_BASE + XOSC_STARTUP);
}

static void ticks_start(void)
{
	writel(CLOCKS_XOSC_KHZ / 1000u, TICKS_BASE + TICKS_TIMER0_CYCLES);
	writel(TICKS_TIMER0_CTRL_ENABLE, TICKS_BASE + TICKS_TIMER0_CTRL);
	writel(CLOCKS_XOSC_KHZ / 1000u, TICKS_BASE + TICKS_WATCHDOG_CYCLES);
	writel(TICKS_WATCHDOG_CTRL_ENABLE, TICKS_BASE + TICKS_WATCHDOG_CTRL);
	unreset(RESETS_RESET_TIMER0);
}

/* VREG takes writes once unlocked, and none while an update is in progress (6.3.2, rp2350.h) */
static void vreg_raise(struct vreg_step *v)
{
	const uintptr_t vreg = POWMAN_BASE + POWMAN_VREG;
	uint32_t t0;

	v->vreg_before = readl(vreg);
	writel(POWMAN_PASSWORD | (readl(POWMAN_BASE + POWMAN_VREG_CTRL) & 0xffff) | POWMAN_VREG_CTRL_UNLOCK,
	       POWMAN_BASE + POWMAN_VREG_CTRL);
	WAIT(!(readl(vreg) & POWMAN_VREG_UPDATE_IN_PROGRESS), CLOCKS_STAGE_VREG);
	t0 = time_us();
	writel(POWMAN_PASSWORD | (readl(vreg) & 0xffff & ~POWMAN_VREG_VSEL) |
	       FIELD_PREP(POWMAN_VREG_VSEL, POWMAN_VREG_VSEL_1_30V), vreg);
	WAIT(!(readl(vreg) & POWMAN_VREG_UPDATE_IN_PROGRESS), CLOCKS_STAGE_VREG);
	WAIT(readl(POWMAN_BASE + POWMAN_VREG_STS) & POWMAN_VREG_STS_VOUT_OK, CLOCKS_STAGE_VREG);
	v->ok_us = time_us() - t0;
	v->vreg_after = readl(vreg);
	t0 = time_us();
	WAIT(time_us() - t0 >= 1000, CLOCKS_STAGE_VREG);	/* a margin until the step's own settling is measured */
}

static void pll_start(uintptr_t pll, uint32_t reset_bit, uint32_t fbdiv, uint32_t postdiv1, uint32_t postdiv2,
		      enum clocks_stage stage)
{
	reg_set(RESETS_BASE + RESETS_RESET, reset_bit);
	unreset(reset_bit);
	writel(FIELD_PREP(PLL_CS_REFDIV, 1), pll + PLL_CS);
	writel(fbdiv, pll + PLL_FBDIV_INT);
	reg_clr(pll + PLL_PWR, PLL_PWR_PD | PLL_PWR_VCOPD);
	WAIT(readl(pll + PLL_CS) & PLL_CS_LOCK, stage);
	writel(FIELD_PREP(PLL_PRIM_POSTDIV1, postdiv1) | FIELD_PREP(PLL_PRIM_POSTDIV2, postdiv2), pll + PLL_PRIM);
	reg_clr(pll + PLL_PWR, PLL_PWR_POSTDIVPD);
}

static void usb_on(void)
{
	writel(FIELD_PREP(CLOCKS_CLK_USB_DIV_INT, 1), CLOCKS_BASE + CLOCKS_CLK_USB_DIV);
	generator_start(CLOCKS_CLK_USB_CTRL, CLOCKS_CLK_USB_CTRL_ENABLE,
			FIELD_PREP(CLOCKS_CLK_USB_CTRL_AUXSRC, CLOCKS_CLK_USB_CTRL_AUXSRC_CLKSRC_PLL_USB));
}

void clocks_init(struct xosc_start *xosc, struct vreg_step *vreg)
{
	sys_on_ref();
	xosc_start(xosc);
	ticks_start();
	vreg_raise(vreg);
	pll_start(PLL_SYS_BASE, RESETS_RESET_PLL_SYS, PLL_SYS_FBDIV, PLL_SYS_POSTDIV1, PLL_SYS_POSTDIV2, CLOCKS_STAGE_PLL_SYS);
	pll_start(PLL_USB_BASE, RESETS_RESET_PLL_USB, PLL_USB_FBDIV, PLL_USB_POSTDIV1, PLL_USB_POSTDIV2, CLOCKS_STAGE_PLL_USB);

	sys_on_aux(CLOCKS_CLK_SYS_CTRL_AUXSRC_CLKSRC_PLL_SYS);

	/* clk_peri and clk_usb have no glitchless mux: each was stopped above, and starts on its new source */
	writel(FIELD_PREP(CLOCKS_CLK_PERI_DIV_INT, 1), CLOCKS_BASE + CLOCKS_CLK_PERI_DIV);
	generator_start(CLOCKS_CLK_PERI_CTRL, CLOCKS_CLK_PERI_CTRL_ENABLE,
			FIELD_PREP(CLOCKS_CLK_PERI_CTRL_AUXSRC, CLOCKS_CLK_PERI_CTRL_AUXSRC_CLK_SYS));
	usb_on();
}

void clocks_init_safe(void)
{
	sys_on_ref();
	if (!(readl(XOSC_BASE + XOSC_STATUS) & XOSC_STATUS_ENABLED)) {
		writel(FIELD_PREP(XOSC_STARTUP_DELAY, XOSC_STARTUP_DEFAULT), XOSC_BASE + XOSC_STARTUP);
		writel(FIELD_PREP(XOSC_CTRL_FREQ_RANGE, XOSC_CTRL_FREQ_RANGE_1_15MHZ) |
		       FIELD_PREP(XOSC_CTRL_ENABLE, XOSC_CTRL_ENABLE_ENABLE), XOSC_BASE + XOSC_CTRL);
	}
	WAIT((readl(XOSC_BASE + XOSC_STATUS) & XOSC_RUNNING) == XOSC_RUNNING, CLOCKS_STAGE_XOSC);
	ref_on(CLOCKS_CLK_REF_CTRL_SRC_XOSC_CLKSRC, 1, CLOCKS_STAGE_REF_ON_XOSC);
	ticks_start();
	pll_start(PLL_USB_BASE, RESETS_RESET_PLL_USB, PLL_USB_FBDIV, PLL_USB_POSTDIV1, PLL_USB_POSTDIV2,
		  CLOCKS_STAGE_PLL_USB);
	sys_on_aux(CLOCKS_CLK_SYS_CTRL_AUXSRC_CLKSRC_PLL_USB);
	usb_on();
}
