// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * Kill stub IRQs before permanent Image jump.
 *
 * Linux __v7m_setup briefly does cpsie + svc with VTOR=vector_table.
 * Pending USB/UART/SysTick from the stub will HardFault in that window
 * and we never reach fruitjam_init_early (stuck cyan NeoPixels).
 *
 * Also drop USB device pullup so the host tears down stub stdio CDC
 * (2E8A:0009) before Linux UDC/g_serial re-enumerates on USB-C.
 */
#include "irqs_quiesce.h"

#include "hardware/irq.h"
#include "hardware/structs/m33.h"
#include "hardware/structs/systick.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "pico/platform.h"

void p2nux_irqs_quiesce(void) {
    /* No stub handler may run while its peripheral state is being torn down. */
    (void)save_and_disable_interrupts();

    /* SysTick off (CSR ENABLE + TICKINT). */
    systick_hw->csr = 0;
    systick_hw->rvr = 0;
    systick_hw->cvr = 0;
    m33_hw->icsr = M33_ICSR_PENDSTCLR_BITS | M33_ICSR_PENDSVCLR_BITS;

    /* INTF is a read/write force register, not a W1C status register. */
    usb_hw->inte = 0;
    usb_hw->intf = 0;
    usb_hw->sie_ctrl &= ~(uint32_t)USB_SIE_CTRL_PULLUP_EN_BITS;
    usb_hw->sie_status = 0xffffffffu;
    __dsb();

    /* Clear NVIC only after the USB source can no longer re-pend it. */
    for (uint i = 0; i < NUM_IRQS; i++) {
        irq_set_enabled(i, false);
        irq_clear(i);
    }

    /* PRIMASK remains masked across the jump. */
    __dsb();
    __isb();
}
