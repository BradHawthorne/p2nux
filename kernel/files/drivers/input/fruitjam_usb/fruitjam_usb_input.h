/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The input devices: one per keyboard or mouse on a hub port, registered
 * when the port attaches and unregistered when it goes (the input core then
 * releases whatever was held). A keyboard reports key codes with the
 * driver's own typematic as repeat events; a mouse reports relative motion,
 * the wheel and five buttons.
 */
#ifndef FJ_USB_INPUT_H
#define FJ_USB_INPUT_H

#include <linux/input.h>

#include "fruitjam_usb_kbd.h"

#define FJ_USB_REPEAT_DELAY_MS	400
#define FJ_USB_REPEAT_PERIOD_MS	40

struct input_dev *fj_usb_input_create(const struct fj_usb_kbd *k, unsigned int port);
void fj_usb_input_destroy(struct input_dev *in);
/* A keyboard's transitions from one trusted report to the next. */
void fj_usb_input_keys(struct input_dev *in, const u8 from[8], const u8 to[8]);
/* A typematic repeat of the key with this usage. */
void fj_usb_input_repeat(struct input_dev *in, u8 usage);
/* A boot mouse report: buttons, dx, dy and, when len > 3, the wheel. */
void fj_usb_input_mouse(struct input_dev *in, const u8 *report, int len);

#endif
