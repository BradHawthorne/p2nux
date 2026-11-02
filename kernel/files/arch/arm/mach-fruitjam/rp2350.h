/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Bradley Hawthorne */
/*
 * The RP2350's facts the Fruit Jam machine uses (rp2350.c): what is true of the chip on any RP2350 board.
 */
#ifndef RP2350_H
#define RP2350_H

#include <linux/init.h>
#include <linux/reboot.h>

void rp2350_restart(enum reboot_mode mode, const char *cmd);	/* the machine's restart: the watchdog */
void __init rp2350_div_trap(void);			/* CCR.DIV_0_TRP: a user divide by zero is SIGFPE */
void __init rp2350_cycle_delay(void);			/* udelay counts clk_sys cycles on the DWT */
extern u32 rp2350_psram_bytes;				/* the QMI PSRAM's size, as the machine was handed it */
void __init rp2350_access_control(void);		/* peripherals closed to unprivileged code */
extern u32 rp2350_access_lock_at_boot;			/* ACCESSCTRL's LOCK as this boot found it */
u32 rp2350_timer_us(void);				/* TIMER0 since the reset: the stub's clock and sched_clock's */

#endif
