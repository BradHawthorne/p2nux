/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Place DTB at 0x11004000, print last CDC line, permanent jump to Image. */
/* The Image staged, the DTB measured and seeded, and the userland slot's cpio at initrd_addr (0 bytes:
 * none) named in /chosen; then the jump to `kernel`: PSRAM's copy, or the slot's payload for a kernel read in place. */
void p2nux_jump_kernel(uint32_t kernel, uint32_t initrd_addr, uint32_t initrd_bytes) __attribute__((noreturn));

/* The boot's timeline. TIMER0's microseconds since the reset at the end of each phase, in the order of
 * /chosen's "p2nux,boot-timeline" (kernel/dts/fruitjam-minimal.dts), which the jump writes them into; the kernel's
 * clock is the same counter, and /proc/fjboot reports both. */
enum p2nux_phase {
    P2NUX_PHASE_MAIN,       /* main() entered: the boot ROM and the SDK's runtime done */
    P2NUX_PHASE_CLOCKS,     /* 324 MHz and the USB clock up, stdio started */
    P2NUX_PHASE_PSRAM,      /* PSRAM started and measured */
    P2NUX_PHASE_IMAGE,      /* the Image's slot checked */
    P2NUX_PHASE_INITRD,     /* the userland's slot checked */
    P2NUX_PHASE_SEED,       /* the TRNG's seed collected into the device tree */
    P2NUX_PHASE_MEASURED,   /* both slots hashed into the device tree */
    P2NUX_PHASE_DTB,        /* the timeline written, the device tree about to be placed */
    P2NUX_PHASES
};
void p2nux_stamp(enum p2nux_phase phase);
