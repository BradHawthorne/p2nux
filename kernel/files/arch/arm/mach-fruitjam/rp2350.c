// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* RP2350: restart, watchdog, ACCESSCTRL and the divide-by-zero trap */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/export.h>
#include <linux/io.h>
#include <linux/types.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/panic_notifier.h>
#include <linux/printk.h>
#include <linux/reboot.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <asm/barrier.h>
#include <asm/delay.h>
#include <asm/v7m.h>
#include "rp2350.h"

/* CCR.DIV_0_TRP: SDIV and UDIV by zero are a UsageFault */
#define RP2350_CCR_DIV_0_TRP	(1u << 4)

void __init rp2350_div_trap(void)
{
	void __iomem *scb = BASEADDR_V7M_SCB;

	writel(readl(scb + V7M_SCB_CCR) | RP2350_CCR_DIV_0_TRP, scb + V7M_SCB_CCR);
	isb();	/* a later divide must see the bit */
}

#define WATCHDOG_BASE         0x400d8000ul
#define WATCHDOG_CTRL_ENABLE  (1u << 30)
#define WATCHDOG_CTRL_PAUSE   0x07000000u
#define WATCHDOG_CTRL_TRIGGER (1u << 31)
#define WATCHDOG_LOAD         0x04
#define WATCHDOG_SCRATCH4     0x1c
#define PSM_WDSEL             0x40018008ul
#define PSM_WDSEL_ALL_BUT_OSC 0x01fffff3u /* every PSM block except ROSC/XOSC */

/* TIMER0's raw count: 1 MHz since reset */
#define RP2350_TIMER0_RAWL	((void __iomem *)0x400b0028ul)

u32 rp2350_timer_us(void)
{
	return readl_relaxed(RP2350_TIMER0_RAWL);
}

#define RP2350_DEMCR		((void __iomem *)0xe000edfcul)
#define RP2350_DEMCR_TRCENA	BIT(24)
#define RP2350_DWT_CTRL		((void __iomem *)0xe0001000ul)
#define RP2350_DWT_CYCCNTENA	BIT(0)
#define RP2350_DWT_NOCYCCNT	BIT(25)
#define RP2350_DWT_CYCCNT	((void __iomem *)0xe0001004ul)

static unsigned long rp2350_read_cycles(void)
{
	return readl_relaxed(RP2350_DWT_CYCCNT);
}

static struct delay_timer rp2350_cycle_timer = {
	.read_current_timer = rp2350_read_cycles,
};

/* udelay() counts DWT cycles at the DT's /sysclk rate; without either, the loop calibrates */
void __init rp2350_cycle_delay(void)
{
	struct device_node *np = of_find_node_by_path("/sysclk");
	u32 hz = 0, before;

	if (np) {
		of_property_read_u32(np, "clock-frequency", &hz);
		of_node_put(np);
	}
	if (!hz || readl_relaxed(RP2350_DWT_CTRL) & RP2350_DWT_NOCYCCNT)
		return;
	writel_relaxed(readl_relaxed(RP2350_DEMCR) | RP2350_DEMCR_TRCENA, RP2350_DEMCR);
	writel_relaxed(readl_relaxed(RP2350_DWT_CTRL) | RP2350_DWT_CYCCNTENA, RP2350_DWT_CTRL);
	before = readl_relaxed(RP2350_DWT_CYCCNT);
	if (readl_relaxed(RP2350_DWT_CYCCNT) == before)
		return;
	rp2350_cycle_timer.freq = hz;
	register_current_timer_delay(&rp2350_cycle_timer);
}

/* The QMI PSRAM's size, from the boot loader (fruitjam.c) */
u32 rp2350_psram_bytes;
EXPORT_SYMBOL_GPL(rp2350_psram_bytes);

#define TICKS_BASE            0x40108000ul
#define TICKS_TIMER0_CYCLES   0x1c
#define TICKS_WATCHDOG_CTRL   0x30
#define TICKS_WATCHDOG_CYCLES 0x34
#define TICKS_ENABLE          1u

