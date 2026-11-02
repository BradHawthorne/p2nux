// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Bradley Hawthorne
/*
 * Adafruit Fruit Jam (RP2350B) - p2nux DT machine.
 * Life signs at init_early: the GPIO29 LED, the PSRAM beacon and a line on UART0; the NeoPixels
 * turn magenta on a panic.
 * The chip's facts it uses (restart, watchdog, ACCESSCTRL, the divide-by-zero trap) are rp2350.c.
 */
#include <linux/io.h>
#include <linux/of.h>
#include <linux/types.h>
#include <asm/mach/arch.h>
#include "rp2350.h"
#include <linux/of_platform.h>

/*
 * The size the stub proved by address aliasing (boot/stub/boot_map.h). It sits in the page below
 * the DTB, which is ordinary Linux RAM, so it must be read before the allocator reuses it - the
 * first attempt read it from a driver at runtime and got zero.
 */
#define FRUITJAM_PSRAM_BYTES_ADDR 0x11000104ul

static void fruitjam_beacon(void)
{
	/* Read the stub's measurement before the beacon write, and before anything allocates here. */
	rp2350_psram_bytes = readl((void __iomem *)FRUITJAM_PSRAM_BYTES_ADDR);
}

static void __init fruitjam_init_early(void)
{
	static bool done;

	if (done)
		return;
	done = true;

	rp2350_div_trap();
	rp2350_cycle_delay();
	fruitjam_beacon();
}

/* The embedded Fruit Jam DT owns NVIC, SysTick and the native USB controller. */
static void __init fruitjam_init_machine(void)
{
	rp2350_access_control();
	of_platform_default_populate(NULL, NULL, NULL);
}

static const char *const fruitjam_compat[] __initconst = {
	"adafruit,fruit-jam",
	NULL
};

DT_MACHINE_START(FRUITJAM, "Adafruit Fruit Jam (p2nux)")
	.dt_compat = fruitjam_compat,
	.init_early = fruitjam_init_early,
	.init_machine = fruitjam_init_machine,
	.restart = rp2350_restart,
MACHINE_END
