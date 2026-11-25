// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * fruitjam_hstx_regs.h's values as literals, each checked against the datasheet when it was
 * written: a change to one is a change to the scanout, and must change here too.
 */
#include <stdio.h>
#include "fruitjam_hstx_regs.h"

static unsigned failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	CHECK(FJ_HSTX_PX_CTRL == 0x00680019u, "px ctrl %08x", (unsigned)FJ_HSTX_PX_CTRL);
	CHECK(FJ_HSTX_PX_CTRL_LINE == 0x00e88019u, "line %08x", (unsigned)FJ_HSTX_PX_CTRL_LINE);
	CHECK(FJ_HSTX_PX_CTRL_ROW == 0x02e88019u, "row %08x", (unsigned)FJ_HSTX_PX_CTRL_ROW);
	CHECK(FJ_HSTX_PX_CTRL_LAST == 0x02e92019u, "last %08x", (unsigned)FJ_HSTX_PX_CTRL_LAST);
	CHECK(FJ_HSTX_CTRL_BASE == 0x400c0000ul && FJ_HSTX_FIFO_BASE == 0x50600000ul && FJ_HSTX_DMA_BASE == 0x50000000ul,
	      "bases");
	CHECK(FJ_HSTX_CLOCKS_BASE == 0x40010000ul && FJ_HSTX_RESETS_BASE == 0x40020000ul &&
	      FJ_HSTX_BUSCTRL_BASE == 0x40068000ul && FJ_HSTX_IO_BANK0_BASE == 0x40028000ul &&
	      FJ_HSTX_PADS_BANK0_BASE == 0x40038000ul, "more bases");
	CHECK(FJ_HSTX_CH_PIXEL == 3 && FJ_HSTX_CH_CMD == 4 && FJ_HSTX_CH_RESTART == 5 && FJ_HSTX_CH_LATCH == 9 &&
	      FJ_HSTX_CH_SEED == 10, "channels");
	CHECK(FJ_HSTX_DREQ_HSTX == 52 && FJ_HSTX_DREQ_FORCE == 63, "dreqs");
	CHECK(FJ_HSTX_REG_EXPAND_SHIFT == 0x24 && FJ_HSTX_REG_EXPAND_TMDS == 0x28 && FJ_HSTX_REG_BIT(7) == 0x20, "hstx regs");
	CHECK(FJ_DMA_CH(4) + FJ_DMA_AL3_CTRL == 0x50000130ul && FJ_DMA_AL3_READ_ADDR_TRIG == 0x3c && FJ_DMA_SNIFF_DATA == 0x458,
	      "dma regs");
	CHECK(FJ_HSTX_FIFO_DATA == 4 && FJ_HSTX_FIFO_WOF == (1u << 10) && FJ_HSTX_FIFO_EMPTY == (1u << 9), "fifo");
	CHECK(FJ_CLK_HSTX_CTRL == 0x54 && FJ_BUS_DMA_R == (1u << 8) && FJ_BUS_DMA_W == (1u << 12), "clocks, busctrl");
	printf("regs: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
