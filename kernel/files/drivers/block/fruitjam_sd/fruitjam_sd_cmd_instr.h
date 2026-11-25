/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The card's commands on PIO1 SM2 (words 4-11), side-setting CLK: X = command bits - 1, Y = response
 * bits - 1; the command goes out MSB first, changing as the clock falls. Every sample is taken `sample`
 * cycles after a rise; 11 at divider 1 (16 cycles a bit) samples 28 ns after it, after a high-speed card's
 * change at the rise and before a default-speed card's at the fall. pio_model.py checks each build.
 */
#ifndef FRUITJAM_SD_CMD_INSTR_H
#define FRUITJAM_SD_CMD_INSTR_H
#include <linux/types.h>

#define FRUITJAM_SD_CMD_SM		2
#define FRUITJAM_SD_CMD_OFFSET		4u
#define FRUITJAM_SD_CMD_INSTR_COUNT	8u
#define FRUITJAM_SD_CMD_WRAP		7u	/* relative to the offset; the wrap target is the offset */

/* the shipped timing, in PIO cycles at divider 1 */
#define FRUITJAM_SD_CMD_TX_LOW		7u
#define FRUITJAM_SD_CMD_TX_HIGH		7u
#define FRUITJAM_SD_CMD_SAMPLE		11u
#define FRUITJAM_SD_CMD_HIGH		12u
#define FRUITJAM_SD_CMD_LOW		4u

static inline unsigned int fruitjam_sd_cmd_build(u16 *out, unsigned int offset, unsigned int tx_low,
						 unsigned int tx_high, unsigned int sample, unsigned int high,
						 unsigned int low)
{
	if (offset > 32u - FRUITJAM_SD_CMD_INSTR_COUNT || tx_low < 1 || tx_low > 16 || tx_high < 1 || tx_high > 16 ||
	    sample < 2 || sample >= high || high > 16 || low < 1 || low > 16)
		return 0;
	out[0] = (u16)(0x6001 | (tx_low - 1) << 8);				/* tx: out pins, 1 side 0 */
	out[1] = (u16)(0x1040 | (tx_high - 1) << 8 | offset);			/* jmp x--, tx side 1 */
	out[2] = (u16)(0xf080 | (sample - 1) << 8);				/* wait: set pindirs, 0 side 1 */
	out[3] = (u16)(0x00c0 | (low - 1) << 8 | (offset + 2));			/* jmp pin, wait side 0 */
	out[4] = (u16)(0xb042 | (sample - 1) << 8);				/* rise: nop side 1 */
	out[5] = (u16)(0x5001 | (high - sample - 1) << 8);			/* in pins, 1 side 1 */
	out[6] = (u16)(0x0080 | (low - 1) << 8 | (offset + 4));			/* jmp y--, rise side 0 */
	out[7] = 0x8020;							/* push side 0 */
	return FRUITJAM_SD_CMD_INSTR_COUNT;
}
#endif
