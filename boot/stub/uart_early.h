/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_UART_EARLY_H
#define P2NUX_UART_EARLY_H

#include <stdbool.h>

/** Init RP2350 UART0 on GPIO44/45 @ 3 Mbaud for Linux earlycon. */
bool p2nux_uart_early_init(void);

#endif
