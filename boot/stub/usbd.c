// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The stub's USB device (usbd.h) on the RP2350's controller, polled (12.7, rp2350.h). EP0 answers the standard,
 * class and vendor requests with usb_desc.c's replies; EP1 IN carries the log, EP2 OUT what the host writes, and EP3
 * IN, the notification endpoint, is never armed, so the host's polls of it get NAKs. Each endpoint has one buffer in
 * the DPRAM. The requests and their stages are USB 2.0's chapter 9 and CDC PSTN's 6.3; the line coding starts as
 * Linux's f_acm starts it, 9600 8N1.
 */
#include <stdbool.h>
#include <linux/usb/ch9.h>
#include <linux/usb/cdc.h>

#include "clocks.h"
#include "rom.h"
#include "rp2350.h"
#include "usb_desc.h"
#include "usbd.h"

#define REGS		USBCTRL_REGS_BASE
#define DPRAM		USBCTRL_DPRAM_BASE
#define DPRAM_BYTES	4096u
#define USBD_RESET_WAIT_US	1000u	/* a reset is done within a few cycles */
#define PKT		64u
#define EP1_IN_BUF	(USB_DPRAM_DATA_BUFFERS + 0 * PKT)
#define EP2_OUT_BUF	(USB_DPRAM_DATA_BUFFERS + 1 * PKT)
#define EP3_IN_BUF	(USB_DPRAM_DATA_BUFFERS + 2 * PKT)

/* picotool's requests to the reset interface (bRequest; picotool 2.1.1, the stub's plan, step 2) */
#define RESET_REQUEST_BOOTSEL	0x01
#define RESET_REQUEST_FLASH	0x02
#define TOUCH_BAUD		1200u

enum ep0_phase { EP0_IDLE, EP0_DATA_IN, EP0_STATUS_OUT, EP0_DATA_OUT, EP0_STATUS_IN };
enum then { THEN_NOTHING, THEN_ADDRESS, THEN_BOOTSEL, THEN_BOOT };

static struct {
	enum ep0_phase phase;
	enum then then;
	uint32_t then_arg;
	const uint8_t *in;
	uint32_t in_left;
	bool in_zlp, in_done;
	uint32_t pid0;
	struct usb_ctrlrequest out_req;
	uint8_t addr;
	bool configured, dtr, ep1_busy, ep1_zlp;
	uint32_t pid1, pid2, ep1_last;
	const char *tx;
	uint32_t tx_len, tx_sent;
	uint32_t gap_us, start_us;
	struct usb_cdc_line_coding coding;
	struct usbd_stats st;
} d;

/* outside d: usbd_start() clears d, and the log spans the reconnects of a gap trial */
static struct usbd_setup_rec setup_log[USBD_SETUP_LOG];
static uint32_t setup_count;

static void to_dpram(uint32_t off, const uint8_t *src, uint32_t n)
{
	volatile uint8_t *dst = (volatile uint8_t *)(DPRAM + off);

	while (n--)
		*dst++ = *src++;
}

static void from_dpram(void *to, uint32_t off, uint32_t n)
{
	const volatile uint8_t *src = (const volatile uint8_t *)(DPRAM + off);
	uint8_t *dst = to;

	while (n--)
		*dst++ = *src++;
}

/*
 * A buffer is handed to the controller by its control word's AVAILABLE bit, written after the rest of the word has
 * reached the DPRAM and some clk_usb cycles have passed (12.7.3.7.4): about 30 clk_sys cycles here, three of clk_usb.
 */
static void arm(uint32_t ctrl_off, uint32_t ctrl)
{
	writel(ctrl & ~USB_BUF_CTRL_AVAILABLE, DPRAM + ctrl_off);
	for (int i = 0; i < 12; i++)
		__asm__ volatile("nop");
	writel(ctrl | USB_BUF_CTRL_AVAILABLE, DPRAM + ctrl_off);
}

static uint32_t pid(uint32_t p)
{
	return p ? USB_BUF_CTRL_DATA1 : 0;
}

