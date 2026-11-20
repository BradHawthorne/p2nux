/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_ROM_H
#define P2NUX_ROM_H

#include <stdint.h>

/*
 * The boot ROM's functions the stub calls (5.4), found through its lookup function. rom_reboot() restarts through the
 * watchdog (5.4.8.24): type ROM_REBOOT_TYPE_NORMAL or ROM_REBOOT_TYPE_BOOTSEL, p0 that type's argument (for BOOTSEL,
 * the interfaces to disable). It returns only if the ROM refuses, with the ROM's error.
 */
void *rom_func(uint32_t code);
int rom_reboot(uint32_t type, uint32_t p0);
uint8_t rom_version(void);	/* 2 for A2 silicon, 3 for A3, 4 for A4 (5.4.1) */

#endif
