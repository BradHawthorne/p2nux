/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define P2NUX_FAULT_MAGIC 0xf17a0000u
#define P2NUX_FAULT_MAGIC_MASK 0xffff0000u
#define P2NUX_FAULT_FRAME_VALID 0x0200u
#define P2NUX_FAULT_UNSUPPORTED 0x0400u
#define P2NUX_FAULT_STACK_ERROR 0x0800u
#define P2NUX_FAULT_RANGE_ERROR 0x1000u
#define P2NUX_FAULT_XPSR_ERROR 0x2000u

struct p2nux_fault_record {
    uint32_t pc, lr, sp, xpsr, marker, exc_return, cfsr, hfsr;
};

/* Pure decoder also used by the host test; reason is WATCHDOG.REASON. */
bool p2nux_fault_decode(const uint32_t scratch[8], uint32_t reason,
                         struct p2nux_fault_record *record);
/* Call first in main, before clocks/stdio: copy retained words, consume magic. */
bool p2nux_fault_capture(void);
/* The SRAM records a fault leaves beside the scratch words (boot_map.h): the recorder's stack record and
 * pstore's ramoops console zone, where the kernel mirrors its console. Pointers, so the host test can stand its own
 * buffers in. */
extern uint32_t *p2nux_fault_stack;
extern const uint8_t *p2nux_fault_console;
/* Call after stdio initialization if capture returned true; caller holds USB. */
void p2nux_fault_report(void);
