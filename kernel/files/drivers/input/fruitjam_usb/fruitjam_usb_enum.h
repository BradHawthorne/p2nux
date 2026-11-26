/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef _FJ_USB_ENUM_H
#define _FJ_USB_ENUM_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
#include <stddef.h>
typedef uint8_t u8;
#endif

#define FJ_USB_DESC_INTERFACE	4u
#define FJ_USB_DESC_ENDPOINT	5u
#define FJ_USB_CLASS_HID	3u
#define FJ_USB_SUBCLASS_BOOT	1u
#define FJ_USB_PROTO_KEYBOARD	1u
#define FJ_USB_PROTO_MOUSE	2u

struct fj_usb_boot_iface {
	u8 interface;
	u8 protocol;	/* 1 kbd, 2 mouse */
	u8 ep_addr;
	u8 ep_size;
	u8 interval;
};

unsigned int fj_usb_enum_find_boot(const u8 *cfg, size_t len,
			       struct fj_usb_boot_iface *out, unsigned int max);

#endif
