/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam HSTX: the register bindings and the scanout's DMA control words, with no
 * kernel or SDK header, so the host tests (tools/tests/fruitjam_hstx/test_regs.c) check
 * the same values the driver uses. The scanout's channels: 3 pixels, 4 commands,
 * 5 restart, 9 the sniffer latch, 10 the seed and the frame interrupt.
 */
#ifndef FJ_HSTX_REGS_H
#define FJ_HSTX_REGS_H

#include "fruitjam_hstx.h"	/* u32 outside the kernel */

#define FJ_HSTX_CTRL_BASE	0x400c0000ul
#define FJ_HSTX_FIFO_BASE	0x50600000ul
#define FJ_HSTX_CLOCKS_BASE	0x40010000ul
#define FJ_HSTX_RESETS_BASE	0x40020000ul
#define FJ_HSTX_BUSCTRL_BASE	0x40068000ul
#define FJ_HSTX_IO_BANK0_BASE	0x40028000ul
#define FJ_HSTX_PADS_BANK0_BASE	0x40038000ul
#define FJ_HSTX_DMA_BASE	0x50000000ul
#define FJ_HSTX_GPIO_FIRST	12u
#define FJ_HSTX_GPIO_LAST	19u
#define FJ_HSTX_FUNCSEL_HSTX	0u
#define FJ_HSTX_CH_PIXEL	3u
#define FJ_HSTX_CH_CMD		4u
#define FJ_HSTX_CH_RESTART	5u
#define FJ_HSTX_CH_LATCH	9u	/* the frame's end: the sniffer's CRC into its latch (K7 lap 7) */
#define FJ_HSTX_CH_SEED		10u	/* then the seed into the sniffer, and the frame interrupt */
#define FJ_HSTX_DREQ_HSTX	52u
#define FJ_HSTX_DREQ_FORCE	63u

/* HSTX_CTRL register offsets (the values live in fruitjam_hstx.h under the unprefixed names) */
#define FJ_HSTX_REG_CSR		0x00u
#define FJ_HSTX_REG_BIT(n)	(0x04u + 4u * (n))	/* n = gpio - 12 */
#define FJ_HSTX_REG_EXPAND_SHIFT 0x24u
#define FJ_HSTX_REG_EXPAND_TMDS	0x28u
#define FJ_HSTX_BIT_CLK		(1u << 17)
#define FJ_HSTX_BIT_INV		(1u << 16)
#define FJ_HSTX_BIT_SEL_N(v)	((u32)(v) << 8)
#define FJ_HSTX_BIT_SEL_P(v)	((u32)(v))
/* HSTX_FIFO */
#define FJ_HSTX_FIFO_STAT	0x00u
#define FJ_HSTX_FIFO_DATA	0x04u
#define FJ_HSTX_FIFO_WOF	(1u << 10)
#define FJ_HSTX_FIFO_EMPTY	(1u << 9)
/* CLOCKS */
#define FJ_CLK_HSTX_CTRL	0x54u
#define FJ_CLK_HSTX_DIV		0x58u
#define FJ_CLK_HSTX_ENABLE	(1u << 11)
#define FJ_CLK_HSTX_ENABLED	(1u << 28)	/* status: the clock is running */
#define FJ_CLK_HSTX_AUX_PLL_SYS	(1u << 5)
/* RESETS, BUSCTRL */
#define FJ_RESETS_RESET		0x00u
#define FJ_RESETS_DONE		0x08u
#define FJ_RESETS_HSTX		(1u << 3)
#define FJ_BUS_PRIORITY		0x00u
#define FJ_BUS_DMA_R		(1u << 8)
#define FJ_BUS_DMA_W		(1u << 12)
/* DMA */
#define FJ_DMA_CH(n)		(FJ_HSTX_DMA_BASE + 0x40ul * (n))
#define FJ_DMA_READ_ADDR	0x00u
#define FJ_DMA_WRITE_ADDR	0x04u
#define FJ_DMA_TRANS_COUNT	0x08u
#define FJ_DMA_CTRL_TRIG	0x0cu
#define FJ_DMA_AL1_CTRL		0x10u
#define FJ_DMA_AL3_CTRL		0x30u
#define FJ_DMA_AL3_TRANS_COUNT	0x38u
#define FJ_DMA_AL3_READ_ADDR_TRIG 0x3cu
#define FJ_DMA_INTE0		0x404u
#define FJ_DMA_INTS0		0x40cu
#define FJ_DMA_SNIFF_CTRL	0x454u
#define FJ_DMA_SNIFF_DATA	0x458u
#define FJ_DMA_CHAN_ABORT	0x464u
#define FJ_DMA_CTRL_EN		(1u << 0)
#define FJ_DMA_CTRL_SIZE_32	(2u << 2)
#define FJ_DMA_CTRL_INCR_READ	(1u << 4)
#define FJ_DMA_CTRL_INCR_WRITE	(1u << 6)
#define FJ_DMA_CTRL_RING_SIZE(n) ((u32)(n) << 8)
#define FJ_DMA_CTRL_RING_WRITE	(1u << 12)
#define FJ_DMA_CTRL_CHAIN_TO(c)	((u32)(c) << 13)
#define FJ_DMA_CTRL_TREQ(s)	((u32)(s) << 17)
#define FJ_DMA_CTRL_IRQ_QUIET	(1u << 23)
#define FJ_DMA_CTRL_SNIFF_EN	(1u << 25)
#define FJ_DMA_CTRL_BUSY	(1u << 26)
#define FJ_DMA_SNIFF_EN		(1u << 0)
#define FJ_DMA_SNIFF_DMACH(c)	((u32)(c) << 1)
#define FJ_DMA_SNIFF_CRC32R	(1u << 5)
#define FJ_DMA_SNIFF_OUT_REV	(1u << 10)

/* The pixel channel's control words: lists, sniffed rows, and the last row (chains to the latch). */
#define FJ_HSTX_PX_CTRL		(FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ | \
				 FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_HSTX) | FJ_DMA_CTRL_EN)
#define FJ_HSTX_PX_CTRL_LINE	(FJ_HSTX_PX_CTRL | FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_CMD) | FJ_DMA_CTRL_IRQ_QUIET)
#define FJ_HSTX_PX_CTRL_ROW	(FJ_HSTX_PX_CTRL_LINE | FJ_DMA_CTRL_SNIFF_EN)
#define FJ_HSTX_PX_CTRL_LAST	(FJ_HSTX_PX_CTRL | FJ_DMA_CTRL_SNIFF_EN | FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_LATCH) | \
				 FJ_DMA_CTRL_IRQ_QUIET)

#endif
