/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The link engine (fruitjam_c6_link.c) as the network driver (fruitjam_c6_nic.c) uses it. Every call but
 * fj_c6_ready() is made with the driver's link lock held.
 */
#ifndef FRUITJAM_C6_H
#define FRUITJAM_C6_H

#include <linux/types.h>
#include "fruitjam_c6_proto.h"

/* PIO2, the DMA and the GPIO blocks out of reset, PIO2's window at GPIO16; -EBUSY when its resources are taken */
int fj_c6_acquire(void);
/* the pins taken and the state machine started; the pins given back as they were */
int fj_c6_open(void);
void fj_c6_close(void);
/* one transaction: the phase, then n bytes out or in */
int fj_c6_xfer(u8 cmd, u32 addr, const u8 *out, u8 *in, int n);
/* c6-nic's register block by the stable rule; -EPROTO without its magic */
int fj_c6_regs(struct fj_nic_regs *r);
/* READY: high while a frame waits for the host, as a level */
bool fj_c6_ready(void);

#endif /* FRUITJAM_C6_H */
