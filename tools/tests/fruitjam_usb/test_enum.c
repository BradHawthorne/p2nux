/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Host test: the configuration walker finds a boot keyboard's interface and endpoint. */
#include <stdio.h>
#include "fruitjam_usb_enum.h"

int main(void)
{
	static const u8 cfg[] = {
		9, 2, 34, 0, 1, 1, 0, 0x80, 50,
		9, 4, 0, 0, 1, 3, 1, 1, 0,
		9, 0x21, 0x11, 0x01, 0, 1, 0x22, 0x41, 0,
		7, 5, 0x81, 3, 8, 0, 10,
	};
	struct fj_usb_boot_iface ifs[2];
	unsigned n = fj_usb_enum_find_boot(cfg, sizeof cfg, ifs, 2);
	int fail = 0;

	if (n != 1)
		fail++;
	if (!fail && (ifs[0].protocol != 1 || ifs[0].ep_addr != 0x81 ||
		      ifs[0].ep_size != 8))
		fail++;
	printf("test_enum: %s found=%u proto=%u ep=%02x\n",
	       fail ? "FAIL" : "PASS", n,
	       n ? ifs[0].protocol : 0, n ? ifs[0].ep_addr : 0);
	return fail ? 1 : 0;
}
