// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Bradley Hawthorne
/*
 * RP2350 TIMER0: alarm 0, one CPU, inherited 1 MHz reference tick. TIMER0's 64-bit count is the kernel's one
 * time base: the clocksource timekeeping reads, where SysTick's 24-bit count of the same reference kept time
 * beside it until 2026-09-30 (the machine no longer builds its driver), and the scheduler's clock: without one, sched_clock() is jiffies, and at HZ=100 every task is charged in
 * whole 10 ms steps - the one current when a tick lands takes the whole step. The USB manager's 10 ms
 * service came to straddle the tick, was charged nearly every step while it ran about 15%, and the
 * fair server, seeing normal tasks starved, took 50 ms of each second ahead of it.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/bitops.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/cpumask.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/sched_clock.h>

#define RP2350_TIMER_ALARM0	0x10
#define RP2350_TIMER_ARMED	0x20
#define RP2350_TIMER_RAWH		0x24
#define RP2350_TIMER_RAWL		0x28
#define RP2350_TIMER_PAUSE		0x30
#define RP2350_TIMER_LOCKED	0x34
#define RP2350_TIMER_SOURCE	0x38
#define RP2350_TIMER_INTR		0x3c
#define RP2350_TIMER_INTE		0x40
#define RP2350_TIMER_INTF		0x44
#define RP2350_TIMER_INTS		0x48
#define RP2350_TIMER_SET		0x2000
#define RP2350_TIMER_CLR		0x3000
#define RP2350_TIMER_ALARM_BIT	BIT(0)
#define RP2350_TIMER_HZ	1000000
#define RP2350_TIMER_MIN_DELTA	10
#define RP2350_TIMER_MAX_DELTA	0x7fffffffUL

static void __iomem *rp2350_timer_base;

static int rp2350_timer_shutdown(struct clock_event_device *evt)
{
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTE + RP2350_TIMER_CLR);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_ARMED);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTR);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTF + RP2350_TIMER_CLR);
	return 0;
}

static int rp2350_timer_oneshot(struct clock_event_device *evt)
{
	rp2350_timer_shutdown(evt);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTE + RP2350_TIMER_SET);
	return 0;
}

static int rp2350_timer_next_event(unsigned long delta, struct clock_event_device *evt)
{
	u32 target, now;

	/* Clockevents calls this with local IRQs disabled; the kernel is UP. */
	if (!delta || delta > RP2350_TIMER_MAX_DELTA)
		return -ETIME;
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_ARMED);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTR);
	target = readl(rp2350_timer_base + RP2350_TIMER_RAWL) + (u32)delta;
	writel(target, rp2350_timer_base + RP2350_TIMER_ALARM0);
	now = readl(rp2350_timer_base + RP2350_TIMER_RAWL);
	if ((s32)(target - now) > 0)
		return 0;

	/* A fired alarm is deliverable; an already-past, still-armed one is not. */
	if (readl(rp2350_timer_base + RP2350_TIMER_INTR) & RP2350_TIMER_ALARM_BIT)
		return 0;
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_ARMED);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTR);
	return -ETIME;
}

static struct clock_event_device rp2350_timer_event = {
	.name = "rp2350-timer0",
	.rating = 300,
	.features = CLOCK_EVT_FEAT_ONESHOT,
	.set_state_shutdown = rp2350_timer_shutdown,
	.set_state_oneshot = rp2350_timer_oneshot,
	.set_state_oneshot_stopped = rp2350_timer_shutdown,
	.tick_resume = rp2350_timer_shutdown,
	.set_next_event = rp2350_timer_next_event,
};

/* The raw count, unlatched: the high word read around the low one, again if the low one carried into it. */
static u64 notrace rp2350_timer_sched_clock_read(void)
{
	u32 hi, lo, again;

	do {
		hi = readl_relaxed(rp2350_timer_base + RP2350_TIMER_RAWH);
		lo = readl_relaxed(rp2350_timer_base + RP2350_TIMER_RAWL);
		again = readl_relaxed(rp2350_timer_base + RP2350_TIMER_RAWH);
	} while (hi != again);
	return (u64)hi << 32 | lo;
}

