// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
#include "rom.h"
#include "rp2350.h"

/*
 * rom_table_lookup_val(code, mask) for Arm (5.4.1, Table 464): mask says which entry of a function the caller wants.
 * The datasheet names the Secure Arm entry RT_FLAG_FUNC_ARM_SEC without giving its value; 0x0004 is the value the
 * pinned pico-sdk's boot/bootrom_constants.h gives, a fact of the ROM's interface, checked on the board at step 2 (the
 * lookup answers, and the reboot happens).
 */
#define RT_FLAG_FUNC_ARM_SEC	0x0004u

typedef void *(*rom_lookup_fn)(uint32_t code, uint32_t mask);
typedef int (*rom_reboot_fn)(uint32_t flags, uint32_t delay_ms, uint32_t p0, uint32_t p1);

#define ROM_VERSION	0x13	/* Table 464 */

/* The ROM's fixed low addresses, hidden from the compiler, so that no bounds warning reads them as NULL plus some */
static uintptr_t rom_at(uintptr_t at)
{
	__asm__("" : "+r"(at));
	return at;
}

void *rom_func(uint32_t code)
{
	rom_lookup_fn lookup = (rom_lookup_fn)(uintptr_t)*(const volatile uint16_t *)rom_at(ROM_TABLE_LOOKUP_VAL);

	return lookup(code, RT_FLAG_FUNC_ARM_SEC);
}

uint8_t rom_version(void)
{
	return *(const volatile uint8_t *)rom_at(ROM_VERSION);
}

/*
 * The ROM's reboot counts its delay down on the watchdog (5.4.8.24), which counts the watchdog's tick (8.5): with the
 * tick stopped, as a watchdog reset leaves it, the reboot never comes and NO_RETURN_ON_SUCCESS waits for ever. The
 * tick is started here if it is not running, at 12 cycles of whatever clk_ref is.
 */
int rom_reboot(uint32_t type, uint32_t p0)
{
	rom_reboot_fn reboot = (rom_reboot_fn)rom_func(ROM_FUNC_REBOOT);

	if (!(readl(TICKS_BASE + TICKS_WATCHDOG_CTRL) & TICKS_WATCHDOG_CTRL_RUNNING)) {
		writel(12, TICKS_BASE + TICKS_WATCHDOG_CYCLES);
		writel(TICKS_WATCHDOG_CTRL_ENABLE, TICKS_BASE + TICKS_WATCHDOG_CTRL);
	}
	if (!reboot)
		return -17;	/* BOOTROM_ERROR_NOT_FOUND (Table 466) */
	return reboot(type | ROM_REBOOT_NO_RETURN_ON_SUCCESS, 10, p0, 0);
}