/* Development builds: "bootsel" reboots to BOOTSEL through the ROM, "hang" tests the watchdog */
static __attribute__((__noipa__)) void rp2350_restart_dev(const char *cmd)
{
#ifdef CONFIG_FRUITJAM_DEV
	void __iomem *ticks = (void __iomem *)TICKS_BASE;
	void *(*lookup)(u32 code, u32 mask);
	int (*rom_reboot)(u32 flags, u32 delay_ms, u32 p0, u32 p1);

	if (cmd && !strcmp(cmd, "hang"))
		for (;;)
			;
	if (!cmd || strcmp(cmd, "bootsel"))
		return;
	/* The ROM's reboot delay counts watchdog ticks; the stub's SDK runtime starts them. */
	if (!(readl(ticks + TICKS_WATCHDOG_CTRL) & TICKS_ENABLE)) {
		writel(readl(ticks + TICKS_TIMER0_CYCLES), ticks + TICKS_WATCHDOG_CYCLES);
		writel(TICKS_ENABLE, ticks + TICKS_WATCHDOG_CTRL);
	}
	lookup = (void *)(uintptr_t)readw((void __iomem *)0x16);	/* BOOTROM_TABLE_LOOKUP_OFFSET */
	rom_reboot = lookup('R' | 'B' << 8, 0x0004);			/* ROM_FUNC_REBOOT, RT_FLAG_FUNC_ARM_SEC */
	if (rom_reboot)
		rom_reboot(0x0102, 10, 0, 0xffffffffu);	/* TYPE_BOOTSEL | NO_RETURN_ON_SUCCESS */
#endif
}

/* As pico-sdk watchdog_reboot(0, 0, 0): scratch4 cleared, so no one claims the reset */
void rp2350_restart(enum reboot_mode mode, const char *cmd)
{
	void __iomem *wd = (void __iomem *)WATCHDOG_BASE;
	void __iomem *wdsel = (void __iomem *)PSM_WDSEL;
	u32 ctrl;

	rp2350_restart_dev(cmd);
	writel(0, wd + WATCHDOG_SCRATCH4);
	ctrl = readl(wd) & ~WATCHDOG_CTRL_ENABLE;
	writel(ctrl, wd);
	writel(readl(wdsel) | PSM_WDSEL_ALL_BUT_OSC, wdsel);
	writel((ctrl & ~WATCHDOG_CTRL_PAUSE) | WATCHDOG_CTRL_TRIGGER, wd);
}

/* Reset after 8 s without timers; scratch4 as pico-sdk watchdog_enable(8000, false) leaves it */
#define WATCHDOG_NON_REBOOT_MAGIC 0x6ab73121u
#define RP2350_WATCHDOG_US        8000000u	/* one watchdog tick per microsecond */

#define RP2350_PANIC_GRACE        (22 * HZ)	/* a panic stays on the glass ~30 s, then the reset */

static struct timer_list rp2350_watchdog;
static unsigned long rp2350_panicked;	/* jiffies at the panic, or 0 */

/* A panic keeps timers running: stop petting the watchdog a grace period after it */
static void rp2350_watchdog_pet(struct timer_list *t)
{
	if (rp2350_panicked && time_after(jiffies, rp2350_panicked + RP2350_PANIC_GRACE))
		return;
	writel(RP2350_WATCHDOG_US, (void __iomem *)(WATCHDOG_BASE + WATCHDOG_LOAD));
	mod_timer(t, jiffies + HZ);
}

static int rp2350_watchdog_panic(struct notifier_block *nb, unsigned long event, void *buf)
{
	rp2350_panicked = jiffies | 1ul;
	return NOTIFY_DONE;
}

static struct notifier_block rp2350_watchdog_panic_nb = {
	.notifier_call = rp2350_watchdog_panic,
};

