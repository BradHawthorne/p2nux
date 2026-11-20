/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The Fruit Jam's PSRAM on the RP2350's QMI, as numbers: every word psram_init() writes, computed here without
 * the SDK so the host can test it (tools/tests/test_psram_qmi.py). psram.c checks these field positions against
 * the SDK's register definitions at compile time.
 *
 * The part, an APS6404L-3SQR on chip select 1 (AP Memory datasheet, rev. 2.3: command table, AC characteristics):
 *   - it powers up in SPI mode; 'h35 (Enter Quad Mode, sent in SPI) moves it to QPI;
 *   - in QPI, 'hEB reads with 6 wait cycles and 'h38 writes with none, command, address and data all quad;
 *   - CE# must stay high at least 18 ns between bursts (tCPH) and low at most 8 us (tCEM, standard grade);
 *   - pages are 1 KiB, and a burst that crosses one is limited to 84 MHz;
 *   - CLK is at most 109 MHz at 3.3 V; above 84 MHz the datasheet recommends sampling read data on CLK's falling
 *     edge.
 *
 * The QMI (RP2350 datasheet, QMI registers):
 *   - M1_TIMING's MAX_SELECT counts 64 system clocks (0 means no limit), and a transfer already in flight when it
 *     expires is finished first: at most a command, an address and one cache line of data;
 *   - after a deselect, the QMI holds chip select high for half an SCK cycle, rounded up to whole system clocks,
 *     and then MIN_DESELECT more;
 *   - RXDELAY delays the read sample by half system clocks;
 *   - in direct mode a memory-mapped access is a bus error, and BUSY must read 0 before the first transfer.
 */
#ifndef PSRAM_QMI_H
#define PSRAM_QMI_H

#include <stdint.h>

/* Our operating choices, inside the part's limits. */
#define PSRAM_SCK_MAX_HZ        96000000u   /* under the part's 109 MHz at 3.3 V */
#define PSRAM_SELECT_BUDGET_NS  7000u       /* tCEM's 8 us, less 1 us for the transfer in flight */
#define PSRAM_DESELECT_MIN_NS   18u         /* tCPH */
#define PSRAM_DIRECT_CLKDIV     10u         /* direct mode's SCK for 'h35: 32.4 MHz at the stub's 324 MHz */

/* The part's commands. */
#define PSRAM_CMD_ENTER_QUAD    0x35u
#define PSRAM_CMD_QUAD_READ     0xebu
#define PSRAM_CMD_QUAD_WRITE    0x38u
#define PSRAM_READ_WAIT_CYCLES  6u

/* The QMI's fields. */
#define PSRAM_QMI_DIRECT_EN             (1u << 0)
#define PSRAM_QMI_DIRECT_BUSY           (1u << 1)
#define PSRAM_QMI_DIRECT_AUTO_CS1N      (1u << 7)
#define PSRAM_QMI_DIRECT_CLKDIV_LSB     22
#define PSRAM_QMI_TX_NOPUSH             (1u << 20)

#define PSRAM_QMI_TIMING_COOLDOWN_LSB       30
#define PSRAM_QMI_TIMING_PAGEBREAK_LSB      28
#define PSRAM_QMI_TIMING_MAX_SELECT_LSB     17
#define PSRAM_QMI_TIMING_MIN_DESELECT_LSB   12
#define PSRAM_QMI_TIMING_RXDELAY_LSB        8
#define PSRAM_QMI_TIMING_CLKDIV_LSB         0
#define PSRAM_QMI_PAGEBREAK_1024            2u
#define PSRAM_QMI_MAX_SELECT_MAX            63u     /* 6 bits */
#define PSRAM_QMI_MIN_DESELECT_MAX          31u     /* 5 bits */
#define PSRAM_QMI_RXDELAY_MAX               7u      /* 3 bits */
#define PSRAM_QMI_CLKDIV_MAX                255u

/* M1_RFMT and M1_WFMT share their low fields; DUMMY_LEN is RFMT's alone and counts in 4-bit steps. */
#define PSRAM_QMI_FMT_PREFIX_WIDTH_LSB  0
#define PSRAM_QMI_FMT_ADDR_WIDTH_LSB    2
#define PSRAM_QMI_FMT_SUFFIX_WIDTH_LSB  4
#define PSRAM_QMI_FMT_DUMMY_WIDTH_LSB   6
#define PSRAM_QMI_FMT_DATA_WIDTH_LSB    8
#define PSRAM_QMI_FMT_PREFIX_LEN_LSB    12
#define PSRAM_QMI_FMT_DUMMY_LEN_LSB     16
#define PSRAM_QMI_WIDTH_QUAD            2u
#define PSRAM_QMI_PREFIX_LEN_8          1u

/* Direct mode for the one SPI command: the slow clock, the interface on, chip select 1 asserted while busy. */
#define PSRAM_QMI_DIRECT_CSR \
	(PSRAM_DIRECT_CLKDIV << PSRAM_QMI_DIRECT_CLKDIV_LSB | PSRAM_QMI_DIRECT_EN | PSRAM_QMI_DIRECT_AUTO_CS1N)
