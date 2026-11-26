// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Host tests: hub descriptor and port status decoding, the class request bytes. */
#include <stdio.h>
#include <string.h>
#include "fruitjam_usb_hub.h"

static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_hub_descriptor(void)
{
	/* A CH334F-shaped descriptor: 4 ports, 0x00a9 characteristics, 50 x 2 ms power-good. */
	const u8 d[] = { 0x09, 0x29, 0x04, 0xa9, 0x00, 0x32, 0x64, 0x00, 0xff };
	struct fj_usb_hub_info info;

	CHECK(fj_usb_hub_parse(d, sizeof(d), &info), "parses");
	CHECK(info.ports == 4 && info.pwr_on_ms == 100 && info.characteristics == 0x00a9,
	      "ports %u pwr %u ms chars %04x", info.ports, info.pwr_on_ms, info.characteristics);
	CHECK(!fj_usb_hub_parse(d, 6, &info), "too short refused");
	{
		u8 bad[9];

		memcpy(bad, d, 9); bad[1] = 0x02;
		CHECK(!fj_usb_hub_parse(bad, 9, &info), "wrong type refused");
		memcpy(bad, d, 9); bad[2] = 0;
		CHECK(!fj_usb_hub_parse(bad, 9, &info), "zero ports refused");
		memcpy(bad, d, 9); bad[2] = 8;
		CHECK(!fj_usb_hub_parse(bad, 9, &info), "more ports than we track refused");
	}
}

static void test_requests(void)
{
	u8 s[8];
	const u8 hub_desc[8] = { 0xa0, 0x06, 0x00, 0x29, 0x00, 0x00, 0x0f, 0x00 };
	const u8 power_p1[8] = { 0x23, 0x03, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00 };
	const u8 reset_p2[8] = { 0x23, 0x03, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00 };
	const u8 clear_creset_p2[8] = { 0x23, 0x01, 0x14, 0x00, 0x02, 0x00, 0x00, 0x00 };
	const u8 status_p3[8] = { 0xa3, 0x00, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00 };

	fj_usb_hub_req_desc(s, 15);
	CHECK(!memcmp(s, hub_desc, 8), "GET_HUB_DESCRIPTOR bytes");
	fj_usb_hub_req_port_feature(s, true, FJ_USB_PORT_POWER, 1);
	CHECK(!memcmp(s, power_p1, 8), "SET_PORT_FEATURE(POWER, 1) bytes");
	fj_usb_hub_req_port_feature(s, true, FJ_USB_PORT_RESET, 2);
	CHECK(!memcmp(s, reset_p2, 8), "SET_PORT_FEATURE(RESET, 2) bytes");
	fj_usb_hub_req_port_feature(s, false, FJ_USB_C_PORT_RESET, 2);
	CHECK(!memcmp(s, clear_creset_p2, 8), "CLEAR_PORT_FEATURE(C_PORT_RESET, 2) bytes");
	fj_usb_hub_req_port_status(s, 3);
	CHECK(!memcmp(s, status_p3, 8), "GET_PORT_STATUS(3) bytes");
}

static void test_port_status_bits(void)
{
	u16 st = 0x0303;	/* connected, enabled, powered, low speed */

	CHECK((st & FJ_USB_PS_CONNECTION) && (st & FJ_USB_PS_ENABLE) && (st & FJ_USB_PS_POWER) && (st & FJ_USB_PS_LOW_SPEED),
	      "status 0x0303 decodes as connected, enabled, powered, low speed");
	CHECK(!(0x0101 & FJ_USB_PS_LOW_SPEED), "0x0101 is full speed");
	CHECK((0x0010 & FJ_USB_PC_RESET) && !(0x0001 & FJ_USB_PC_RESET), "C_PORT_RESET is bit 4 of wPortChange");
}

int main(void)
{
	test_hub_descriptor();
	test_requests();
	test_port_status_bits();
	printf("test_hub: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
