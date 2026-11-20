// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Thin clock bring-up for M0 stub.
 * Policy: clk_sys parks on clk_ref while PLL_SYS is reprogrammed, then switches back.
 * HSTX's clock is not set up here.
 */
#include "clocks_324.h"

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/pll.h"
#include "hardware/vreg.h"
#include "hardware/xosc.h"

uint32_t uclinux_clk_sys_hz(void) {
    return clock_get_hz(clk_sys);
}

uint32_t uclinux_clk_usb_hz(void) {
    return clock_get_hz(clk_usb);
}

static void park_on_ref(void) {
    uint32_t ref_hz = clock_get_hz(clk_ref);
    clock_configure(clk_sys, CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLK_REF, 0, ref_hz, ref_hz);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_XOSC_CLKSRC, ref_hz, ref_hz);
}

bool uclinux_clocks_init_324(void) {
    /* Family operating point for the 324 MHz coupled clock path. */
    vreg_set_voltage(VREG_VOLTAGE_1_30);
    sleep_ms(2);

    park_on_ref();

    /* Retune PLL_SYS; leave PLL_USB at 48 MHz. false returns failure, not panic. */
    if (!set_sys_clock_khz(UCLINUX_CLK_SYS_HZ / 1000u, false))
        return false;

    /* Ensure peri from sys for consistency */
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,
                    clock_get_hz(clk_sys), clock_get_hz(clk_sys));

    return clock_get_hz(clk_sys) == UCLINUX_CLK_SYS_HZ &&
           clock_get_hz(clk_usb) == UCLINUX_CLK_USB_HZ;
}
