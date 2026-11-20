/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A stub test image run from SRAM: picotool loads it from BOOTSEL and the ROM runs it (5.9.5, a RAM image), so the
 * flash keeps a known-good boot for whatever reset follows. Everything is in SRAM0-7 from 0x20000000, the stack in
 * SRAM9 as the flash image's.
 */
MEMORY
{
	RAM (rwx)	: ORIGIN = 0x20000000, LENGTH = 64K
	SCRATCH_Y (rw)	: ORIGIN = 0x20081000, LENGTH = 4K
}

REGION_ALIAS("CODE", RAM);
REGION_ALIAS("DATA", RAM);
ENTRY(reset)
INCLUDE stub-sections.ld
