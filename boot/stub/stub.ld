/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The owned stub's layout. It runs in place from flash, through the cached XIP window. The boot ROM finds the image
 * definition in the first 4 KiB of flash and enters through the vector table at the image's start (image_def.h).
 * Its data and bss take the bottom 16 KiB of SRAM, its stack SRAM9 (2.2.3): the kernel's contract
 * leaves the stub exactly those (docs/boot.md).
 */
MEMORY
{
	FLASH (rx)	: ORIGIN = 0x10000000, LENGTH = 1M	/* the Image's slot starts at 0x10100000 */
	RAM (rw)	: ORIGIN = 0x20000000, LENGTH = 16K
	SCRATCH_Y (rw)	: ORIGIN = 0x20081000, LENGTH = 4K
}

REGION_ALIAS("CODE", FLASH);
REGION_ALIAS("DATA", RAM);
ENTRY(reset)
INCLUDE stub-sections.ld
