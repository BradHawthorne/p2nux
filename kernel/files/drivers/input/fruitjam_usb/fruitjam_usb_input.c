// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The keyboard's and the mouse's input devices (fruitjam_usb_input.h). */
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/input.h>
#include <linux/unaligned.h>

#include "fruitjam_usb_enum.h"
#include "fruitjam_usb_hub.h"
#include "fruitjam_usb_input.h"
#include "fruitjam_usb_kbd_state.h"
#include "fruitjam_usb_keycode.h"

static const unsigned short mouse_buttons[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA };

/* Each port's names, kept for the life of the kernel: an open event device may still read them after a detach. */
static char names[FJ_USB_HUB_MAX_PORTS + 1][32], physs[FJ_USB_HUB_MAX_PORTS + 1][32];

struct input_dev *fj_usb_input_create(const struct fj_usb_kbd *k, unsigned int port)
{
	bool keyboard = k->protocol == FJ_USB_PROTO_KEYBOARD;
	struct input_dev *in;
	unsigned int u, i;
	u16 vendor = 0, product = 0, version = 0;
	int err;

	if (k->device_len >= 14) {	/* idVendor, idProduct and bcdDevice from the device descriptor */
		vendor = get_unaligned_le16(&k->device[8]);
		product = get_unaligned_le16(&k->device[10]);
		version = get_unaligned_le16(&k->device[12]);
	}
	if (port > FJ_USB_HUB_MAX_PORTS || (!keyboard && k->protocol != FJ_USB_PROTO_MOUSE))
		return NULL;
	in = input_allocate_device();
	if (!in)
		return NULL;
	snprintf(names[port], sizeof(names[port]), "USB %s %04x:%04x", keyboard ? "keyboard" : "mouse", vendor, product);
	snprintf(physs[port], sizeof(physs[port]), "fruitjam-usb/port%u/input0", port);
	in->name = names[port];
	in->phys = physs[port];
	in->id.bustype = BUS_USB;
	in->id.vendor = vendor;
	in->id.product = product;
	in->id.version = version;
	if (keyboard) {
		__set_bit(EV_KEY, in->evbit);
		__set_bit(EV_REP, in->evbit);
		for (u = 0; u < 256; u++)
			if (fj_usb_keycode(u))
				__set_bit(fj_usb_keycode(u), in->keybit);
		/* Set before registering, so the input core leaves repeats to the driver; EVIOCSREP changes them. */
		in->rep[REP_DELAY] = FJ_USB_REPEAT_DELAY_MS;
		in->rep[REP_PERIOD] = FJ_USB_REPEAT_PERIOD_MS;
	} else {
		__set_bit(EV_KEY, in->evbit);
		__set_bit(EV_REL, in->evbit);
		for (i = 0; i < ARRAY_SIZE(mouse_buttons); i++)
			__set_bit(mouse_buttons[i], in->keybit);
		__set_bit(REL_X, in->relbit);
		__set_bit(REL_Y, in->relbit);
		__set_bit(REL_WHEEL, in->relbit);
	}
	err = input_register_device(in);
	if (err) {
		pr_info("port %u: no input device (%d)\n", port, err);
		input_free_device(in);
		return NULL;
	}
	return in;
}

void fj_usb_input_destroy(struct input_dev *in)
{
	if (in)
		input_unregister_device(in);
}

void fj_usb_input_keys(struct input_dev *in, const u8 from[8], const u8 to[8])
{
	struct fj_kbd_change c[FJ_KBD_CHANGES_MAX];
	unsigned int n, i, code;

	if (!in)
		return;
	n = fj_kbd_transitions(from, to, c);
	for (i = 0; i < n; i++) {
		code = fj_usb_keycode(c[i].usage);
		if (code)
			input_report_key(in, code, c[i].pressed);
	}
	if (n)
		input_sync(in);
}

void fj_usb_input_repeat(struct input_dev *in, u8 usage)
{
	unsigned int code = fj_usb_keycode(usage);

	if (!in || !code)
		return;
	input_event(in, EV_KEY, code, 2);
	input_sync(in);
}

void fj_usb_input_mouse(struct input_dev *in, const u8 *report, int len)
{
	unsigned int i;

	if (!in || len < 3)
		return;
	for (i = 0; i < ARRAY_SIZE(mouse_buttons); i++)
		input_report_key(in, mouse_buttons[i], report[0] & (1u << i));
	input_report_rel(in, REL_X, (s8)report[1]);
	input_report_rel(in, REL_Y, (s8)report[2]);
	if (len > 3)
		input_report_rel(in, REL_WHEEL, (s8)report[3]);
	input_sync(in);
}