/* 'h35, nothing to read back. */
#define PSRAM_QMI_TX_ENTER_QUAD         (PSRAM_QMI_TX_NOPUSH | PSRAM_CMD_ENTER_QUAD)

/* Every phase quad and an 8-bit command; a read adds its wait cycles as dummy bits (four per quad cycle). */
#define PSRAM_QMI_FMT_QUAD \
	(PSRAM_QMI_WIDTH_QUAD << PSRAM_QMI_FMT_PREFIX_WIDTH_LSB | PSRAM_QMI_WIDTH_QUAD << PSRAM_QMI_FMT_ADDR_WIDTH_LSB | \
	 PSRAM_QMI_WIDTH_QUAD << PSRAM_QMI_FMT_SUFFIX_WIDTH_LSB | PSRAM_QMI_WIDTH_QUAD << PSRAM_QMI_FMT_DUMMY_WIDTH_LSB | \
	 PSRAM_QMI_WIDTH_QUAD << PSRAM_QMI_FMT_DATA_WIDTH_LSB | PSRAM_QMI_PREFIX_LEN_8 << PSRAM_QMI_FMT_PREFIX_LEN_LSB)
#define PSRAM_QMI_RFMT  (PSRAM_QMI_FMT_QUAD | PSRAM_READ_WAIT_CYCLES << PSRAM_QMI_FMT_DUMMY_LEN_LSB)
#define PSRAM_QMI_WFMT  PSRAM_QMI_FMT_QUAD
#define PSRAM_QMI_RCMD  PSRAM_CMD_QUAD_READ
#define PSRAM_QMI_WCMD  PSRAM_CMD_QUAD_WRITE

/* The fields of M1_TIMING at a system clock of `hz`, each held to its width. */
struct psram_qmi_timing {
	uint32_t clkdiv;        /* SCK = hz / clkdiv, at most PSRAM_SCK_MAX_HZ */
	uint32_t rxdelay;       /* half system clocks: half an SCK, the falling edge */
	uint32_t max_select;    /* 64-clock units of chip select low, within the budget, never 0 (no limit) */
	uint32_t min_deselect;  /* with the QMI's own half SCK, at least tCPH */
};

static inline uint32_t psram_qmi_div_up(uint64_t n, uint64_t d)
{
	return (uint32_t)((n + d - 1u) / d);
}

static inline struct psram_qmi_timing psram_qmi_timing_at(uint32_t hz)
{
	struct psram_qmi_timing t;
	uint32_t half_sck, deselect, select;

	t.clkdiv = psram_qmi_div_up(hz, PSRAM_SCK_MAX_HZ);
	if (t.clkdiv < 1u)
		t.clkdiv = 1u;
	if (t.clkdiv > PSRAM_QMI_CLKDIV_MAX)
		t.clkdiv = PSRAM_QMI_CLKDIV_MAX;

	t.rxdelay = t.clkdiv < PSRAM_QMI_RXDELAY_MAX ? t.clkdiv : PSRAM_QMI_RXDELAY_MAX;

	select = (uint32_t)((uint64_t)PSRAM_SELECT_BUDGET_NS * hz / (64u * 1000000000ull));
	t.max_select = select < 1u ? 1u : select > PSRAM_QMI_MAX_SELECT_MAX ? PSRAM_QMI_MAX_SELECT_MAX : select;

	half_sck = (t.clkdiv + 1u) / 2u;
	deselect = psram_qmi_div_up((uint64_t)PSRAM_DESELECT_MIN_NS * hz, 1000000000ull);
	t.min_deselect = deselect <= half_sck ? 0u : deselect - half_sck;
	if (t.min_deselect > PSRAM_QMI_MIN_DESELECT_MAX)
		t.min_deselect = PSRAM_QMI_MIN_DESELECT_MAX;
	return t;
}

/* M1_TIMING: bursts broken at the part's 1 KiB pages, chip select kept 64 clocks after a transfer for the next. */
static inline uint32_t psram_qmi_timing_word(uint32_t hz)
{
	struct psram_qmi_timing t = psram_qmi_timing_at(hz);

	return 1u << PSRAM_QMI_TIMING_COOLDOWN_LSB |
	       PSRAM_QMI_PAGEBREAK_1024 << PSRAM_QMI_TIMING_PAGEBREAK_LSB |
	       t.max_select << PSRAM_QMI_TIMING_MAX_SELECT_LSB |
	       t.min_deselect << PSRAM_QMI_TIMING_MIN_DESELECT_LSB |
	       t.rxdelay << PSRAM_QMI_TIMING_RXDELAY_LSB |
	       (t.clkdiv & 0xffu) << PSRAM_QMI_TIMING_CLKDIV_LSB;
}

#endif /* PSRAM_QMI_H */
