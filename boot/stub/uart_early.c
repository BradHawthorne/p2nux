// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * Interim earlycon bring-up: leave UART0 ready for pl011 earlycon.
 * Pins: GPIO44 TX / GPIO45 RX (Fruit Jam A4/A5). MMIO 0x40070000.
 */
#include "uart_early.h"

#include "hardware/gpio.h"
#include "hardware/uart.h"
#include "pico/stdlib.h"

#define P2NUX_EARLY_UART      uart0
#define P2NUX_EARLY_UART_TX   44
#define P2NUX_EARLY_UART_RX   45
#define P2NUX_EARLY_UART_BAUD 3000000   /* exact at clk_peri 324 MHz: 6 + 48/64 (owner, 2026-10-07) */

bool p2nux_uart_early_init(void) {
    gpio_set_function(P2NUX_EARLY_UART_TX, GPIO_FUNC_UART);
    gpio_set_function(P2NUX_EARLY_UART_RX, GPIO_FUNC_UART);
    uart_init(P2NUX_EARLY_UART, P2NUX_EARLY_UART_BAUD);
    uart_set_hw_flow(P2NUX_EARLY_UART, false, false);
    uart_set_format(P2NUX_EARLY_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(P2NUX_EARLY_UART, false);
    /* Prove TX path once for a scope/adapter; Linux will reuse the block. */
    uart_puts(P2NUX_EARLY_UART, "\r\np2nux earlycon uart0 ready\r\n");
    return true;
}