static void ep0_stall(void)
{
	writel(USB_EP_STALL_ARM_EP0_IN | USB_EP_STALL_ARM_EP0_OUT, REGS + USB_EP_STALL_ARM);
	writel(USB_BUF_CTRL_STALL, DPRAM + USB_DPRAM_EP0_IN_BUFFER_CONTROL);
	writel(USB_BUF_CTRL_STALL, DPRAM + USB_DPRAM_EP0_OUT_BUFFER_CONTROL);
	d.phase = EP0_IDLE;
	d.st.stalls++;
}

static void ep0_in_next(void)
{
	uint32_t n = d.in_left < PKT ? d.in_left : PKT;

	to_dpram(USB_DPRAM_EP0_BUFFER_0, d.in, n);
	d.in += n;
	d.in_left -= n;
	d.in_done = n < PKT || (!d.in_left && !d.in_zlp);
	arm(USB_DPRAM_EP0_IN_BUFFER_CONTROL, USB_BUF_CTRL_FULL | pid(d.pid0) | FIELD_PREP(USB_BUF_CTRL_LEN, n));
	d.pid0 ^= 1;
}

/* A data stage to the host: at most wLength bytes, a zero-length packet after a last full one that is short of it */
static void ep0_data_in(const void *data, uint32_t len, uint16_t wlength)
{
	d.in = data;
	d.in_left = len < wlength ? len : wlength;
	d.in_zlp = d.in_left < wlength && !(d.in_left % PKT);
	d.pid0 = 1;
	d.phase = EP0_DATA_IN;
	ep0_in_next();
}

static void ep0_status_in(void)
{
	d.phase = EP0_STATUS_IN;
	arm(USB_DPRAM_EP0_IN_BUFFER_CONTROL, USB_BUF_CTRL_FULL | USB_BUF_CTRL_DATA1);
}

static void ep0_data_out(void)
{
	d.phase = EP0_DATA_OUT;
	arm(USB_DPRAM_EP0_OUT_BUFFER_CONTROL, USB_BUF_CTRL_DATA1 | FIELD_PREP(USB_BUF_CTRL_LEN, PKT));
}

static void ep2_arm(void)
{
	arm(USB_DPRAM_EP2_OUT_BUFFER_CONTROL, pid(d.pid2) | FIELD_PREP(USB_BUF_CTRL_LEN, PKT));
}

static void configure(uint16_t value)
{
	const uint32_t on = USB_EP_CTRL_ENABLE | USB_EP_CTRL_IRQ_EVERY_BUFFER;

	if (value > 1) {
		ep0_stall();
		return;
	}
	d.configured = value;
	d.pid1 = d.pid2 = 0;
	d.ep1_busy = d.ep1_zlp = false;
	writel(value ? on | FIELD_PREP(USB_EP_CTRL_TYPE, USB_EP_CTRL_TYPE_BULK) | EP1_IN_BUF : 0,
	       DPRAM + USB_DPRAM_EP1_IN_CONTROL);
	writel(value ? on | FIELD_PREP(USB_EP_CTRL_TYPE, USB_EP_CTRL_TYPE_BULK) | EP2_OUT_BUF : 0,
	       DPRAM + USB_DPRAM_EP2_OUT_CONTROL);
	writel(value ? on | FIELD_PREP(USB_EP_CTRL_TYPE, USB_EP_CTRL_TYPE_INTERRUPT) | EP3_IN_BUF : 0,
	       DPRAM + USB_DPRAM_EP3_IN_CONTROL);
	if (value) {
		ep2_arm();
		if (!d.st.configured_us)
			d.st.configured_us = time_us() - d.start_us;
	}
	ep0_status_in();
}

