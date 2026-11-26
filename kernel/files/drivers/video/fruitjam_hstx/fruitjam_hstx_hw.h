/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam HSTX: the RP2350B's register bindings. The DVI connector is HSTX on GPIO12-19. The scanout owns DMA
 * channels 3 (pixels), 4 (commands), 5 (restart), 9 and 10 (the sniffer's latch and seed) and the SRAM below
 * (the SD card has DMA 0 and 12, the ESP32-C6 14 and 15).
 *
 * SRAM (Linux's RAM is the PSRAM; SRAM is placed by hand):
 *   0x20000000  the plane, up to 460,800 B (1280x720, 4 bits a pixel)
 *   0x20074800  the command lists (21 words); 0x200748f0 the restart word, then the sniffer's latch and seed
 *   0x20074900  the frame table, four words an entry (at most FJ_HSTX_TABLE_MAX)
 *   0x2007ad00  the SD card's DMA captures and control block (fruitjam_sd.c)
 *   0x2007bc00  pstore's ramoops (the device tree's reserved-memory)
 *   0x2007c000  the C6 link's DMA bounce (fruitjam_c6_hw.h)
 */
#ifndef FJ_HSTX_HW_H
#define FJ_HSTX_HW_H

#include <linux/build_bug.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/types.h>

#include "fruitjam_hstx_regs.h"

#define FJ_HSTX_PLANE_ADDR	0x20000000ul
#define FJ_HSTX_PLANE_MAX	460800u
#define FJ_HSTX_LISTS_ADDR	0x20074800ul
#define FJ_HSTX_RESTART_ADDR	0x200748f0ul
#define FJ_HSTX_LATCH_ADDR	0x200748f4ul	/* the last frame's sniffer CRC, written by the latch channel */
#define FJ_HSTX_SEED_ADDR	0x200748f8ul	/* the sniffer's seed, read by the seed channel */
#define FJ_HSTX_TABLE_ADDR	0x20074900ul
#define FJ_HSTX_TABLE_END	0x2007ad00ul	/* FJ_HSTX_TABLE_ADDR + 4 x FJ_HSTX_TABLE_MAX: the largest table */
#define FJ_SRAM_BASE		0x20000000ul
#define FJ_SRAM_SD_CAPTURE	0x2007ad00ul	/* fruitjam_sd.c's FJ_SD_CAPTURE_SRAM */

/* The regions in order, none overlapping the next */
static_assert(FJ_HSTX_PLANE_ADDR == FJ_SRAM_BASE, "the plane starts at the bottom of SRAM");
static_assert(PAGE_ALIGN(FJ_HSTX_PLANE_ADDR + FJ_HSTX_PLANE_MAX) <= FJ_HSTX_LISTS_ADDR,
	      "the plane's last page runs into the command lists");
static_assert(FJ_HSTX_LISTS_ADDR < FJ_HSTX_RESTART_ADDR, "restart is inside the lists");
static_assert(FJ_HSTX_RESTART_ADDR + 4 <= FJ_HSTX_LATCH_ADDR, "restart runs into the sniffer's latch");
static_assert(FJ_HSTX_LATCH_ADDR + 4 <= FJ_HSTX_SEED_ADDR, "the latch runs into the seed");
static_assert(FJ_HSTX_SEED_ADDR + 4 <= FJ_HSTX_TABLE_ADDR, "the seed runs into the frame table");
static_assert(FJ_HSTX_TABLE_ADDR < FJ_HSTX_TABLE_END, "the frame table is empty or inverted");
static_assert(FJ_HSTX_TABLE_END <= FJ_SRAM_SD_CAPTURE, "the frame table runs into the SD card's captures");

static inline void __iomem *fj_hstx_ctrl(void) { return (void __iomem *)FJ_HSTX_CTRL_BASE; }
static inline void __iomem *fj_hstx_fifo(void) { return (void __iomem *)FJ_HSTX_FIFO_BASE; }
static inline void __iomem *fj_hstx_dma(void) { return (void __iomem *)FJ_HSTX_DMA_BASE; }
static inline void __iomem *fj_hstx_ch(unsigned int n) { return (void __iomem *)FJ_DMA_CH(n); }

/* PADS_BANK0 drive field: 0 = 2 mA, 1 = 4 mA, 2 = 8 mA, 3 = 12 mA; bit 0 is SLEWFAST. */
static inline void fj_hstx_pad_drive(u32 pin, unsigned int drive, bool fast)
{
	void __iomem *pad = (void __iomem *)(FJ_HSTX_PADS_BANK0_BASE + 0x04u + pin * 4u);
	u32 v = readl(pad) & ~(0x30u | 0x01u);

	writel(v | ((drive & 3u) << 4) | (fast ? 1u : 0u), pad);
}

static inline void fj_hstx_pad_init(u32 pin)
{
	void __iomem *pad = (void __iomem *)(FJ_HSTX_PADS_BANK0_BASE + 0x04u + pin * 4u);

	/* Output only: ISO and OD off, input disabled, pulls off, 4 mA slow (reset drive). */
	writel(readl(pad) & ~(0x100u | 0x80u | 0x40u | 0x08u | 0x04u), pad);
	writel(FJ_HSTX_FUNCSEL_HSTX, (void __iomem *)(FJ_HSTX_IO_BANK0_BASE + 0x04u + pin * 8u));
}

#endif
