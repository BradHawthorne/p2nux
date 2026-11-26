// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The hub ladder (fruitjam_usb_hub.h). The pure parts build on the host; the ladder needs the engine. */
#ifdef __KERNEL__
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/delay.h>
#include <linux/module.h>
#include <linux/string.h>
#include "fruitjam_usb_host.h"
#else
#include <string.h>
#endif
#include "fruitjam_usb_hub.h"

bool fj_usb_hub_parse(const u8 *d, size_t len, struct fj_usb_hub_info *out)
{
	if (!d || len < 7 || d[0] < 7 || d[1] != FJ_USB_HUB_DESC_TYPE || d[2] == 0 || d[2] > FJ_USB_HUB_MAX_PORTS)
		return false;
	out->ports = d[2];
	out->characteristics = (u16)(d[3] | (d[4] << 8));
	out->pwr_on_ms = (u8)(d[5] * 2u);	/* the field is in 2 ms units */
	return true;
}

void fj_usb_hub_req_desc(u8 out8[8], u16 length)
{
	fj_usb_setup(out8, FJ_USB_HUB_TYPE_GET_HUB, FJ_USB_REQ_GET_DESCRIPTOR,
		     (u16)(FJ_USB_HUB_DESC_TYPE << 8), 0, length);
}

void fj_usb_hub_req_port_feature(u8 out8[8], bool set, u8 feature, u8 port)
{
	fj_usb_setup(out8, FJ_USB_HUB_TYPE_SET_PORT, set ? FJ_USB_REQ_SET_FEATURE : FJ_USB_REQ_CLEAR_FEATURE,
		     feature, port, 0);
}

void fj_usb_hub_req_port_status(u8 out8[8], u8 port)
{
	fj_usb_setup(out8, FJ_USB_HUB_TYPE_GET_PORT, FJ_USB_REQ_GET_STATUS, 0, port, 4);
}

#ifdef __KERNEL__
#define FJ_USB_HUB_RESET_POLLS	20u
#define FJ_USB_HUB_RESET_POLL_MS 20u

static int hub_nodata(struct fj_usb_hub *h, const u8 s[8])
{
	unsigned int tries;

	for (tries = 0; tries < 3; tries++) {
		int r = fj_usb_host_control_nodata(h->addr, s, false);

		if (r == 0)
			return 0;
		fj_usb_host_frame_now();
		msleep(1);
	}
	return -1;
}

int fj_usb_hub_port_status(struct fj_usb_hub *h, unsigned int port)
{
	u8 s[8], st[4];
	int r;

	if (port == 0 || port > FJ_USB_HUB_MAX_PORTS)
		return -EINVAL;
	fj_usb_hub_req_port_status(s, (u8)port);
	r = fj_usb_host_control_read2(h->addr, s, st, 4, false, h->ep0_size);
	if (r < 4)
		return r < 0 ? r : -EIO;
	h->status[port] = (u16)(st[0] | (st[1] << 8));
	h->change[port] = (u16)(st[2] | (st[3] << 8));
	return 0;
}
EXPORT_SYMBOL_GPL(fj_usb_hub_port_status);

int fj_usb_hub_attach(struct fj_usb_hub *h, u8 addr)
{
	u8 s[8];
	unsigned int p, total;
	int r;

	memset(h, 0, sizeof(*h));
	h->ep0_size = 8;
	/* Frames every millisecond from here on: a hub suspends after 3 ms of silence, and the ladder sleeps. */
	fj_usb_host_frames(true);
	/* 1. SET_ADDRESS at address 0; the hub answers the status stage there and moves afterwards. */
	fj_usb_setup(s, 0x00, FJ_USB_REQ_SET_ADDRESS, addr, 0, 0);
	if (fj_usb_host_control_nodata(0, s, false))
		return -1;
	msleep(2);	/* SetAddress() recovery interval */
	h->addr = addr;
	h->step = 1;
	/* 2. Device descriptor: bMaxPacketSize0 first, then the whole thing. */
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 8);
	r = fj_usb_host_control_read2(addr, s, h->device, 8, false, 8);
	if (r < 8)
		return -2;
	h->ep0_size = h->device[7] ? h->device[7] : 8;
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
	r = fj_usb_host_control_read2(addr, s, h->device, 18, false, h->ep0_size);
	h->device_len = r;
	if (r < 18)
		return -2;
	h->step = 2;
	/* 3. Configuration descriptor: 9 bytes for wTotalLength, then all of it (as far as fits). */
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 9);
	r = fj_usb_host_control_read2(addr, s, h->config, 9, false, h->ep0_size);
	if (r < 9)
		return -3;
	total = h->config[2] | (h->config[3] << 8);
	if (total > sizeof(h->config))
		total = sizeof(h->config);
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0200, 0, (u16)total);
	r = fj_usb_host_control_read2(addr, s, h->config, total, false, h->ep0_size);
	h->config_len = r;
	if (r < 9)
		return -3;
	h->step = 3;
	/* 4. SET_CONFIGURATION(1) before any port request. */
	fj_usb_setup(s, 0x00, FJ_USB_REQ_SET_CONFIGURATION, 1, 0, 0);
	if (hub_nodata(h, s))
		return -4;
	h->step = 4;
	/* 5. The hub descriptor: ports and the power-on time. */
	{
		u8 d[16];

		fj_usb_hub_req_desc(s, sizeof(d));
		r = fj_usb_host_control_read2(addr, s, d, sizeof(d), false, h->ep0_size);
		if (r < 7 || !fj_usb_hub_parse(d, (size_t)r, &h->info))
			return -5;
	}
	h->step = 5;
	/* 6. Power every port, then wait for power-good and the connect debounce. */
	for (p = 1; p <= h->info.ports; p++) {
		fj_usb_hub_req_port_feature(s, true, FJ_USB_PORT_POWER, (u8)p);
		if (hub_nodata(h, s))
			return -6;
	}
	msleep(h->info.pwr_on_ms + 120);
	h->step = 6;
	/* 7. Read every port's status. */
	for (p = 1; p <= h->info.ports; p++)
		if (fj_usb_hub_port_status(h, p))
			return -7;
	h->step = 7;
	return 0;
}
EXPORT_SYMBOL_GPL(fj_usb_hub_attach);

int fj_usb_hub_port_reset(struct fj_usb_hub *h, unsigned int port)
{
	u8 s[8];
	unsigned int i;

	if (port == 0 || port > h->info.ports)
		return -EINVAL;
	fj_usb_hub_req_port_feature(s, true, FJ_USB_PORT_RESET, (u8)port);
	if (hub_nodata(h, s))
		return -1;
	for (i = 0; i < FJ_USB_HUB_RESET_POLLS; i++) {
		msleep(FJ_USB_HUB_RESET_POLL_MS);
		if (fj_usb_hub_port_status(h, port))
			return -2;
		if (h->change[port] & FJ_USB_PC_RESET)
			break;
	}
	fj_usb_hub_req_port_feature(s, false, FJ_USB_C_PORT_RESET, (u8)port);
	hub_nodata(h, s);
	fj_usb_hub_req_port_feature(s, false, FJ_USB_C_PORT_CONNECTION, (u8)port);
	hub_nodata(h, s);
	if (fj_usb_hub_port_status(h, port))
		return -2;
	msleep(10);	/* reset recovery before the device is addressed */
	return (h->status[port] & FJ_USB_PS_ENABLE) ? 0 : -3;
}
EXPORT_SYMBOL_GPL(fj_usb_hub_port_reset);
#endif
