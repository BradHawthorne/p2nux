// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The boot keyboard or mouse behind the hub (fruitjam_usb_kbd.h). Kernel only. */
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/delay.h>
#include <linux/module.h>
#include <linux/string.h>
#include "fruitjam_usb_host.h"
#include "fruitjam_usb_enum.h"
#include "fruitjam_usb_kbd.h"

#define FJ_USB_KBD_ASSUMED_EP		0x81u
#define FJ_USB_KBD_ASSUMED_INTERVAL	10u

static int kbd_nodata(struct fj_usb_kbd *k, const u8 s[8])
{
	unsigned int tries;

	for (tries = 0; tries < 3; tries++) {
		if (fj_usb_host_control_nodata(k->addr, s, k->ls) == 0)
			return 0;
		fj_usb_host_frame_now();
		msleep(1);
	}
	return -1;
}

int fj_usb_kbd_attach(struct fj_usb_kbd *k, u8 addr, u8 port, bool ls)
{
	u8 s[8];
	unsigned int total;
	int r;

	memset(k, 0, sizeof(*k));
	k->port = port;
	k->ls = ls;
	k->ep0_size = 8;
	/* 1. SET_ADDRESS at address 0 (through the hub, low speed if the port says so). */
	fj_usb_setup(s, 0x00, FJ_USB_REQ_SET_ADDRESS, addr, 0, 0);
	if (fj_usb_host_control_nodata(0, s, ls))
		return -1;
	k->addr = addr;
	k->step = 1;
	msleep(2);
	/* 2. The first 8 bytes of the device descriptor: bMaxPacketSize0; then the rest if it comes. */
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 8);
	r = fj_usb_host_control_read2(addr, s, k->device, 8, ls, 8);
	if (r < 8)
		return -2;
	k->ep0_size = k->device[7] ? k->device[7] : 8;
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
	r = fj_usb_host_control_read2(addr, s, k->device, 18, ls, k->ep0_size);
	k->device_len = r > 0 ? r : 8;
	k->step = 2;
	/*
	 * 3. The configuration descriptor, to find the boot interface; a multi-packet read on a
	 * low-speed device needs timely ACKs, so the boot shape is assumed when it does not come.
	 */
	k->iface = 0;
	k->ep = FJ_USB_KBD_ASSUMED_EP;
	k->ep_size = 8;
	k->interval_ms = FJ_USB_KBD_ASSUMED_INTERVAL;
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 9);
	r = fj_usb_host_control_read2(addr, s, k->config, 9, ls, k->ep0_size);
	if (r >= 9) {
		total = k->config[2] | (k->config[3] << 8);
		if (total > sizeof(k->config))
			total = sizeof(k->config);
		fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0200, 0, (u16)total);
		r = fj_usb_host_control_read2(addr, s, k->config, total, ls, k->ep0_size);
		k->config_len = r > 0 ? r : 0;
		if (r >= 9) {
			struct fj_usb_boot_iface bi[4];
			unsigned int n = fj_usb_enum_find_boot(k->config, (size_t)r, bi, 4), i;

			for (i = 0; i < n; i++) {
				if (bi[i].protocol == FJ_USB_PROTO_KEYBOARD || !k->protocol) {
					k->protocol = bi[i].protocol;
					k->iface = bi[i].interface;
					k->ep = bi[i].ep_addr;
					k->ep_size = bi[i].ep_size ? bi[i].ep_size : 8;
					k->interval_ms = bi[i].interval ? bi[i].interval : FJ_USB_KBD_ASSUMED_INTERVAL;
					k->config_read = true;
				}
				if (k->protocol == FJ_USB_PROTO_KEYBOARD)
					break;
			}
		}
	}
	k->step = 3;
	/* 4. SET_CONFIGURATION(1). */
	fj_usb_setup(s, 0x00, FJ_USB_REQ_SET_CONFIGURATION, 1, 0, 0);
	if (kbd_nodata(k, s))
		return -4;
	k->step = 4;
	/* 5. SET_PROTOCOL(boot) on the interface; a mouse will take it too. */
	fj_usb_setup(s, 0x21, FJ_USB_HID_REQ_SET_PROTOCOL, 0, k->iface, 0);
	if (kbd_nodata(k, s))
		return -5;
	k->step = 5;
	/*
	 * 6. SET_IDLE: a keyboard restates its keys every FJ_USB_KBD_IDLE_MS (the
	 * duration is in 4 ms units), so a snapshot lost to a corrupt report comes
	 * back; a mouse reports only changes. A keyboard that refuses a duration
	 * gets 0 and relies on the next key change.
	 */
	{
		unsigned int idle = k->protocol == FJ_USB_PROTO_KEYBOARD ? FJ_USB_KBD_IDLE_MS / 4u : 0u;

		fj_usb_setup(s, 0x21, FJ_USB_HID_REQ_SET_IDLE, (u16)(idle << 8), k->iface, 0);
		if (kbd_nodata(k, s)) {
			if (!idle)
				return -6;
			idle = 0;
			fj_usb_setup(s, 0x21, FJ_USB_HID_REQ_SET_IDLE, 0, k->iface, 0);
			if (kbd_nodata(k, s))
				return -6;
		}
		k->idle_ms = (u16)(idle * 4u);
	}
	k->step = 6;
	return 0;
}
EXPORT_SYMBOL_GPL(fj_usb_kbd_attach);

int fj_usb_kbd_poll_once(struct fj_usb_kbd *k, u8 report[8])
{
	u8 buf[8];
	int r = fj_usb_host_in2(k->addr, k->ep & 0x0f, buf, sizeof(buf), k->ls);

	k->polls++;
	if (r > 0) {
		u8 pid = fj_usb_host_last()->reply[0] & 0x0f;

		if (pid == k->last_pid && !memcmp(buf, k->last_report, (size_t)r)) {
			k->dups++;	/* our ACK was late: the device sent it again */
			return 0;
		}
		memset(report, 0, 8);
		memcpy(report, buf, (size_t)r);
		k->reports++;
		k->last_pid = pid;
		return r;
	}
	if (r == FJ_USB_NAK)
		k->naks++;
	else if (r == FJ_USB_SILENT)
		k->silences++;
	else
		k->errors++;
	return r;
}
EXPORT_SYMBOL_GPL(fj_usb_kbd_poll_once);
