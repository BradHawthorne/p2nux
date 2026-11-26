/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * HID keyboard usages (the boot report's bytes, and 0xe0-0xe7 for the
 * modifier bits) as Linux key codes, from the HID Usage Tables' keyboard
 * page. Pure C, host-tested.
 */
#ifndef FJ_USB_KEYCODE_H
#define FJ_USB_KEYCODE_H

#include <linux/input-event-codes.h>

/* The key code for a usage, or KEY_RESERVED (0) for one with no key. */
unsigned int fj_usb_keycode(unsigned int usage);

#endif
