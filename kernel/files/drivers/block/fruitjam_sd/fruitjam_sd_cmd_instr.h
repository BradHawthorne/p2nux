/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The card's commands on PIO: PIO1 SM2 at words 4-11 side-sets CLK and owns CMD. The CPU loads X
 * (the command's bits less one) and Y (the response's bits after its start, less one) and takes the line with
 * instructions written to SMx_INSTR, then the program shifts the command out MSB first - the line changing as the
 * clock falls, the card sampling at the rise - releases the line, clocks until it sees the start bit, clocks the rest
 * of the response in (autopush at 32) and pushes the tail, and wraps to its first OUT, which stalls with the clock low.
 *
 * Every sample - the start bit's test and each bit after it - is taken `sample` cycles after a rise, so whichever edge
 * the card drives on (the fall at default speed, the rise in high-speed mode, 14 ns at most) the machine reads the bit
 * the bit-banged path reads after its rise, edge for edge: no rise follows the end bit that the bit-bang would not
 * make, and a read's data is never clocked away. The shipped build is 7 and 7 to send, 11 of 12 high and 4 low to
 * receive, at divider 1 (16 cycles a bit, 20.25 MHz): a sample 11 cycles after the rise reads the line as it stood 9
 * cycles (28 ns) after it, through the pads' two-cycle synchroniser - after a high-speed card's change at the rise (14
 * ns, and the board's), before a default-speed card's at the fall. The first board trial sampled 8 cycles after the
 * rise, 18.5 ns: one capture in about 6,000 came back wrong, and the high-speed receiver's
 * measured eye puts the card's change at about 15 ns. pio_model.py holds every build to the assembler and executes
 * it against a card in both modes, up to 9 cycles late; the trial's 8 fails there from 6.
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
