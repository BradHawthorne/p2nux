// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The stub's USB descriptors (usb_desc.h), declared the way a Linux gadget declares its own: with Linux's structs and
 * constants from its uapi headers (linux/usb/ch9.h, linux/usb/cdc.h, and linux/usb/functionfs.h for the Microsoft OS
 * descriptors' sections), gathered into the configuration by length as the gadget core's usb_descriptor_fillbuf()
 * does (drivers/usb/gadget/config.c). The Microsoft OS replies are version 1.0 as Linux's composite.c serves it, the
 * only version Linux serves. Files are cited from Linux 7.3.4.
 */
#include <stddef.h>
#include <linux/usb/ch9.h>
#include <linux/usb/cdc.h>
#include <linux/usb/functionfs.h>

#include "usb_desc.h"

#define LE16(v)		(uint8_t)(v), (uint8_t)((v) >> 8)
#define LE32(v)		LE16(v), LE16((v) >> 16)

enum {
	STR_LANGUAGES,
	STR_MANUFACTURER,
	STR_PRODUCT,
	STR_SERIAL,	/* 3, as the boot ROM's (Table 470) and the id Linux's composite.c gives USB_GADGET_SERIAL_IDX */
	STR_ACM_CTRL,
	STR_ACM_DATA,
	STR_ACM_IAD,
	STR_RESET,
	STR_COUNT,
};

/*
 * bcdUSB 2.00: composite.c reports 2.01 only for a full-speed gadget with a BOS to offer (LPM or WebUSB), and 2.00
 * otherwise, as Linux's gadget on this board does (measured 2026-11-02). A host asks for a BOS from 2.01 on
 * (drivers/usb/core/hub.c), so this device has none. The revision is the stub's own because Windows remembers, per
 * vendor, product and revision, whether a device answered its first request for string 0xEE (Microsoft: "Microsoft OS
 * Descriptors for USB Devices"), and pico-sdk devices share this vendor and product at revision 1.00.
 */
static struct usb_device_descriptor device = {
	.bLength		= USB_DT_DEVICE_SIZE,
	.bDescriptorType	= USB_DT_DEVICE,
	.bcdUSB			= __cpu_to_le16(0x0200),
	.bDeviceClass		= USB_CLASS_MISC,	/* with subclass 2, protocol 1: functions grouped by an IAD */
	.bDeviceSubClass	= 0x02,
	.bDeviceProtocol	= 0x01,
	.bMaxPacketSize0	= 64,
	.idVendor		= __cpu_to_le16(USB_DESC_VID),
	.idProduct		= __cpu_to_le16(USB_DESC_PID),
	.bcdDevice		= __cpu_to_le16(USB_DESC_BCD_DEVICE),
	.iManufacturer		= STR_MANUFACTURER,
	.iProduct		= STR_PRODUCT,
	.iSerialNumber		= 0,		/* STR_SERIAL once usb_desc_init() has the chip's ID */
	.bNumConfigurations	= 1,
};

/* wTotalLength is set when the configuration is gathered */
static const struct usb_config_descriptor config = {
	.bLength		= USB_DT_CONFIG_SIZE,
	.bDescriptorType	= USB_DT_CONFIG,
	.bNumInterfaces		= 3,
	.bConfigurationValue	= 1,
	.bmAttributes		= USB_CONFIG_ATT_ONE,	/* powered by the bus, no remote wakeup */
	.bMaxPower		= 250,	/* in 2 mA units: 500 mA, USB 2.0's most; the board's draw is still unmeasured */
};

/* Interfaces 0 and 1: f_acm.c's descriptors, with the protocol and endpoints it takes at bind on this board */
static const struct usb_interface_assoc_descriptor acm_iad = {
	.bLength		= sizeof(acm_iad),
	.bDescriptorType	= USB_DT_INTERFACE_ASSOCIATION,
	.bFirstInterface	= USB_DESC_IF_COMM,
	.bInterfaceCount	= 2,
	.bFunctionClass		= USB_CLASS_COMM,
	.bFunctionSubClass	= USB_CDC_SUBCLASS_ACM,
	.bFunctionProtocol	= USB_CDC_ACM_PROTO_AT_V25TER,
	.iFunction		= STR_ACM_IAD,
};

static const struct usb_interface_descriptor acm_control = {
	.bLength		= USB_DT_INTERFACE_SIZE,
	.bDescriptorType	= USB_DT_INTERFACE,
	.bInterfaceNumber	= USB_DESC_IF_COMM,
	.bNumEndpoints		= 1,
	.bInterfaceClass	= USB_CLASS_COMM,
	.bInterfaceSubClass	= USB_CDC_SUBCLASS_ACM,
	.bInterfaceProtocol	= USB_CDC_ACM_PROTO_AT_V25TER,
	.iInterface		= STR_ACM_CTRL,
};

static const struct usb_cdc_header_desc acm_header = {
	.bLength		= sizeof(acm_header),
	.bDescriptorType	= USB_DT_CS_INTERFACE,
	.bDescriptorSubType	= USB_CDC_HEADER_TYPE,
	.bcdCDC			= __cpu_to_le16(0x0110),
};

static const struct usb_cdc_call_mgmt_descriptor acm_call_mgmt = {
	.bLength		= sizeof(acm_call_mgmt),
	.bDescriptorType	= USB_DT_CS_INTERFACE,
	.bDescriptorSubType	= USB_CDC_CALL_MANAGEMENT_TYPE,
	.bmCapabilities		= 0,
	.bDataInterface		= USB_DESC_IF_DATA,
};

static const struct usb_cdc_acm_descriptor acm_descriptor = {
	.bLength		= sizeof(acm_descriptor),
	.bDescriptorType	= USB_DT_CS_INTERFACE,
	.bDescriptorSubType	= USB_CDC_ACM_TYPE,
	.bmCapabilities		= USB_CDC_CAP_LINE,
};

static const struct usb_cdc_union_desc acm_union = {
	.bLength		= sizeof(acm_union),
	.bDescriptorType	= USB_DT_CS_INTERFACE,
	.bDescriptorSubType	= USB_CDC_UNION_TYPE,
	.bMasterInterface0	= USB_DESC_IF_COMM,
	.bSlaveInterface0	= USB_DESC_IF_DATA,
};

static const struct usb_endpoint_descriptor acm_notify = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DESC_EP_NOTIFY,
	.bmAttributes		= USB_ENDPOINT_XFER_INT,
	.wMaxPacketSize		= __cpu_to_le16(10),	/* f_acm's GS_NOTIFY_MAXPACKET: a notification and 2 bytes */
	.bInterval		= 32,			/* f_acm's GS_NOTIFY_INTERVAL_MS */
};

