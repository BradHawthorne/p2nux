// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The Fruit Jam's PSRAM: brought up on the QMI's chip select 1, measured, and filled by words. The numbers are
 * psram_qmi.h's; this file is the order the hardware needs them in.
 */
#include "psram.h"
#include "psram_qmi.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/regs/qmi.h"
#include "hardware/regs/xip.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"

/* psram_qmi.h's field positions are the register map's. */
_Static_assert(PSRAM_QMI_DIRECT_EN == QMI_DIRECT_CSR_EN_BITS, "DIRECT_CSR.EN");
_Static_assert(PSRAM_QMI_DIRECT_BUSY == QMI_DIRECT_CSR_BUSY_BITS, "DIRECT_CSR.BUSY");
_Static_assert(PSRAM_QMI_DIRECT_AUTO_CS1N == QMI_DIRECT_CSR_AUTO_CS1N_BITS, "DIRECT_CSR.AUTO_CS1N");
_Static_assert(PSRAM_QMI_DIRECT_CLKDIV_LSB == QMI_DIRECT_CSR_CLKDIV_LSB, "DIRECT_CSR.CLKDIV");
_Static_assert(PSRAM_QMI_TX_NOPUSH == QMI_DIRECT_TX_NOPUSH_BITS, "DIRECT_TX.NOPUSH");
_Static_assert(PSRAM_QMI_TIMING_COOLDOWN_LSB == QMI_M1_TIMING_COOLDOWN_LSB, "M1_TIMING.COOLDOWN");
_Static_assert(PSRAM_QMI_TIMING_PAGEBREAK_LSB == QMI_M1_TIMING_PAGEBREAK_LSB, "M1_TIMING.PAGEBREAK");
_Static_assert(PSRAM_QMI_PAGEBREAK_1024 == QMI_M1_TIMING_PAGEBREAK_VALUE_1024, "PAGEBREAK 1024");
_Static_assert(PSRAM_QMI_TIMING_MAX_SELECT_LSB == QMI_M1_TIMING_MAX_SELECT_LSB, "M1_TIMING.MAX_SELECT");
_Static_assert(PSRAM_QMI_MAX_SELECT_MAX << PSRAM_QMI_TIMING_MAX_SELECT_LSB == QMI_M1_TIMING_MAX_SELECT_BITS,
	       "MAX_SELECT's width");
_Static_assert(PSRAM_QMI_TIMING_MIN_DESELECT_LSB == QMI_M1_TIMING_MIN_DESELECT_LSB, "M1_TIMING.MIN_DESELECT");
_Static_assert(PSRAM_QMI_MIN_DESELECT_MAX << PSRAM_QMI_TIMING_MIN_DESELECT_LSB == QMI_M1_TIMING_MIN_DESELECT_BITS,
	       "MIN_DESELECT's width");
_Static_assert(PSRAM_QMI_TIMING_RXDELAY_LSB == QMI_M1_TIMING_RXDELAY_LSB, "M1_TIMING.RXDELAY");
_Static_assert(PSRAM_QMI_RXDELAY_MAX << PSRAM_QMI_TIMING_RXDELAY_LSB == QMI_M1_TIMING_RXDELAY_BITS,
	       "RXDELAY's width");
_Static_assert(PSRAM_QMI_TIMING_CLKDIV_LSB == QMI_M1_TIMING_CLKDIV_LSB, "M1_TIMING.CLKDIV");
_Static_assert(PSRAM_QMI_FMT_PREFIX_WIDTH_LSB == QMI_M1_RFMT_PREFIX_WIDTH_LSB, "RFMT.PREFIX_WIDTH");
_Static_assert(PSRAM_QMI_FMT_ADDR_WIDTH_LSB == QMI_M1_RFMT_ADDR_WIDTH_LSB, "RFMT.ADDR_WIDTH");
_Static_assert(PSRAM_QMI_FMT_SUFFIX_WIDTH_LSB == QMI_M1_RFMT_SUFFIX_WIDTH_LSB, "RFMT.SUFFIX_WIDTH");
_Static_assert(PSRAM_QMI_FMT_DUMMY_WIDTH_LSB == QMI_M1_RFMT_DUMMY_WIDTH_LSB, "RFMT.DUMMY_WIDTH");
_Static_assert(PSRAM_QMI_FMT_DATA_WIDTH_LSB == QMI_M1_RFMT_DATA_WIDTH_LSB, "RFMT.DATA_WIDTH");
_Static_assert(PSRAM_QMI_FMT_PREFIX_LEN_LSB == QMI_M1_RFMT_PREFIX_LEN_LSB, "RFMT.PREFIX_LEN");
_Static_assert(PSRAM_QMI_FMT_DUMMY_LEN_LSB == QMI_M1_RFMT_DUMMY_LEN_LSB, "RFMT.DUMMY_LEN");
_Static_assert(PSRAM_QMI_WIDTH_QUAD == QMI_M1_RFMT_DATA_WIDTH_VALUE_Q, "quad width");
_Static_assert(PSRAM_QMI_PREFIX_LEN_8 == QMI_M1_RFMT_PREFIX_LEN_VALUE_8, "8-bit prefix");
_Static_assert(PSRAM_READ_WAIT_CYCLES == QMI_M1_RFMT_DUMMY_LEN_VALUE_24, "6 quad wait cycles are 24 dummy bits");
_Static_assert(PSRAM_QMI_FMT_PREFIX_WIDTH_LSB == QMI_M1_WFMT_PREFIX_WIDTH_LSB &&
	       PSRAM_QMI_FMT_ADDR_WIDTH_LSB == QMI_M1_WFMT_ADDR_WIDTH_LSB &&
	       PSRAM_QMI_FMT_SUFFIX_WIDTH_LSB == QMI_M1_WFMT_SUFFIX_WIDTH_LSB &&
	       PSRAM_QMI_FMT_DUMMY_WIDTH_LSB == QMI_M1_WFMT_DUMMY_WIDTH_LSB &&
	       PSRAM_QMI_FMT_DATA_WIDTH_LSB == QMI_M1_WFMT_DATA_WIDTH_LSB &&
	       PSRAM_QMI_FMT_PREFIX_LEN_LSB == QMI_M1_WFMT_PREFIX_LEN_LSB, "WFMT shares RFMT's low fields");