static void standard(const struct usb_ctrlrequest *r)
{
	static const uint8_t zero[2];
	static uint8_t one;
	struct usb_desc_reply rep;

	switch (r->bRequest) {
	case USB_REQ_GET_DESCRIPTOR:
		rep = usb_desc_get(r->wValue, r->wIndex);
		if (!rep.data)
			break;
		ep0_data_in(rep.data, rep.len, r->wLength);
		return;
	case USB_REQ_SET_ADDRESS:
		d.addr = r->wValue & USB_ADDR_ENDP_ADDRESS;
		d.then = THEN_ADDRESS;
		ep0_status_in();
		return;
	case USB_REQ_SET_CONFIGURATION:
		configure(r->wValue);
		return;
	case USB_REQ_GET_CONFIGURATION:
		one = d.configured;
		ep0_data_in(&one, 1, r->wLength);
		return;
	case USB_REQ_GET_STATUS:
		ep0_data_in(zero, 2, r->wLength);	/* bus-powered, no remote wakeup, no halt */
		return;
	case USB_REQ_GET_INTERFACE:
		ep0_data_in(zero, 1, r->wLength);
		return;
	case USB_REQ_SET_INTERFACE:
		if (r->wValue)
			break;
		ep0_status_in();
		return;
	case USB_REQ_CLEAR_FEATURE:
		if ((r->bRequestType & USB_RECIP_MASK) == USB_RECIP_ENDPOINT && r->wValue == USB_ENDPOINT_HALT) {
			if (r->wIndex == USB_DESC_EP_IN)
				d.pid1 = 0;
			if (r->wIndex == USB_DESC_EP_OUT) {
				d.pid2 = 0;
				ep2_arm();
			}
		}
		ep0_status_in();
		return;
	case USB_REQ_SET_FEATURE:
		ep0_status_in();
		return;
	}
	ep0_stall();
}

static void class(const struct usb_ctrlrequest *r)
{
	if ((r->bRequestType & USB_RECIP_MASK) != USB_RECIP_INTERFACE)
		goto stall;
	if (r->wIndex == USB_DESC_IF_COMM) {
		switch (r->bRequest) {
		case USB_CDC_REQ_SET_LINE_CODING:
			d.out_req = *r;
			ep0_data_out();
			return;
		case USB_CDC_REQ_GET_LINE_CODING:
			ep0_data_in(&d.coding, sizeof(d.coding), r->wLength);
			return;
		case USB_CDC_REQ_SET_CONTROL_LINE_STATE:
			if ((r->wValue & 1) && !d.dtr) {
				d.tx_sent = 0;		/* each host that opens the port reads the log from its start */
				if (!d.st.opened_us)
					d.st.opened_us = time_us() - d.start_us;
			}
			d.dtr = r->wValue & 1;
			ep0_status_in();
			return;
		case USB_CDC_REQ_SEND_BREAK:
			ep0_status_in();
			return;
		}
	} else if (r->wIndex == USB_DESC_IF_RESET) {
		if (r->bRequest == RESET_REQUEST_BOOTSEL) {
			d.then = THEN_BOOTSEL;
			d.then_arg = r->wValue & (ROM_REBOOT_DISABLE_MSD_INTERFACE | ROM_REBOOT_DISABLE_PICOBOOT_INTERFACE);
			ep0_status_in();
			return;
		}
		if (r->bRequest == RESET_REQUEST_FLASH) {
			d.then = THEN_BOOT;
			ep0_status_in();
			return;
		}
	}
stall:
	ep0_stall();
}

static void setup(void)
{
	struct usb_ctrlrequest r;
	struct usb_desc_reply rep;

	from_dpram(&r, USB_DPRAM_SETUP_PACKET, sizeof(r));
	writel(USB_SIE_STATUS_SETUP_REC, REGS + USB_SIE_STATUS);
	/* a SETUP ends whatever control transfer came before it */
	writel(0, REGS + USB_EP_STALL_ARM);
	writel(0, DPRAM + USB_DPRAM_EP0_IN_BUFFER_CONTROL);
	writel(0, DPRAM + USB_DPRAM_EP0_OUT_BUFFER_CONTROL);
	writel(USB_BUFF_STATUS_EP0_IN | USB_BUFF_STATUS_EP0_OUT, REGS + USB_BUFF_STATUS);
	d.phase = EP0_IDLE;
	d.then = THEN_NOTHING;
	d.st.setups++;
	if (setup_count < USBD_SETUP_LOG)
		setup_log[setup_count] = (struct usbd_setup_rec){ .t_us = time_us() - d.start_us, .type = r.bRequestType,
			.request = r.bRequest, .value = r.wValue, .length = r.wLength };
	setup_count++;
	if (d.gap_us) {
		delay_us(d.gap_us);
		if (readl(REGS + USB_SIE_STATUS) & USB_SIE_STATUS_SETUP_REC) {
			if (setup_count <= USBD_SETUP_LOG)
				setup_log[setup_count - 1].superseded = 1;
			return;		/* the next SETUP is waiting: usbd_poll() takes it */
		}
	}

	switch (r.bRequestType & USB_TYPE_MASK) {
	case USB_TYPE_STANDARD:
		standard(&r);
		return;
	case USB_TYPE_CLASS:
		class(&r);
		return;
	case USB_TYPE_VENDOR:
		rep = usb_desc_vendor(r.bRequestType, r.bRequest, r.wValue, r.wIndex);
		if (rep.data) {
			ep0_data_in(rep.data, rep.len, r.wLength);
			return;
		}
		break;
	}
	ep0_stall();
}

