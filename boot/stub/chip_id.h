/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_CHIP_ID_H
#define P2NUX_CHIP_ID_H

#include <stdint.h>
#include "rp2350.h"

/*
 * The chip's 64-bit public ID from the OTP's CHIPID0-3 rows (rp2350.h), the USB serial's source: two 32-bit reads of
 * the ECC alias, each two rows. All-ones, the alias's answer to a refused read, means no ID.
 */
static inline uint64_t chip_id(void)
{
	uint32_t lo = readl(OTP_DATA_BASE + 2 * OTP_DATA_CHIPID0);
	uint32_t hi = readl(OTP_DATA_BASE + 2 * OTP_DATA_CHIPID2);

	return (uint64_t)hi << 32 | lo;
}

#endif
