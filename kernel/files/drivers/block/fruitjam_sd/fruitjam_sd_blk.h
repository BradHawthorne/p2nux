/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The card's block device, /dev/fjsd with its partitions (fruitjam_sd_blk.c): registered by the bring-up
 * (fruitjam_sd_card.c) once the card has identified.
 */
#ifndef FRUITJAM_SD_BLK_H
#define FRUITJAM_SD_BLK_H

#include <linux/types.h>

/* Register the whole card as a disk and scan its partition table; once only, later calls return 0. */
int fruitjam_sd_blk_register(u64 card_sectors);
void fruitjam_sd_blk_unregister(void);

#endif
