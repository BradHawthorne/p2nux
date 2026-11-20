/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The flash window's reads without their command, as the bare-metal spot check measured them.
 *
 * The bootrom leaves QMI window 0 reading the W25Q128JV with EBh quad I/O, the command sent serially on every miss:
 * 8 SCK of 36 (the address 6, the mode byte 2, 16 dummy bits 4, the 8-byte line 16), 128 clk_sys cycles a miss at
 * SCK 108 MHz. EBh's mode byte A0h puts the part in continuous read, where the next read's command is not sent
 * (RP2350 datasheet 12.14, "continuous read mode"; the bootrom leaves such setup to the image, 5.2) - 28 SCK, about
 * 24 cycles off every miss of kernel text, user text and the romfs, which all run in place from this flash.
 *
 * The switch runs from SRAM with interrupts off (an interrupt fetching flash mid-switch would read with the wrong
 * format): one uncached read with the prefix and mode A0h enters continuous read, then the prefix is dropped. That
 * read must be a transaction of its own: the QMI keeps a burst open for its cooldown and continues it for the next
 * address, so after the probe's reads it waits out the cooldown and reads 4 KiB away (the board's first try sent
 * the mode byte inside the probe's burst - never at all - and the check put the bootrom's format back). A
 * reset cannot strand the part there: the bootrom always issues the XIP exit sequence before it reads flash (5.2,
 * "Try Flash Boot"), and before BOOTSEL. The words at `probe` are read before and after: if they differ, the mode is
 * left (a read with mode 00h ends continuous read after it) and the bootrom's format restored.
 */
#include "flash_xip.h"

#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "pico/platform.h"

#define FLASH_CONTINUOUS_MODE	0xa0u	/* W25Q: M5-4 = 10b */
#define PROBE_WORDS		8u
#define APART_WORDS		1024u	/* 4 KiB from the probe: never the next address of an open burst */

/* Longer than the QMI's cooldown (COOLDOWN 1: 64 clk_sys cycles), so the open burst ends and CS falls. */
static void __no_inline_not_in_flash_func(burst_end)(void)
{
	for (volatile unsigned int i = 0; i < 64u; i++)
		;
}

bool __no_inline_not_in_flash_func(flash_xip_continuous)(uint32_t probe_addr)
{
	volatile const uint32_t *probe = (volatile const uint32_t *)(uintptr_t)(XIP_NOCACHE_NOALLOC_BASE +
									      (probe_addr - XIP_BASE));
	uint32_t before[PROBE_WORDS], rfmt, rcmd, save;
	bool same = true;
	unsigned int i;

	save = save_and_disable_interrupts();
	rfmt = qmi_hw->m[0].rfmt;
	rcmd = qmi_hw->m[0].rcmd;
	for (i = 0; i < PROBE_WORDS; i++)
		before[i] = probe[i];
	qmi_hw->m[0].rcmd = (rcmd & ~QMI_M0_RCMD_SUFFIX_BITS) | (FLASH_CONTINUOUS_MODE << QMI_M0_RCMD_SUFFIX_LSB);
	burst_end();
	(void)probe[APART_WORDS];			/* EBh with A0h, a transaction of its own: continuous read */
	burst_end();
	qmi_hw->m[0].rfmt = rfmt & ~QMI_M0_RFMT_PREFIX_LEN_BITS;	/* and the command is not sent again */
	for (i = 0; i < PROBE_WORDS; i++)
		same = same && probe[i] == before[i];
	if (!same) {
		qmi_hw->m[0].rcmd = rcmd & ~QMI_M0_RCMD_SUFFIX_BITS;	/* mode 00h: this read ends continuous read */
		burst_end();
		(void)probe[APART_WORDS];
		burst_end();
		qmi_hw->m[0].rfmt = rfmt;
		qmi_hw->m[0].rcmd = rcmd;
	}
	restore_interrupts(save);
	return same;
}
