// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Adafruit Fruit Jam (RP2350B) */
#include <linux/io.h>
#include <linux/of.h>
#include <linux/types.h>
#include <asm/mach/arch.h>
#include "rp2350.h"
#include <linux/of_platform.h>

/* The PSRAM size the stub measured, in the page below the DTB: read before that page is reused */
#define FRUITJAM_PSRAM_BYTES_ADDR 0x11000104ul

static void fruitjam_beacon(void)
{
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
