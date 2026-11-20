/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_USB_DESC_H
#define P2NUX_USB_DESC_H

#include <stdint.h>

/*
 * The stub's USB device as a host sees it: one configuration with two functions.
 *   - Interfaces 0 and 1: a serial port carrying the boot log, declared the way Linux's CDC ACM function declares
 *     itself (drivers/usb/gadget/function/f_acm.c), with the endpoints that function takes on this board's
 *     controller, so the host sees the same port before Linux runs as after.
 *   - Interface 2: a reset interface (vendor class 0xff, subclass 0, protocol 1), the interface picotool looks for
 *     when it reboots a board.
 * Microsoft OS 1.0 descriptors, served as Linux's gadget core serves them (drivers/usb/gadget/composite.c), ask
 * Windows to bind WinUSB to the reset interface without a driver install. Every value is a hypothesis until hosts
 * enumerate the device: Linux at the stub's step 2, then Windows.
 *
 * The device's code calls usb_desc_init() once with the chip's ID (chip_id.h), or USB_DESC_NO_CHIP_ID when the OTP
 * refused the read and the device goes without a serial, then passes each standard GET_DESCRIPTOR request to
 * usb_desc_get() and each vendor-type request to usb_desc_vendor(). A reply without data is a stall. The device
 * sends at most the request's wLength bytes of a longer reply.
 */

#define USB_DESC_VID		0x2e8a	/* the reference stub's identity for now; our own is an open item before R1 */
#define USB_DESC_PID		0x0009
#define USB_DESC_BCD_DEVICE	0x0001	/* the stub's own release number, not the pico-sdk's 1.00 (usb_desc.c) */

#define USB_DESC_IF_COMM	0
#define USB_DESC_IF_DATA	1
#define USB_DESC_IF_RESET	2
#define USB_DESC_EP_NOTIFY	0x83	/* the endpoints Linux's f_acm takes on this board (measured 2026-11-02) */
#define USB_DESC_EP_IN		0x81
#define USB_DESC_EP_OUT		0x02
#define USB_DESC_MS_VENDOR_CODE	0x20	/* bRequest of the Microsoft OS descriptor requests (usb_desc.c) */
#define USB_DESC_NO_CHIP_ID	UINT64_MAX	/* what the OTP's read alias returns on a permission failure (13.1) */

struct usb_desc_reply {
	const void *data;	/* NULL: stall */
	uint16_t len;
};

void usb_desc_init(uint64_t chip_id);
struct usb_desc_reply usb_desc_get(uint16_t wValue, uint16_t wIndex);
struct usb_desc_reply usb_desc_vendor(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue, uint16_t wIndex);

#endif
