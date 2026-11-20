/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_USBD_H
#define P2NUX_USBD_H

#include <stdint.h>

/*
 * The stub's USB device (usb_desc.h's), on the RP2350's controller (12.7), polled: nothing happens between calls to
 * usbd_poll(). The log port sends what usbd_tx() is given each time a host opens it (sets DTR), from the start, so a
 * late host still reads the whole boot. What the host writes to it goes to usbd_rx(), which the image provides.
 *
 * The host's ways back to the boot ROM, each answered once its request's status stage is done:
 *   - the 1200-baud touch: SET_LINE_CODING at 1200 baud, as the pico-sdk's stdio answers it, to BOOTSEL;
 *   - the reset interface's class requests, as picotool sends them: 0x01 to BOOTSEL, with wValue the interfaces to
 *     disable, and 0x02 to the normal boot.
 */
struct usbd_stats {
	uint32_t resets, setups, stalls;
	uint32_t configured_us;		/* when SET_CONFIGURATION came, from usbd_start(); 0 before */
	uint32_t opened_us;		/* when DTR was first set; 0 before */
	uint32_t baud;
};

void usbd_start(uint64_t chip_id);
void usbd_poll(void);
void usbd_tx(const char *buf, uint32_t len);	/* the log so far: the device keeps the pointer */
void usbd_disconnect(void);			/* the pull-up off; usbd_start() again to come back */
int usbd_open(void);				/* DTR is set */
const struct usbd_stats *usbd_stats(void);

/*
 * A gap before each SETUP is answered: the time between polls the device can afford, measured from the host's side
 * (the stub's step 2). 0 for none.
 */
void usbd_set_setup_gap(uint32_t us);

/*
 * The SETUPs since a gap was last set (setting none keeps the log), as the device saw them: when each came (from
 * usbd_start()), what it asked, and whether the next had come by the time the gap was over, the host having given up
 * on it. A superseded SETUP is not answered. The log keeps the first USBD_SETUP_LOG; count goes on.
 */
#define USBD_SETUP_LOG		64
struct usbd_setup_rec {
	uint32_t t_us;
	uint8_t type, request;
	uint16_t value, length;
	uint8_t superseded;
};

const struct usbd_setup_rec *usbd_setup_log(uint32_t *count);

void usbd_rx(const uint8_t *buf, uint32_t len);	/* the image's */

#endif
