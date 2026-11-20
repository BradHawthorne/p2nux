/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* The clock plan: clk_sys 324 MHz, USB 48 MHz, VREG 1.30 V. */
#define UCLINUX_CLK_SYS_HZ  324000000u
#define UCLINUX_CLK_USB_HZ   48000000u
#define UCLINUX_VREG_FLOOR_HZ 252000000u

bool uclinux_clocks_init_324(void);
uint32_t uclinux_clk_sys_hz(void);
uint32_t uclinux_clk_usb_hz(void);
