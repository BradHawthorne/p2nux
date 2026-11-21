/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The transmitter's PIO words, assembled from fruitjam_sd_tx.pio (tools/tests/fruitjam_sd/): the count arrives as
 * the first FIFO word, through `out x, 32` and autopull.
 */
#ifndef FRUITJAM_SD_TX_INSTR_H
#define FRUITJAM_SD_TX_INSTR_H
#include <linux/types.h>

#define FRUITJAM_SD_TX_WRAP_TARGET 0
#define FRUITJAM_SD_TX_WRAP 6
#define FRUITJAM_SD_TX_INSTR_COUNT 7
#define FRUITJAM_SD_TX_OFFSET_PARK 6u
#define FRUITJAM_SD_TX_FRAME_NIBBLES 1042u
#define FRUITJAM_SD_TX_FRAME_WORDS 131u

static const u16 fruitjam_sd_tx_instr[FRUITJAM_SD_TX_INSTR_COUNT] = {
	0xe08f, /* set pindirs, 15 side 0 */
	0x6020, /* out x, 32 side 0 — count from FIFO (autopull) */
	0x6004, /* out pins, 4 side 0 */
	0xa042, /* nop side 0 */
	0x1142, /* jmp x--, 2 side 1 [1] — JMP relocates with program offset */
	0xe180, /* set pindirs, 0 side 0 [1] */
	0x0006  /* jmp park (6) side 0 — JMP relocates */
};

/*
 * The transmitter built for a bit of `low` + `high` PIO cycles: a nibble goes out as the clock falls and
 * holds through the high phase, so the card, sampling at its rising edge, sees `low` cycles of setup and `high` of
 * hold. The words above are the build of 2 and 2 at divider 3.25 (13 SYS cycles a bit); a card in high-speed mode
 * takes builds at divider 1 - 4 and 3 at 7 cycles a bit, 12.3 ns of setup against its 6 and 9.3 ns of hold against
 * its 2. pio_model.py holds every build to the assembler and executes it against such a card.
 */
static inline unsigned int fruitjam_sd_tx_build(u16 *out, unsigned int low, unsigned int high)
{
	if (low < 2 || low > 17 || high < 1 || high > 16)
		return 0;
	out[0] = 0xe08f;				/* set pindirs, 15 side 0 */
	out[1] = 0x6020;				/* out x, 32 side 0: the count, from the FIFO */
	out[2] = (u16)(0x6004 | (low - 2) << 8);	/* out pins, 4 side 0 [low - 2] */
	out[3] = 0xa042;				/* nop side 0 */
	out[4] = (u16)(0x1042 | (high - 1) << 8);	/* jmp x--, 2 side 1 [high - 1] */
	out[5] = 0xe180;				/* set pindirs, 0 side 0 [1] */
	out[6] = 0x0006;				/* jmp park side 0 */
	return FRUITJAM_SD_TX_INSTR_COUNT;
}
#endif
