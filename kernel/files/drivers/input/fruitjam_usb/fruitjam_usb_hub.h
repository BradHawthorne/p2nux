/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The hub ladder (USB 2.0 chapter 11) for the Fruit Jam's CH334F: address,
 * descriptors, configuration, hub descriptor, port power, port status and
 * port reset. The request builders and the descriptor/status decoders are
 * pure C and host-tested; the ladder itself drives the host engine.
 */
#ifndef FJ_USB_HUB_H
#define FJ_USB_HUB_H

#include "fruitjam_usb_wire.h"

#define FJ_USB_HUB_MAX_PORTS	7u
#define FJ_USB_HUB_DESC_TYPE	0x29u

/* bmRequestType for the class requests. */
#define FJ_USB_HUB_TYPE_GET_HUB		0xa0u	/* device, class, IN */
#define FJ_USB_HUB_TYPE_SET_PORT	0x23u	/* other, class, OUT */
#define FJ_USB_HUB_TYPE_GET_PORT	0xa3u	/* other, class, IN */

/* Port features. */
#define FJ_USB_PORT_CONNECTION		0u
#define FJ_USB_PORT_ENABLE		1u
#define FJ_USB_PORT_RESET		4u
#define FJ_USB_PORT_POWER		8u
#define FJ_USB_C_PORT_CONNECTION	16u
#define FJ_USB_C_PORT_ENABLE		17u
#define FJ_USB_C_PORT_RESET		20u

/* wPortStatus bits. */
#define FJ_USB_PS_CONNECTION	(1u << 0)
#define FJ_USB_PS_ENABLE	(1u << 1)
#define FJ_USB_PS_RESET		(1u << 4)
#define FJ_USB_PS_POWER		(1u << 8)
#define FJ_USB_PS_LOW_SPEED	(1u << 9)
/* wPortChange bits. */
#define FJ_USB_PC_CONNECTION	(1u << 0)
#define FJ_USB_PC_ENABLE	(1u << 1)
#define FJ_USB_PC_RESET		(1u << 4)

struct fj_usb_hub_info {
	u8 ports;
	u8 pwr_on_ms;		/* bPwrOn2PwrGood, already in ms */
	u16 characteristics;
};

/* Pure C. A hub descriptor is at least 7 bytes of type 0x29. */
bool fj_usb_hub_parse(const u8 *d, size_t len, struct fj_usb_hub_info *out);
void fj_usb_hub_req_desc(u8 out8[8], u16 length);
void fj_usb_hub_req_port_feature(u8 out8[8], bool set, u8 feature, u8 port);
void fj_usb_hub_req_port_status(u8 out8[8], u8 port);

#ifdef __KERNEL__
struct fj_usb_hub {
	u8 addr;
	u8 ep0_size;
	int step;			/* the last ladder step completed */
	struct fj_usb_hub_info info;
	u8 device[18];
	int device_len;
	u8 config[64];
	int config_len;
	u16 status[FJ_USB_HUB_MAX_PORTS + 1];	/* 1-based */
	u16 change[FJ_USB_HUB_MAX_PORTS + 1];
};

/*
 * Steps 1..7: address, device descriptor, configuration descriptor, SET_CONFIGURATION, hub descriptor,
 * port power, port status of every port. Returns 0 or the negative step that failed.
 */
int fj_usb_hub_attach(struct fj_usb_hub *h, u8 addr);
int fj_usb_hub_port_status(struct fj_usb_hub *h, unsigned int port);
/* PORT_RESET and wait for C_PORT_RESET (20 x 20 ms), clear the change bits; 0 if the port is enabled. */
int fj_usb_hub_port_reset(struct fj_usb_hub *h, unsigned int port);
#endif

#endif