static const struct usb_interface_descriptor acm_data = {
	.bLength		= USB_DT_INTERFACE_SIZE,
	.bDescriptorType	= USB_DT_INTERFACE,
	.bInterfaceNumber	= USB_DESC_IF_DATA,
	.bNumEndpoints		= 2,
	.bInterfaceClass	= USB_CLASS_CDC_DATA,
	.iInterface		= STR_ACM_DATA,
};

static const struct usb_endpoint_descriptor acm_in = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DESC_EP_IN,
	.bmAttributes		= USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize		= __cpu_to_le16(64),
};

static const struct usb_endpoint_descriptor acm_out = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DESC_EP_OUT,
	.bmAttributes		= USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize		= __cpu_to_le16(64),
};

/* Interface 2: the class, subclass and protocol picotool matches; its requests arrive on endpoint 0 */
static const struct usb_interface_descriptor reset_interface = {
	.bLength		= USB_DT_INTERFACE_SIZE,
	.bDescriptorType	= USB_DT_INTERFACE,
	.bInterfaceNumber	= USB_DESC_IF_RESET,
	.bNumEndpoints		= 0,
	.bInterfaceClass	= USB_CLASS_VENDOR_SPEC,
	.bInterfaceSubClass	= 0,
	.bInterfaceProtocol	= 1,
	.iInterface		= STR_RESET,
};

static const void *const configuration[] = {
	&config, &acm_iad, &acm_control, &acm_header, &acm_call_mgmt, &acm_descriptor, &acm_union, &acm_notify,
	&acm_data, &acm_in, &acm_out, &reset_interface, NULL,
};

