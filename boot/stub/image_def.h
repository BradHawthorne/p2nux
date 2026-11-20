/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_IMAGE_DEF_H
#define P2NUX_IMAGE_DEF_H

/*
 * The image definition the RP2350's boot ROM must find in the first 4 KiB of flash before it runs an image: one block
 * holding one IMAGE_TYPE item. RP2350 datasheet, build 80d627281ed5:
 *   - a block: 5.9.1, Table 487 (a start marker, items, a LAST item giving the items' size, a link, an end marker);
 *   - the IMAGE_TYPE item: 5.9.3.1, Tables 492 and 493;
 *   - the smallest Arm image definition: 5.9.5.1, Table 503, which these words must equal.
 * With no ENTRY_POINT item the ROM enters through the vector table at the image's start: the initial stack pointer at
 * +0, the reset handler at +4 (5.9.5.1). The datasheet does not say that the ROM sets VTOR for core 0, so the stub's
 * reset handler sets it. Hypothesis until the stub's step 2: the ROM boots the image.
 */

#define IMAGE_DEF_BLOCK_START	0xffffded3u
#define IMAGE_DEF_BLOCK_END	0xab123579u

/* An item's first byte: bit 7 set when its size takes two bytes, bits 6:0 its type */
#define IMAGE_DEF_ITEM_IMAGE_TYPE	0x42u		/* a one-byte size: 1 word */
#define IMAGE_DEF_ITEM_LAST		0xffu		/* a two-byte size: the words of every item before it */

/* The IMAGE_TYPE item's flags (Table 493): an executable, run Secure, for the Arm cores of an RP2350 */
#define IMAGE_TYPE_EXE			(1u << 0)
#define IMAGE_TYPE_EXE_SECURE		(2u << 4)
#define IMAGE_TYPE_EXE_CPU_ARM		(0u << 8)
#define IMAGE_TYPE_EXE_CHIP_RP2350	(1u << 12)
#define IMAGE_TYPE_FLAGS \
	(IMAGE_TYPE_EXE | IMAGE_TYPE_EXE_SECURE | IMAGE_TYPE_EXE_CPU_ARM | IMAGE_TYPE_EXE_CHIP_RP2350)

#define IMAGE_DEF_WORDS {								\
	IMAGE_DEF_BLOCK_START,								\
	(IMAGE_TYPE_FLAGS << 16) | (1u << 8) | IMAGE_DEF_ITEM_IMAGE_TYPE,		\
	(1u << 8) | IMAGE_DEF_ITEM_LAST,						\
	0u,		/* the next block, relative to this one: 0 is a loop of one */	\
	IMAGE_DEF_BLOCK_END,								\
}

#endif
