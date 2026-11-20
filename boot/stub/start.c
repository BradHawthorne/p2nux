// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The stub's first instructions: the Armv8-M vector table the boot ROM enters through, the image definition the ROM
 * looks for (image_def.h), and the reset handler. The table holds the 16 entries of the core's own exceptions (Armv8-M
 * ARM, B3.30): the stub enables no interrupt, so it has no IRQ entries, and every exception goes to one handler.
 */
#include <stdint.h>

#include "image_def.h"
#include "rp2350.h"
#include "start.h"

extern uint32_t __stack_top[], __stack_limit[];
extern uint32_t __data_load[], __data_start[], __data_end[], __bss_start[], __bss_end[];

void reset(void);
static void exception(void);

struct vector_table {
	uint32_t *stack;
	void (*handler[15])(void);
};

__attribute__((section(".vectors"), used)) static const struct vector_table vectors = {
	.stack = __stack_top,
	.handler = {
		reset,
		exception, exception, exception, exception, exception, exception,	/* NMI to SecureFault */
		0, 0, 0,
		exception, exception,		/* SVCall, DebugMonitor */
		0,
		exception, exception,		/* PendSV, SysTick */
	},
};

__attribute__((section(".image_def"), used)) static const uint32_t image_def[] = IMAGE_DEF_WORDS;

/*
 * Whether the ROM sets SP from the table is not something the stub relies on: the handler sets MSP itself, then
 * MSPLIM, in that order, so that no push lands below the limit. PRIMASK masks every interrupt the ROM may have left
 * enabled; faults still escalate to HardFault.
 */
__attribute__((naked, noreturn)) void reset(void)
{
	__asm__ volatile(
		"cpsid	i\n"
		"ldr	r0, =__stack_top\n"
		"msr	msp, r0\n"
		"ldr	r0, =__stack_limit\n"
		"msr	msplim, r0\n"
		"b	reset_c\n");
}

__attribute__((noreturn, used)) void reset_c(void)
{
	uint32_t *src = __data_load, *dst = __data_start;

	writel((uint32_t)(uintptr_t)&vectors, PPB_BASE + M33_VTOR);
	while (dst < __data_end)
		*dst++ = *src++;
	for (dst = __bss_start; dst < __bss_end; dst++)
		*dst = 0;
	stub_main();
}

/*
 * The frame is on MSP: the stub never runs in Thread mode on PSP. MSPLIM is cleared first, so that a fault taken on
 * a stack at its limit can still run the handler, which then spills into SRAM8 below the stack (2.2.3), unused.
 */
__attribute__((naked, noreturn)) static void exception(void)
{
	__asm__ volatile(
		"movs	r3, #0\n"
		"msr	msplim, r3\n"
		"mrs	r0, msp\n"
		"mov	r1, lr\n"
		"mrs	r2, ipsr\n"
		"b	stub_fault\n");
}