_Static_assert(XIP_CTRL_WRITABLE_M1_BITS == 1u << 11, "XIP_CTRL.WRITABLE_M1");

/* Enough polls that a working QMI never runs out, few enough that a dead one fails well within a second. */
#define PSRAM_BUSY_POLLS 1000000u

/* Inlined: it runs while direct mode is on, when flash cannot be read. */
static inline __attribute__((always_inline)) bool psram_qmi_idle(void)
{
	for (uint32_t n = PSRAM_BUSY_POLLS; n; n--)
		if (!(qmi_hw->direct_csr & PSRAM_QMI_DIRECT_BUSY))
			return true;
	return false;
}

/*
 * Every word is worked out first, from a clock read now: clock_get_hz() lives in flash, and between turning
 * direct mode on and off nothing may read flash. In that window there are only register stores and the two
 * bounded waits, so a QMI that never goes idle returns an error instead of hanging before any console exists,
 * and every return turns direct mode off first, so the caller (in flash) can report it.
 */
int __no_inline_not_in_flash_func(psram_init)(uint cs_pin)
{
	uint32_t timing = psram_qmi_timing_word(clock_get_hz(clk_sys));

	/* A register value before the window opens: the compiler may not sink the division (a library call) into it. */
	__asm volatile ("" : "+r" (timing));
	gpio_set_function(cs_pin, GPIO_FUNC_XIP_CS1);

	qmi_hw->direct_csr = PSRAM_QMI_DIRECT_CSR;
	if (!psram_qmi_idle()) {	/* a memory-mapped transfer still finishing */
		qmi_hw->direct_csr = 0;	/* every return leaves direct mode: the caller is in flash */
		return 1;
	}
	qmi_hw->direct_tx = PSRAM_QMI_TX_ENTER_QUAD;
	if (!psram_qmi_idle()) {
		qmi_hw->direct_csr = 0;
		return 2;
	}

	qmi_hw->m[1].timing = timing;
	qmi_hw->m[1].rfmt = PSRAM_QMI_RFMT;
	qmi_hw->m[1].rcmd = PSRAM_QMI_RCMD;
	qmi_hw->m[1].wfmt = PSRAM_QMI_WFMT;
	qmi_hw->m[1].wcmd = PSRAM_QMI_WCMD;
	qmi_hw->direct_csr = 0;

	/* XIP drops writes to a window that is not marked writable. */
	hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
	return 0;
}

/*
 * The size, found by aliasing: a smaller part answers every access and wraps, so a declared size that is wrong
 * would put Linux's memory over an alias of itself. A witness is written at offset 0, then a different value at
 * each candidate size in turn; the first write that changes the witness has wrapped onto it, and that candidate is
 * the size. If none does, the part fills chip select 1's window. Everything goes through the uncached alias: a
 * cached read can be answered by the cache with no part fitted at all.
 *
 * Returns bytes, or 0 if the memory does not hold a value.
 */
uint32_t __no_inline_not_in_flash_func(psram_measure_bytes)(void)
{
	volatile uint32_t *const base = (volatile uint32_t *)(uintptr_t)PSRAM_NOCACHE_BASE;
	static const uint32_t candidate[] = { 1u << 20, 2u << 20, 4u << 20 };
	const uint32_t witness = 0xA5A5A5A5u;

	base[0] = witness;
	if (base[0] != witness)
		return 0;

	for (unsigned i = 0; i < sizeof candidate / sizeof candidate[0]; i++) {
		volatile uint32_t *const at = (volatile uint32_t *)(uintptr_t)(PSRAM_NOCACHE_BASE + candidate[i]);
		const uint32_t marker = 0x5A5A0000u | candidate[i] >> 20;

		base[0] = witness;
		*at = marker;
		if (base[0] != witness)
			return candidate[i];
	}
	base[0] = witness;
	return PSRAM_WINDOW_BYTES;
}

void __no_inline_not_in_flash_func(psram_blit_words)(void *dst, const void *src, uint32_t bytes)
{
	volatile uint32_t *d = (volatile uint32_t *)dst;
	const uint32_t *s = (const uint32_t *)src;

	for (uint32_t i = 0; i < bytes / 4u; i++)
		d[i] = s[i];
}
