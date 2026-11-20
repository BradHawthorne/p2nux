/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_START_H
#define P2NUX_START_H

#include <stdint.h>

/*
 * What start.c hands the image. stub_main() runs on the stub's own stack, with .data copied and .bss zeroed,
 * interrupts masked (PRIMASK) and VTOR at the stub's vector table. Every exception the stub can take, a fault among
 * them, comes to stub_fault() with the frame the core stacked (r0-r3, r12, lr, pc, xpsr) and EXC_RETURN.
 */
struct fault_frame {
	uint32_t r0, r1, r2, r3, r12, lr, pc, xpsr;
};

__attribute__((noreturn)) void stub_main(void);
__attribute__((noreturn)) void stub_fault(const struct fault_frame *frame, uint32_t exc_return, uint32_t ipsr);

#endif
