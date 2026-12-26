/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The kernel text that runs from SRAM (CONFIG_ARM_V7M_SRAM_TEXT): its span, and the input sections placed there.
 * arch/arm/kernel/vmlinux-xip.lds.S makes the .sram.text output section from these, with its load image in the
 * flash after the head, and arch/arm/mm/proc-v7m.S copies it into SRAM at boot.
 *
 * SRAM (Linux's RAM is the PSRAM; SRAM is placed by hand): 0x20000000 the display's plane, up to 460,800 B, whose
 * last page ends at 0x20071000; 0x20071000-0x20074800 this span; 0x20074800 the display's command lists
 * (drivers/video/fruitjam_hstx/fruitjam_hstx_hw.h has the map from there on).
 *
 * Placed: udelay's timer loop, its wrappers, its reads of the cycle counter and the counter's reader. Run from
 * flash, their cost depends on which XIP cache sets the layout gives them, and 7.3.9's put udelay(1000) at
 * 1,009-1,011 us, over the board gate's 1 % bound (1,010 us); from SRAM it reads 1,002-1,004 us on the same board.
 */
#ifndef _ASM_FRUITJAM_SRAM_TEXT_H
#define _ASM_FRUITJAM_SRAM_TEXT_H

#define FRUITJAM_SRAM_TEXT_BASE	0x20071000
#define FRUITJAM_SRAM_TEXT_END	0x20074800

#define FRUITJAM_SRAM_TEXT \
		*(.text.__timer_udelay)		/* 12 B */ \
		*(.text.__timer_const_udelay)	/* 24 B */ \
		*(.text.__timer_delay)		/* 80 B */ \
		*(.text.delay_read_timer)	/* 24 B */ \
		*(.text.rp2350_read_cycles)	/* 12 B */

#endif
