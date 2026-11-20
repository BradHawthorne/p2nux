/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_FLASH_XIP_H
#define P2NUX_FLASH_XIP_H

#include <stdbool.h>
#include <stdint.h>

/* The flash window's reads in continuous-read mode, checked against the words at probe_addr (an XIP address);
 * false when they differed and the bootrom's format was restored (K7 lap 13). */
bool flash_xip_continuous(uint32_t probe_addr);

#endif
