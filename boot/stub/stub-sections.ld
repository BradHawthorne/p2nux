/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The stub's sections, for stub.ld (in place in flash) and stub-ram.ld (a test image loaded into SRAM): CODE holds the
 * vector table, the image definition the ROM looks for in the region's first 4 KiB, the code and the constants; DATA
 * the data and the bss; SCRATCH_Y the stack.
 */
SECTIONS
{
	.text : {
		KEEP(*(.vectors))
		KEEP(*(.image_def))
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > CODE

	.data : {
		__data_start = .;
		*(.data .data.*)
		. = ALIGN(4);
		__data_end = .;
	} > DATA AT > CODE
	__data_load = LOADADDR(.data);

	.bss (NOLOAD) : {
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > DATA

	.stack (NOLOAD) : {
		__stack_limit = .;
		. += LENGTH(SCRATCH_Y);
		__stack_top = .;
	} > SCRATCH_Y

	/DISCARD/ : {
		*(.ARM.exidx*)
		*(.ARM.attributes)
		*(.comment)
		*(.note*)
	}
}