static int __init rp2350_watchdog_init(void)
{
	void __iomem *wd = (void __iomem *)WATCHDOG_BASE;
	void __iomem *wdsel = (void __iomem *)PSM_WDSEL;

	writel(readl(wd) & ~WATCHDOG_CTRL_ENABLE, wd);
	writel(WATCHDOG_NON_REBOOT_MAGIC, wd + WATCHDOG_SCRATCH4);
	writel(readl(wdsel) | PSM_WDSEL_ALL_BUT_OSC, wdsel);
	writel(RP2350_WATCHDOG_US, wd + WATCHDOG_LOAD);
	writel((readl(wd) & ~WATCHDOG_CTRL_PAUSE) | WATCHDOG_CTRL_ENABLE, wd);
	timer_setup(&rp2350_watchdog, rp2350_watchdog_pet, 0);
	mod_timer(&rp2350_watchdog, jiffies + HZ);
	atomic_notifier_chain_register(&panic_notifier_list, &rp2350_watchdog_panic_nb);
	pr_info("watchdog: 8 s, petted each second; a panic shows %u s before the reset\n",
		RP2350_PANIC_GRACE / HZ + RP2350_WATCHDOG_US / 1000000u);
	return 0;
}
late_initcall(rp2350_watchdog_init);

/* Peripherals closed to unprivileged code; memory, DMA and debugger keep access (datasheet 10.6) */
#define ACCESSCTRL_BASE          0x40060000ul
#define ACCESSCTRL_PASSWORD      0xacce0000u
#define ACCESSCTRL_NSU           (1u << 0)
#define ACCESSCTRL_SU            (1u << 2)
#define ACCESSCTRL_FIRST_PERIPH  0x44u	/* DMA */
#define ACCESSCTRL_LAST_PERIPH   0xe8u	/* XIP_AUX */

/* LOCK holds until the next reset; FORCE_CORE_NS makes core 1 Non-secure */
#define ACCESSCTRL_LOCK          0x00u
#define ACCESSCTRL_FORCE_CORE_NS 0x04u
#define ACCESSCTRL_LOCK_CORE0    (1u << 0)
#define ACCESSCTRL_LOCK_CORE1    (1u << 1)
#define ACCESSCTRL_LOCK_DEBUG    (1u << 3)
#define ACCESSCTRL_NS_CORE1      (1u << 1)

static const volatile u32 rp2350_access_lock = ACCESSCTRL_LOCK_CORE0 | ACCESSCTRL_LOCK_CORE1 |
	(IS_ENABLED(CONFIG_FRUITJAM_DEV) ? 0u : ACCESSCTRL_LOCK_DEBUG);

/* LOCK as this boot found it, for the boot report */
u32 rp2350_access_lock_at_boot __ro_after_init;

void __init rp2350_access_control(void)
{
	void __iomem *ac = (void __iomem *)ACCESSCTRL_BASE;
	unsigned int off, closed = 0;
	u32 found = readl(ac + ACCESSCTRL_LOCK);

	rp2350_access_lock_at_boot = found;

	for (off = ACCESSCTRL_FIRST_PERIPH; off <= ACCESSCTRL_LAST_PERIPH; off += 4) {
		u32 v = readl(ac + off) & 0xffu;

		if (v & (ACCESSCTRL_SU | ACCESSCTRL_NSU)) {
			writel(ACCESSCTRL_PASSWORD | (v & ~(ACCESSCTRL_SU | ACCESSCTRL_NSU)), ac + off);
			closed++;
		}
	}
	writel(ACCESSCTRL_PASSWORD | ACCESSCTRL_NS_CORE1, ac + ACCESSCTRL_FORCE_CORE_NS);
	writel(ACCESSCTRL_PASSWORD | rp2350_access_lock, ac + ACCESSCTRL_LOCK);
	if (found & (ACCESSCTRL_LOCK_CORE0 | ACCESSCTRL_LOCK_CORE1))
		pr_warn("access control: locked at boot (lock 0x%x): the last reset did not reset ACCESSCTRL\n", found);
	pr_info("access control: %u peripheral blocks closed to unprivileged code; core 1 Non-secure; lock 0x%x at boot, 0x%x now\n",
		closed, found, readl(ac + ACCESSCTRL_LOCK));
}