enum {
	CONFIG_LEN = USB_DT_CONFIG_SIZE + sizeof(struct usb_interface_assoc_descriptor) + 3 * USB_DT_INTERFACE_SIZE +
		     sizeof(struct usb_cdc_header_desc) + sizeof(struct usb_cdc_call_mgmt_descriptor) +
		     sizeof(struct usb_cdc_acm_descriptor) + sizeof(struct usb_cdc_union_desc) + 3 * USB_DT_ENDPOINT_SIZE,
};

static uint8_t config_buf[CONFIG_LEN];

/*
 * The serial is the chip's ID as the boot ROM gives it in BOOTSEL: "uppercase hex string of the device_id" (5.7.2), so
 * picotool finds the same board again after it reboots it (the owner's decision, 2026-11-02). Which half of the ID
 * comes first is a hypothesis: step 2 compares it with the ROM's own string.
 */
static char serial[17];

static const char *const strings[STR_COUNT] = {
	[STR_MANUFACTURER]	= "p2nux",
	[STR_PRODUCT]		= "Fruit Jam boot",
	[STR_SERIAL]		= serial,
	[STR_ACM_CTRL]		= "CDC Abstract Control Model (ACM)",	/* f_acm.c's three strings */
	[STR_ACM_DATA]		= "CDC ACM Data",
	[STR_ACM_IAD]		= "CDC Serial",
	[STR_RESET]		= "Reset",
};

static const uint8_t languages[4] = { 4, USB_DT_STRING, LE16(0x0409) };	/* English (United States) */
static uint8_t string_buf[2 + 2 * 32];	/* the longest string, f_acm's first, has 32 characters */

/*
 * Microsoft OS 1.0, as composite.c serves it: it asks Windows to bind WinUSB to the reset interface and register its
 * interface GUID, without a driver install, from Windows 8 on (Microsoft: "WinUSB Device"). Microsoft's open
 * specification [MS-XUSBI] gives the OS string's layout too. The vendor code is ours to choose: picotool's requests to
 * the reset interface are class requests (bmRequestType 0x21, its reboot_device()), never the vendor ones answered
 * here.
 */
#define OS_STRING_IDX	0xee

struct os_string {			/* composite.c's struct usb_os_string */
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t qwSignature[7];	/* the signature Windows checks for */
	uint8_t bMS_VendorCode;
	uint8_t bPad;
} __attribute__((packed));

static const struct os_string os_string = {
	sizeof(struct os_string), USB_DT_STRING, { 'M', 'S', 'F', 'T', '1', '0', '0' }, USB_DESC_MS_VENDOR_CODE, 0,
};

/*
 * The extended compat ID: the 16-byte header composite.c's request handler fills (dwLength, bcdVersion, wIndex,
 * bCount), then one section as fill_ext_compat() writes it, the layout Linux's uapi declares for FunctionFS
 */
static const struct {
	uint8_t header[16];
	struct usb_ext_compat_desc function;
} __attribute__((packed)) ext_compat = {
	.header		= { LE32(sizeof(ext_compat)), LE16(0x0100), LE16(4), 1 },
	.function	= {
		.bFirstInterfaceNumber	= USB_DESC_IF_RESET,
		.Reserved1		= 0x01,		/* as fill_ext_compat() writes it */
		.CompatibleID		= "WINUSB",
	},
};

/* The reset interface's own device interface GUID, made for it (a random version 4 UUID) */
#define RESET_INTERFACE_GUID	u"{6BD6F4B8-0309-4101-84CD-E30531F9B9EB}"
#define PROPERTY_NAME		u"DeviceInterfaceGUID"
#define REG_SZ			1	/* u_os_desc.h's USB_EXT_PROP_UNICODE */

/*
 * The extended properties: the 10-byte header the request handler fills (dwLength, bcdVersion, wIndex, wCount), then
 * one property as fill_ext_prop() writes it, its head the layout Linux's uapi declares for FunctionFS
 */
struct ext_prop {
	uint8_t header[10];
	struct usb_ext_prop_desc prop;
	uint16_t bPropertyName[sizeof(PROPERTY_NAME) / 2];
	__le32 dwPropertyDataLength;
	uint16_t bPropertyData[sizeof(RESET_INTERFACE_GUID) / 2];
} __attribute__((packed));