static u64 rp2350_timer_clocksource_read(struct clocksource *cs)
{
	return rp2350_timer_sched_clock_read();
}

/* 64 bits never wrap, so NO_HZ idle sleeps as long as the next timer allows */
static struct clocksource rp2350_timer_clocksource = {
	.name = "rp2350-timer0",
	.rating = 300,
	.read = rp2350_timer_clocksource_read,
	.mask = CLOCKSOURCE_MASK(64),
	.flags = CLOCK_SOURCE_IS_CONTINUOUS,
};

static irqreturn_t rp2350_timer_interrupt(int irq, void *data)
{
	struct clock_event_device *evt = data;

	if (!(readl(rp2350_timer_base + RP2350_TIMER_INTS) & RP2350_TIMER_ALARM_BIT))
		return IRQ_NONE;
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTR);
	writel(RP2350_TIMER_ALARM_BIT, rp2350_timer_base + RP2350_TIMER_INTF + RP2350_TIMER_CLR);
	/* Ack before the callback: it may program the next alarm itself. */
	evt->event_handler(evt);
	return IRQ_HANDLED;
}

static bool __init rp2350_timer_clock_valid(void)
{
	void __iomem *clocks = (void __iomem *)0x40010000UL;
	void __iomem *ticks = (void __iomem *)0x40108000UL;

	/* SDK handoff: 12 MHz XOSC / 1, TICK_TIMER0 enabled at 12 cycles/tick. */
	if (readl(clocks + 0x38) != BIT(2) ||
	    readl(clocks + 0x34) != BIT(16) ||
	    (readl(ticks + 0x18) & 3) != 3 ||
	    readl(ticks + 0x1c) != 12)
		return false;
	return !(readl(rp2350_timer_base + RP2350_TIMER_SOURCE) & BIT(0)) &&
	       !(readl(rp2350_timer_base + RP2350_TIMER_PAUSE) & BIT(0)) &&
	       !(readl(rp2350_timer_base + RP2350_TIMER_LOCKED) & BIT(0));
}

static int __init rp2350_timer_init(struct device_node *node)
{
	int irq, ret;
	u32 rate;

	if (of_property_read_u32(node, "clock-frequency", &rate) ||
	    rate != RP2350_TIMER_HZ)
		return -EINVAL;
	rp2350_timer_base = of_iomap(node, 0);
	if (!rp2350_timer_base)
		return -ENXIO;
	if (!rp2350_timer_clock_valid()) {
		pr_err("expected running, unlocked 1 MHz reference timer\n");
		ret = -EINVAL;
		goto unmap;
	}

	/* Take only alarm 0; preserve the counter and every other timer/alarm. */
	rp2350_timer_shutdown(&rp2350_timer_event);
	irq = irq_of_parse_and_map(node, 0);
	if (!irq) {
		ret = -EINVAL;
		goto unmap;
	}
	rp2350_timer_event.cpumask = cpumask_of(0);
	rp2350_timer_event.irq = irq;
	ret = request_irq(irq, rp2350_timer_interrupt, IRQF_TIMER,
			  rp2350_timer_event.name, &rp2350_timer_event);
	if (ret)
		goto dispose_irq;
	clockevents_config_and_register(&rp2350_timer_event, RP2350_TIMER_HZ,
				       RP2350_TIMER_MIN_DELTA, RP2350_TIMER_MAX_DELTA);
	sched_clock_register(rp2350_timer_sched_clock_read, 64, RP2350_TIMER_HZ);
	ret = clocksource_register_hz(&rp2350_timer_clocksource, RP2350_TIMER_HZ);
	if (ret)
		pr_warn("no clocksource (%d): timekeeping stays on jiffies\n", ret);
	return 0;

dispose_irq:
	irq_dispose_mapping(irq);
unmap:
	iounmap(rp2350_timer_base);
	rp2350_timer_base = NULL;
	return ret;
}
TIMER_OF_DECLARE(rp2350_timer0, "raspberrypi,rp2350-timer", rp2350_timer_init);