static void then(void)
{
	switch (d.then) {
	case THEN_ADDRESS:
		writel(d.addr, REGS + USB_ADDR_ENDP);
		break;
	case THEN_BOOTSEL:
		rom_reboot(ROM_REBOOT_TYPE_BOOTSEL, d.then_arg);
		break;
	case THEN_BOOT:
		rom_reboot(ROM_REBOOT_TYPE_NORMAL, 0);
		break;
	case THEN_NOTHING:
		break;
	}
	d.then = THEN_NOTHING;
}

static void ep0_in_done(void)
{
	if (d.phase == EP0_DATA_IN) {
		if (!d.in_done) {
			ep0_in_next();
			return;
		}
		d.phase = EP0_STATUS_OUT;
		arm(USB_DPRAM_EP0_OUT_BUFFER_CONTROL, USB_BUF_CTRL_DATA1 | FIELD_PREP(USB_BUF_CTRL_LEN, PKT));
	} else if (d.phase == EP0_STATUS_IN) {
		d.phase = EP0_IDLE;
		then();
	}
}

static void ep0_out_done(void)
{
	uint32_t len = FIELD_GET(USB_BUF_CTRL_LEN, readl(DPRAM + USB_DPRAM_EP0_OUT_BUFFER_CONTROL));

	if (d.phase == EP0_STATUS_OUT) {
		d.phase = EP0_IDLE;
		return;
	}
	if (d.phase != EP0_DATA_OUT)
		return;
	if (d.out_req.bRequest == USB_CDC_REQ_SET_LINE_CODING && len >= sizeof(d.coding)) {
		from_dpram(&d.coding, USB_DPRAM_EP0_BUFFER_0, sizeof(d.coding));
		d.st.baud = d.coding.dwDTERate;
		if (d.st.baud == TOUCH_BAUD)
			d.then = THEN_BOOTSEL;
	}
	ep0_status_in();
}

static void ep1_kick(void)
{
	uint32_t n;

	if (!d.configured || !d.dtr || d.ep1_busy)
		return;
	n = d.tx_len - d.tx_sent;
	if (!n && !d.ep1_zlp)
		return;
	if (n > PKT)
		n = PKT;
	to_dpram(EP1_IN_BUF, (const uint8_t *)d.tx + d.tx_sent, n);
	arm(USB_DPRAM_EP1_IN_BUFFER_CONTROL, USB_BUF_CTRL_FULL | pid(d.pid1) | FIELD_PREP(USB_BUF_CTRL_LEN, n));
	d.pid1 ^= 1;
	d.tx_sent += n;
	d.ep1_last = n;
	d.ep1_busy = true;
	d.ep1_zlp = false;
}

static void ep1_done(void)
{
	d.ep1_busy = false;
	/* a full packet with nothing behind it ends with a zero-length one, so the host's read completes */
	d.ep1_zlp = d.ep1_last == PKT && d.tx_sent == d.tx_len;
}

static void ep2_done(void)
{
	uint8_t buf[PKT];
	uint32_t len = FIELD_GET(USB_BUF_CTRL_LEN, readl(DPRAM + USB_DPRAM_EP2_OUT_BUFFER_CONTROL));

	if (len > PKT)
		len = PKT;
	from_dpram(buf, EP2_OUT_BUF, len);
	d.pid2 ^= 1;
	ep2_arm();
	usbd_rx(buf, len);
}