static const struct ext_prop ext_prop = {
	.header			= { LE32(sizeof(struct ext_prop)), LE16(0x0100), LE16(5), LE16(1) },
	.prop			= {
		.dwSize			= __cpu_to_le32(sizeof(struct ext_prop) - 10),
		.dwPropertyDataType	= __cpu_to_le32(REG_SZ),
		.wPropertyNameLength	= __cpu_to_le16(sizeof(PROPERTY_NAME)),
	},
	.bPropertyName		= PROPERTY_NAME,
	.dwPropertyDataLength	= __cpu_to_le32(sizeof(RESET_INTERFACE_GUID)),
	.bPropertyData		= RESET_INTERFACE_GUID,
};

/* An interface without properties gets the header alone, as len_ext_prop() and count_ext_prop() give it */
static const uint8_t ext_prop_none[10] = { LE32(10), LE16(0x0100), LE16(5), LE16(0) };

static struct usb_desc_reply reply(const void *data, unsigned int len)
{
	return (struct usb_desc_reply){ data, (uint16_t)len };
}

void usb_desc_init(uint64_t chip_id)
{
	uint8_t *p = config_buf;

	if (chip_id != USB_DESC_NO_CHIP_ID) {
		for (int i = 0; i < 16; i++)
			serial[i] = "0123456789ABCDEF"[(chip_id >> (60 - 4 * i)) & 0xf];
		device.iSerialNumber = STR_SERIAL;
	}

	for (const void *const *d = configuration; *d; d++) {
		const uint8_t *s = *d;

		for (unsigned int i = 0; i < s[0] && p < config_buf + sizeof(config_buf); i++)
			*p++ = s[i];
	}
	config_buf[2] = (uint8_t)(p - config_buf);		/* wTotalLength */
	config_buf[3] = (uint8_t)((p - config_buf) >> 8);
}

static struct usb_desc_reply string(uint8_t index, uint16_t language)
{
	const char *s;
	unsigned int n = 0;

	if (index == OS_STRING_IDX && language == 0)	/* composite.c answers 0xee only for language 0 */
		return reply(&os_string, sizeof(os_string));
	if (index == STR_LANGUAGES)
		return reply(languages, sizeof(languages));
	if (index >= STR_COUNT || (index == STR_SERIAL && !device.iSerialNumber))
		return reply(NULL, 0);
	s = strings[index];
	for (; s[n] && n < 32; n++) {
		string_buf[2 + 2 * n] = (uint8_t)s[n];
		string_buf[3 + 2 * n] = 0;
	}
	string_buf[0] = (uint8_t)(2 + 2 * n);
	string_buf[1] = USB_DT_STRING;
	return reply(string_buf, string_buf[0]);
}

struct usb_desc_reply usb_desc_get(uint16_t wValue, uint16_t wIndex)
{
	switch (wValue >> 8) {
	case USB_DT_DEVICE:
		return reply(&device, sizeof(device));
	case USB_DT_CONFIG:
		if ((wValue & 0xff) == 0)
			return reply(config_buf, sizeof(config_buf));
		break;
	case USB_DT_STRING:
		return string((uint8_t)wValue, wIndex);
	}
	/* the device qualifier among them: a full-speed device has none (USB 2.0, 9.6.2); and the BOS (above) */
	return reply(NULL, 0);
}

struct usb_desc_reply usb_desc_vendor(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue, uint16_t wIndex)
{
	if ((bmRequestType & (USB_DIR_IN | USB_TYPE_MASK)) != (USB_DIR_IN | USB_TYPE_VENDOR) ||
	    bRequest != USB_DESC_MS_VENDOR_CODE)
		return reply(NULL, 0);

	switch (bmRequestType & USB_RECIP_MASK) {
	case USB_RECIP_DEVICE:
		/*
		 * wValue's low byte is the interface and its high byte a page, the order a USB analyzer saw from Windows,
		 * against Microsoft's documentation (composite.c's comment); every answer here is on page 0
		 */
		if (wIndex == 4 && !(wValue >> 8))
			return reply(&ext_compat, sizeof(ext_compat));
		break;
	case USB_RECIP_INTERFACE:
		if (wIndex != 5 || (wValue >> 8))
			break;
		if ((wValue & 0xff) == USB_DESC_IF_RESET)
			return reply(&ext_prop, sizeof(ext_prop));
		if ((wValue & 0xff) < USB_DESC_IF_RESET)
			return reply(ext_prop_none, sizeof(ext_prop_none));
		break;
	}
	return reply(NULL, 0);
}
