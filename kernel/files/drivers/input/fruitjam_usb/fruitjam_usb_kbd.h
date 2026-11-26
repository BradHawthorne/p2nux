/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A boot-protocol keyboard or mouse behind the hub: the child ladder
 * (address, descriptors, configuration, boot protocol, idle) and one poll of
 * its interrupt-IN endpoint.
 */
#ifndef FJ_USB_KBD_H
#define FJ_USB_KBD_H

#include "fruitjam_usb_wire.h"	/* u8/u32 on the host and in the kernel */

/* A keyboard restates its keys this often (SET_IDLE), so state lost to a corrupt report comes back. */
#define FJ_USB_KBD_IDLE_MS	500u

struct fj_usb_kbd {
	u8 addr, port;
	bool ls;
	u8 ep0_size, iface, ep, ep_size, interval_ms;
	u8 protocol;		/* 1 keyboard, 2 mouse, 0 unknown */
	u16 idle_ms;		/* the SET_IDLE the device accepted: 0 reports only changes */
	u8 device[18];
	int device_len;
	u8 config[64];
	int config_len;
	bool config_read;	/* false: the boot shape was assumed (interface 0, endpoint 0x81) */
	int step;
	u32 polls, reports, dups, naks, silences, errors;
	u8 last_report[8];	/* kept by the caller: the last report it took, for the repeat check */
	u8 last_pid;
};

/*
 * Steps: 1 SET_ADDRESS, 2 device descriptor, 3 configuration (or assumed), 4 SET_CONFIGURATION,
 * 5 SET_PROTOCOL(boot), 6 SET_IDLE. Returns 0 or the negative step that failed.
 */
int fj_usb_kbd_attach(struct fj_usb_kbd *k, u8 addr, u8 port, bool ls);
/*
 * One interrupt-IN poll: a new report (zero-padded to 8) returns its length, a repeat of the last
 * report (our ACK was late) returns 0, otherwise the fj_usb_status. Counters are kept.
 */
int fj_usb_kbd_poll_once(struct fj_usb_kbd *k, u8 report[8]);

#endif