static void bus_reset(void)
{
	writel(USB_SIE_STATUS_BUS_RESET, REGS + USB_SIE_STATUS);
	writel(0, REGS + USB_ADDR_ENDP);
	d.addr = 0;
	d.configured = d.dtr = d.ep1_busy = d.ep1_zlp = false;
	writel(0, DPRAM + USB_DPRAM_EP1_IN_CONTROL);
	writel(0, DPRAM + USB_DPRAM_EP2_OUT_CONTROL);
	writel(0, DPRAM + USB_DPRAM_EP3_IN_CONTROL);
	writel(0, DPRAM + USB_DPRAM_EP0_IN_BUFFER_CONTROL);
	writel(0, DPRAM + USB_DPRAM_EP0_OUT_BUFFER_CONTROL);
	writel(0xffffffff, REGS + USB_BUFF_STATUS);
	d.phase = EP0_IDLE;
	d.then = THEN_NOTHING;
	d.st.resets++;
}

void usbd_poll(void)
{
	uint32_t sie = readl(REGS + USB_SIE_STATUS), buff;

	if (sie & USB_SIE_STATUS_BUS_RESET)
		bus_reset();
	/* completions before a new SETUP: they belong to the transfer it ends */
	buff = readl(REGS + USB_BUFF_STATUS);
	if (buff) {
		writel(buff, REGS + USB_BUFF_STATUS);
		if (buff & USB_BUFF_STATUS_EP0_IN)
			ep0_in_done();
		if (buff & USB_BUFF_STATUS_EP0_OUT)
			ep0_out_done();
		if (buff & USB_BUFF_STATUS_EP1_IN)
			ep1_done();
		if (buff & USB_BUFF_STATUS_EP2_OUT)
			ep2_done();
	}
	if (sie & USB_SIE_STATUS_SETUP_REC)
		setup();
	ep1_kick();
}

void usbd_start(uint64_t chip_id)
{
	uint32_t gap = d.gap_us, i, t0;

	reg_set(RESETS_BASE + RESETS_RESET, RESETS_RESET_USBCTRL);
	reg_clr(RESETS_BASE + RESETS_RESET, RESETS_RESET_USBCTRL);
	t0 = time_us();

	while (!(readl(RESETS_BASE + RESETS_RESET_DONE) & RESETS_RESET_USBCTRL))
		if (time_us() - t0 >= USBD_RESET_WAIT_US)
			break;	/* bounded: the boot goes on */
	for (i = 0; i < DPRAM_BYTES; i += 4)
		writel(0, DPRAM + i);
	d = (__typeof__(d)){ .gap_us = gap, .tx = d.tx, .tx_len = d.tx_len };
	d.coding = (struct usb_cdc_line_coding){ .dwDTERate = 9600, .bDataBits = 8 };
	d.start_us = time_us();
	usb_desc_init(chip_id);
	writel(USB_USB_MUXING_TO_PHY | USB_USB_MUXING_SOFTCON, REGS + USB_USB_MUXING);
	writel(USB_USB_PWR_VBUS_DETECT | USB_USB_PWR_VBUS_DETECT_OVERRIDE_EN, REGS + USB_USB_PWR);
	writel(USB_MAIN_CTRL_CONTROLLER_EN, REGS + USB_MAIN_CTRL);	/* PHY_ISO cleared in the same write */
	writel(USB_SIE_CTRL_EP0_INT_1BUF, REGS + USB_SIE_CTRL);
	reg_set(REGS + USB_SIE_CTRL, USB_SIE_CTRL_PULLUP_EN);
}

void usbd_disconnect(void)
{
	reg_clr(REGS + USB_SIE_CTRL, USB_SIE_CTRL_PULLUP_EN);
	d.configured = d.dtr = false;
}

void usbd_tx(const char *buf, uint32_t len)
{
	d.tx = buf;
	d.tx_len = len;
}

int usbd_open(void)
{
	return d.configured && d.dtr;
}

const struct usbd_stats *usbd_stats(void)
{
	return &d.st;
}

void usbd_set_setup_gap(uint32_t us)
{
	d.gap_us = us;
	if (us)
		setup_count = 0;	/* a new trial's log; ending one keeps it */
}

const struct usbd_setup_rec *usbd_setup_log(uint32_t *count)
{
	*count = setup_count;
	return setup_log;
}
