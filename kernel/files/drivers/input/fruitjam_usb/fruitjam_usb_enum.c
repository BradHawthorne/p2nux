// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Walk a USB config descriptor for HID boot-protocol interfaces. Pure C,
 * host-tested.
 */
#ifdef __KERNEL__
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/module.h>
#else
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef uint8_t u8;
#endif
#include "fruitjam_usb_enum.h"

unsigned int fj_usb_enum_find_boot(const u8 *cfg, size_t len,
			       struct fj_usb_boot_iface *out, unsigned int max)
{
	unsigned int found = 0;
	struct fj_usb_boot_iface pending;
	bool have = false;
	size_t i = 0;

	while (i + 2 <= len) {
		u8 dlen = cfg[i];
		u8 dtype = cfg[i + 1];

		if (dlen < 2 || i + dlen > len)
			break;

		if (dtype == FJ_USB_DESC_INTERFACE && dlen >= 9) {
			u8 iclass = cfg[i + 5];
			u8 isub = cfg[i + 6];
			u8 iproto = cfg[i + 7];

			have = false;
			if (iclass == FJ_USB_CLASS_HID &&
			    isub == FJ_USB_SUBCLASS_BOOT &&
			    (iproto == FJ_USB_PROTO_KEYBOARD ||
			     iproto == FJ_USB_PROTO_MOUSE)) {
				pending.interface = cfg[i + 2];
				pending.protocol = iproto;
				pending.ep_addr = 0;
				pending.ep_size = 0;
				pending.interval = 10;
				have = true;
			}
		} else if (dtype == FJ_USB_DESC_ENDPOINT && dlen >= 7 && have) {
			u8 addr = cfg[i + 2];
			u8 attr = cfg[i + 3];

			if ((attr & 3u) == 3u && (addr & 0x80u) && found < max) {
				pending.ep_addr = addr;
				/* wMaxPacketSize low byte as the device gives it, bounded to the full-speed interrupt maximum */
				pending.ep_size = cfg[i + 4] > 64 ? 64 : cfg[i + 4];
				pending.interval = cfg[i + 6];
				out[found++] = pending;
				have = false;
			}
		}
		i += dlen;
	}
	return found;
}
#ifdef __KERNEL__
EXPORT_SYMBOL_GPL(fj_usb_enum_find_boot);
#endif
