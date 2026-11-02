// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Bradley Hawthorne
/*
 * Fruit Jam / RP2350B USB Device Controller — EP0 + bulk + INT.
 *
 * Fruit Jam / RP2350 only. The DPRAM is laid out as the RP2350 datasheet's device-mode
 * table has it (12.7.3.7.2, "DPSRAM layout"). No printk on probe path.
 */
#define pr_fmt(fmt) "udc-rp2350: " fmt

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/interrupt.h>
#include <linux/spinlock.h>
#include <linux/usb/gadget.h>
#include <linux/usb/ch9.h>
#include <linux/delay.h>
#include <linux/string.h>

#include <linux/reboot.h>
#include <linux/syscalls.h>
#include <linux/unaligned.h>
#include <linux/usb/cdc.h>
#include <linux/workqueue.h>

#include "rp2350_udc_dbuf.h"
#if defined(CONFIG_FRUITJAM_DEV) && defined(CONFIG_PROC_FS)
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#endif

#define DRV_NAME		"udc-rp2350"
#define RP2350_UDC_GADGET_NAME	"fruitjam-usbd"	/* the gadget's name as userspace sees it */

/* USBCTRL regs */
#define USB_ADDR_ENDP		0x00
#define USB_MAIN_CTRL		0x40
#define USB_SIE_CTRL		0x4c
#define USB_SIE_STATUS		0x50
#define USB_BUFF_STATUS		0x58
#define USB_EP_ABORT		0x60
#define USB_EP_ABORT_DONE		0x64
#define USB_EP_STALL_ARM		0x68
#define USB_INTE		0x90
#define USB_INTF		0x94
#define USB_INTS		0x98
#define USB_LINESTATE_TUNING	0x88
#define USB_DEV_BUFF_CONTROL_DOUBLE_READ_FIX	BIT(3)

#define USB_MAIN_CTRL_CONTROLLER_EN	BIT(0)
#define USB_SIE_CTRL_PULLUP_EN		BIT(16)
#define USB_SIE_CTRL_EP0_INT_1BUF	BIT(29)
#define USB_SIE_STATUS_BUS_RESET	BIT(19)
#define USB_SIE_STATUS_SETUP_REC	BIT(17)

#define USB_INTS_BUFF_STATUS		BIT(4)
#define USB_INTS_BUS_RESET		BIT(12)
#define USB_INTS_SETUP_REQ		BIT(16)

/* DPRAM offsets, device mode (datasheet 12.7.3.7.2) */
#define DPRAM_SETUP			0x00
#define DPRAM_EP_CTRL_BASE		0x08	/* ep1..15 in/out */
#define DPRAM_EP_BUF_CTRL_BASE		0x80	/* ep0..15 in/out */
#define DPRAM_EP0_BUF_A			0x100
#define DPRAM_EPX_DATA			0x180
/*
 * The device's part of the 4 KiB DPRAM: its endpoints end at 0x2c0 (the bulk pairs and the interrupt buffer,
 * rp2350_udc_dbuf.h's UDC_DBUF_*). Above
 * it is staging for the USB host's DMA words (the USB host driver's DPRAM staging),
 * so the device zeroes and uses only this kilobyte.
 */
#define DPRAM_DEVICE_BYTES		0x400
#define USB_BUFF_CPU_SHOULD_HANDLE	0x5c
/* Buffer control (datasheet 12.7.3.7.4): buffer 0's half; buffer 1 has the high half. */
#define BUF_CTRL_FULL			BIT(15)	/* IN: we filled it; OUT: the controller did */
#define BUF_CTRL_LAST			BIT(14)	/* the transfer's last buffer */
#define BUF_CTRL_DATA1			BIT(13)	/* the packet's PID is DATA1, else DATA0 */
#define BUF_CTRL_RESET_SEL		BIT(12)	/* the next buffer is buffer 0 */
#define BUF_CTRL_STALL			BIT(11)
#define BUF_CTRL_AVAILABLE		BIT(10)	/* the controller's to use until it clears this */
#define BUF_CTRL_LEN			GENMASK(9, 0)
/* Endpoint control (datasheet 12.7.3.7.3); EP0 has none: SIE_CTRL enables its interrupts. */
#define EP_CTRL_ENABLE			BIT(31)
#define EP_CTRL_DOUBLE_BUFFERED		BIT(30)
#define EP_CTRL_IRQ_EVERY_BUFFER	BIT(29)
#define EP_CTRL_TYPE_BULK		(2u << 26)

#define EP0_MAX			64
#define BULK_MAX		64
#define RP2350_INT_MPS		10 /* f_acm: CDC notification header + u16 state */

/* usb_request.list belongs to the gadget function, including while queued. */
struct rp2350_request {
	struct usb_request req;
	struct list_head queue;
};

struct rp2350_ep {
	struct usb_ep		ep;
	struct rp2350_udc	*udc;
	struct list_head	queue;
	unsigned int		hw_ep;	/* 0..15 */
	bool			is_in;
	u8			next_pid; /* 0=DATA0, 1=DATA1 */
	u16			dpram_off; /* data buffer offset in DPRAM */
	bool			active;
	bool			halted;
	bool			stopped;
	bool			zlp_sent;
	/*
	 * The bulk endpoints double-buffered (rp2350_udc_dbuf.h). armed: the halves the controller owns; held: OUT halves
	 * received with no request to take them; arm_half: the half the next arm fills (the controller's selector
	 * order); take_half: the next OUT half in arrival order; in_flight: IN bytes armed, not yet acknowledged.
	 */
	bool			dbuf;
	u8			armed, held, arm_half, take_half, done_half;
	u16			half_len[2];
	u32			in_flight;
};

enum rp2350_ep0_state {
	EP0_SETUP, EP0_DATA_IN, EP0_DATA_OUT,
	EP0_STATUS_IN, EP0_STATUS_OUT, EP0_STALL,
};

struct rp2350_udc {
	struct usb_gadget		gadget;
	struct rp2350_ep		ep0;
	struct rp2350_ep		ep_in;
	struct rp2350_ep		ep_out;
	struct rp2350_ep		ep_int; /* CDC ACM notify */
	struct device			*dev;
	void __iomem			*regs;
	void __iomem			*dpram;
	struct usb_gadget_driver	*driver;
	spinlock_t			lock;
	int				irq;
	bool				pullup;
	bool				double_read;	/* the controller reads a buffer's control twice (RP2350) */
	u8				addr;
	u8				deferred_addr;
	bool				set_addr_pending;
	bool				configured;
	enum rp2350_ep0_state		ep0_state;
	u16				ep0_length;
	bool				config_pending;
	u8				config_value;
	bool				stopping;
	struct rp2350_request		internal_req;
	u8				status_reply[2];
	bool				line_coding;	/* EP0 OUT data is ACM line coding */
};

/*
 * Dev debugger path, the pico-sdk convention: a host that sets the ACM line
 * coding to 1200 baud asks for USB BOOTSEL, so reflashing needs no button.
 * Deferred so the control status stage completes before the restart.
 *
 * Both profiles call these two hooks and only their bodies differ, so the
 * interrupt path is the same size in prod and dev (their symbols compare equal).
 * noipa keeps GCC from inlining, cloning or dropping the prod calls.
 */
#ifdef CONFIG_FRUITJAM_DEV
#define RP2350_BOOTSEL_BAUD	1200

static void rp2350_bootsel_work(struct work_struct *work)
{
	ksys_sync();
	kernel_restart("bootsel");
}
static DECLARE_DELAYED_WORK(rp2350_bootsel, rp2350_bootsel_work);
#endif

static __attribute__((__noipa__)) void
rp2350_touch_setup(struct rp2350_udc *udc, const struct usb_ctrlrequest *ctrl)
{
#ifdef CONFIG_FRUITJAM_DEV
	udc->line_coding = ctrl->bRequestType == (USB_TYPE_CLASS | USB_RECIP_INTERFACE) &&
			   ctrl->bRequest == USB_CDC_REQ_SET_LINE_CODING &&
			   udc->ep0_length == sizeof(struct usb_cdc_line_coding);
#else
	udc->line_coding = false;
#endif
}

static __attribute__((__noipa__)) void
rp2350_touch_data(struct rp2350_udc *udc, struct usb_request *req, int status)
{
#ifdef CONFIG_FRUITJAM_DEV
	if (udc->line_coding && !status &&
	    req->actual == sizeof(struct usb_cdc_line_coding) &&
	    get_unaligned_le32(req->buf) == RP2350_BOOTSEL_BAUD)
		schedule_delayed_work(&rp2350_bootsel, msecs_to_jiffies(100));
#endif
	udc->line_coding = false;
}

static bool rp2350_udc_probed;
static bool rp2350_udc_pullup_on;
static bool rp2350_udc_configured;
static int rp2350_udc_probe_stage;
static unsigned int rp2350_udc_progress;

bool rp2350_udc_probed_get(void);
bool rp2350_udc_pullup_on_get(void);
bool rp2350_udc_configured_get(void);
int rp2350_udc_probe_stage_get(void);
unsigned int rp2350_udc_progress_get(void);

unsigned int rp2350_udc_progress_get(void)
{
	return rp2350_udc_progress;
}

/* Five first-occurrence checkpoints, no packet logging or polling. */
static void rp2350_progress(unsigned int stage)
{
	if (stage > rp2350_udc_progress)
		rp2350_udc_progress = stage;
}

bool rp2350_udc_probed_get(void)
{
	return rp2350_udc_probed;
}

bool rp2350_udc_pullup_on_get(void)
{
	return rp2350_udc_pullup_on;
}

bool rp2350_udc_configured_get(void)
{
	return rp2350_udc_configured;
}
EXPORT_SYMBOL_GPL(rp2350_udc_probed_get);

int rp2350_udc_probe_stage_get(void)
{
	return rp2350_udc_probe_stage;
}
EXPORT_SYMBOL_GPL(rp2350_udc_probe_stage_get);

static inline u32 udc_readl(struct rp2350_udc *udc, u32 off)
{
	return readl(udc->regs + off);
}

static inline void udc_writel(struct rp2350_udc *udc, u32 off, u32 val)
{
	writel(val, udc->regs + off);
}

static inline void dpram_writel(struct rp2350_udc *udc, u32 off, u32 val)
{
	writel(val, udc->dpram + off);
}

static inline u32 dpram_readl(struct rp2350_udc *udc, u32 off)
{
	return readl(udc->dpram + off);
}

static u32 ep_buf_ctrl_off(unsigned int hw_ep, bool is_in)
{
	return DPRAM_EP_BUF_CTRL_BASE + hw_ep * 8 + (is_in ? 0 : 4);
}

static u32 ep_ctrl_off(unsigned int hw_ep, bool is_in)
{
	/* ep_ctrl[] starts at EP1 */
	return DPRAM_EP_CTRL_BASE + (hw_ep - 1) * 8 + (is_in ? 0 : 4);
}

/* A buffer's contents are written before the word making it available (datasheet 12.7.3.7.4). */
static void buf_ctrl_arm(struct rp2350_udc *udc, unsigned int hw_ep, bool is_in,
			 u32 ctrl)
{
	u32 off = ep_buf_ctrl_off(hw_ep, is_in);

	ctrl |= BUF_CTRL_RESET_SEL; /* single buffer: reset selector to buffer 0 */
	/*
	 * RP2350's controller reads a buffer's control word twice and uses it only if both agree
	 * (LINESTATE_TUNING.DEV_BUFF_CONTROL_DOUBLE_READ_FIX, on from reset), which "avoids the need to set the AVAILABLE
	 * bit in the buffer control register separate to the rest of the buffer information" (datasheet 12.7.2.2.3):
	 * one write, where the two-write handover cost a microsecond a packet (ndelay(250) is udelay(1) here).
	 */
	if (udc->double_read) {
		wmb();	/* the buffer's contents reach the DPRAM before the word that hands it over */
		dpram_writel(udc, off, ctrl | BUF_CTRL_AVAILABLE);
		return;
	}
	dpram_writel(udc, off, ctrl & ~BUF_CTRL_AVAILABLE);
	wmb();	/* the control word without AVAIL reaches the DPRAM before the one that hands the buffer over */
	/* Conservative bounded delay, independent of MMIO read latency. */
	ndelay(250);
	dpram_writel(udc, off, ctrl | BUF_CTRL_AVAILABLE);
}

/*
 * Double-buffered bulk endpoints. The controller writes each half's
 * status back with a 16-bit store, so the word is two 16-bit registers (RP2350 datasheet 12.7.3.7.1, its Note): a pair
 * is armed by one 32-bit store only from idle, with the selector's reset; a half is re-armed alone by a 16-bit store.
 */
static void rp2350_done(struct rp2350_ep *ep, struct usb_request *req, int status);
static struct usb_request *rp2350_first_request(struct rp2350_ep *ep);

/*
 * Re-arm switch (dev and lab: /proc/fjudc, "rearm=half16|word32"); prod has no switch and re-arms by halves.
 */
#ifdef CONFIG_FRUITJAM_DEV
static int rp2350_rearm_mode = UDC_REARM_HALF16;

static int rp2350_rearm_get(void)
{
	return READ_ONCE(rp2350_rearm_mode);
}

static void rp2350_rearm_set(int mode)
{
	WRITE_ONCE(rp2350_rearm_mode, mode);
}
#else
static int rp2350_rearm_get(void)
{
	return UDC_REARM_HALF16;
}
#endif

#if defined(CONFIG_FRUITJAM_DEV) && defined(CONFIG_PROC_FS)
static int rp2350_fjudc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "rearm=%s\n", udc_rearm_name(rp2350_rearm_get()));
	return 0;
}

static int rp2350_fjudc_open(struct inode *inode, struct file *file)
{
	return single_open(file, rp2350_fjudc_show, NULL);
}

/* The switch takes effect at each endpoint's next arm: a pair already armed finishes as it was armed. */
static ssize_t rp2350_fjudc_write(struct file *file, const char __user *buf, size_t len, loff_t *pos)
{
	char k[16];
	int mode;

	if (len > sizeof(k))
		return -EINVAL;
	if (copy_from_user(k, buf, len))
		return -EFAULT;
	mode = udc_rearm_parse(k, len);
	if (mode < 0)
		return -EINVAL;
	rp2350_rearm_set(mode);
	return len;
}

static const struct proc_ops rp2350_fjudc_ops = {
	.proc_open = rp2350_fjudc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
	.proc_write = rp2350_fjudc_write,
};
#endif

static void dbuf_store(struct rp2350_udc *udc, u32 off, u32 val, bool half)
{
	u32 avail = half ? UDC_DBUF_AVAIL : (UDC_DBUF_AVAIL | (UDC_DBUF_AVAIL << 16));

	if (udc->double_read) {
		wmb();	/* the buffer's contents reach the DPRAM before the store that hands it over */
		if (half)
			writew(val, udc->dpram + off);
		else
			writel(val, udc->dpram + off);
		return;
	}
	if (half)
		writew(val & ~avail, udc->dpram + off);
	else
		writel(val & ~avail, udc->dpram + off);
	wmb();
	ndelay(250);
	if (half)
		writew(val, udc->dpram + off);
	else
		writel(val, udc->dpram + off);
}

static bool dbuf_in_needs_zlp(struct rp2350_ep *ep, struct usb_request *req)
{
	return !req->length || (req->zero && !(req->length % ep->ep.maxpacket));
}

/* Arm what the head request still has, up to both halves; one 32-bit store from idle, else 16-bit per half. */
static void dbuf_fill(struct rp2350_ep *ep)
{
	struct rp2350_udc *udc = ep->udc;
	struct usb_request *req = ep->is_in ? rp2350_first_request(ep) : NULL;
	u32 off = ep_buf_ctrl_off(ep->hw_ep, ep->is_in);
	bool fresh = !ep->armed && !ep->held;
	u32 word = 0;

	if (!fresh && rp2350_rearm_get() == UDC_REARM_WORD32) {
		ep->active = !!ep->armed;	/* word32: nothing alone; both halves again once both are back */
		return;
	}
	if (fresh)
		ep->arm_half = ep->take_half = ep->done_half = 0;
	while (!(ep->armed & BIT(ep->arm_half)) && !(ep->held & BIT(ep->arm_half))) {
		unsigned int h = ep->arm_half, len;
		u16 half;

		if (ep->is_in) {
			u32 pos = req->actual + ep->in_flight;

			if (pos < req->length) {
				len = min_t(u32, req->length - pos, ep->ep.maxpacket);
			} else if (!ep->zlp_sent && dbuf_in_needs_zlp(ep, req)) {
				len = 0;
				ep->zlp_sent = true;
			} else {
				break;
			}
			if (len)
				memcpy_toio(udc->dpram + ep->dpram_off + h * UDC_DBUF_HALF_BYTES,
					    req->buf + pos, len);
			ep->in_flight += len;
		} else {
			len = ep->ep.maxpacket;
		}
		half = udc_dbuf_half(len, ep->next_pid, ep->is_in);
		ep->half_len[h] = len;
		ep->armed |= BIT(h);
		ep->next_pid ^= 1;
		ep->arm_half ^= 1;
		if (fresh)
			word |= (u32)half << (16 * h);
		else
			dbuf_store(udc, off + 2 * h, half, true);
	}
	if (fresh && word)
		dbuf_store(udc, off, word | UDC_DBUF_SEL_RESET, false);
	ep->active = !!ep->armed;
}

/* OUT: give the held halves, in arrival order, to the queued requests. */
static void dbuf_take(struct rp2350_ep *ep)
{
	struct rp2350_udc *udc = ep->udc;

	while (!list_empty(&ep->queue) && (ep->held & BIT(ep->take_half)) && !ep->stopped && !udc->stopping) {
		struct usb_request *req = rp2350_first_request(ep);
		unsigned int h = ep->take_half;
		u32 len = ep->half_len[h], room = req->length - req->actual, copied = min(len, room);
		int status = len > room ? -EOVERFLOW : 0;

		if (copied)
			memcpy_fromio(req->buf + req->actual,
				      udc->dpram + ep->dpram_off + h * UDC_DBUF_HALF_BYTES, copied);
		req->actual += copied;
		ep->held &= ~BIT(h);
		ep->take_half ^= 1;
		if (!status && len == ep->ep.maxpacket && req->actual < req->length)
			continue;
		if (!status && len < ep->ep.maxpacket && req->actual < req->length && req->short_not_ok)
			status = -EREMOTEIO;
		rp2350_done(ep, req, status);
	}
}

static void dbuf_kick(struct rp2350_ep *ep)
{
	if (ep->halted || ep->stopped || ep->udc->stopping)
		return;
	if (!ep->is_in)
		dbuf_take(ep);
	/* OUT halves stay armed while streaming with no request queued: a packet that lands is held (the contract);
	 * from idle (enable, abort) nothing is armed until a request is queued */
	if (ep->halted || ep->stopped || ep->udc->stopping || (list_empty(&ep->queue) && (ep->is_in || (!ep->armed && !ep->held))))
		return;
	dbuf_fill(ep);
}

/*
 * One BUFF_STATUS bit: every armed half the controller has handed back (AVAILABLE clear), oldest first. The
 * controller takes the halves in the order they were armed, so `done_half` follows it. Neither
 * BUFF_CPU_SHOULD_HANDLE nor BUFF_STATUS being raised again for a second half (datasheet 12.7.3.8) is relied on:
 * both are hypotheses, unmeasured, and a half missed here wedged the trial's console (1d6d010e, 2026-10-12).
 */
static void dbuf_done(struct rp2350_udc *udc, struct rp2350_ep *ep, unsigned int bit)
{
	unsigned int n;

	(void)bit;
	for (n = 0; n < 2; n++) {
		/* read again each pass: a completion callback may have queued, and so armed, a half meanwhile */
		u32 ctrl = dpram_readl(udc, ep_buf_ctrl_off(ep->hw_ep, ep->is_in));
		unsigned int h = ep->done_half;

		if (!(ep->armed & BIT(h)) || ((ctrl >> (16 * h)) & UDC_DBUF_AVAIL))
			break;
		ep->done_half ^= 1;
		ep->armed &= ~BIT(h);
		if (!ep->is_in) {
			ep->half_len[h] = udc_dbuf_len(ctrl, h);
			ep->held |= BIT(h);
		} else if (!list_empty(&ep->queue)) {
			struct usb_request *req = rp2350_first_request(ep);

			ep->in_flight -= ep->half_len[h];
			req->actual += ep->half_len[h];
			if (!ep->armed && req->actual == req->length &&
			    (ep->zlp_sent || !dbuf_in_needs_zlp(ep, req))) {
				ep->zlp_sent = false;
				ep->in_flight = 0;
				rp2350_done(ep, req, 0);
			}
		}
	}
	ep->active = !!ep->armed;
	dbuf_kick(ep);
}

/* Abort, disable, halt, bus reset: both halves the CPU's again; the PID back to the first packet not taken. */
static void dbuf_forget(struct rp2350_ep *ep)
{
	if (hweight8(ep->armed) & 1)
		ep->next_pid ^= 1;
	ep->armed = ep->held = 0;
	ep->arm_half = ep->take_half = ep->done_half = 0;
	ep->in_flight = 0;
}

static int rp2350_usb_clk_and_unreset(void)
{
	void __iomem *clocks = (void __iomem *)(uintptr_t)0x40010000ul;
	void __iomem *resets = (void __iomem *)(uintptr_t)0x40020000ul;
	u32 usbctrl = BIT(28);
	u32 clk;
	unsigned int i;

	/* Keep the stub's 48 MHz source, then reset TinyUSB's controller state. */
	clk = readl(clocks + 0x60); /* CLK_USB_CTRL */
	writel(clk | BIT(11), clocks + 0x60);
	writel(usbctrl, resets + 0x2000);
	udelay(1);
	writel(usbctrl, resets + 0x3000);
	for (i = 0; i < 1000; i++) {
		if (readl(resets + 0x8) & usbctrl)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static void rp2350_dpram_zero(struct rp2350_udc *udc)
{
	unsigned int i;

	if (!udc->dpram)
		return;
	BUILD_BUG_ON(UDC_DBUF_END > DPRAM_DEVICE_BYTES);
	BUILD_BUG_ON(UDC_DBUF_IN_OFF + 2 * UDC_DBUF_HALF_BYTES > UDC_DBUF_INT_OFF);
	for (i = 0; i < DPRAM_DEVICE_BYTES; i += 4)
		dpram_writel(udc, i, 0);
}

static int rp2350_hw_init(struct rp2350_udc *udc)
{
	int ret = rp2350_usb_clk_and_unreset();

	if (ret)
		return ret;
	/* out of reset: whether the controller reads a buffer's control twice (left at its reset value, datasheet 12.7.2.2) */
	udc->double_read = udc_readl(udc, USB_LINESTATE_TUNING) & USB_DEV_BUFF_CONTROL_DOUBLE_READ_FIX;
	udc_writel(udc, USB_INTE, 0);
	/* INTF is RW interrupt FORCE, not write-one-to-clear status. */
	udc_writel(udc, USB_INTF, 0);
	udc_writel(udc, 0x74 /* MUXING */, BIT(0) | BIT(3)); /* TO_PHY|SOFTCON */
	udc_writel(udc, 0x78 /* PWR */, BIT(2) | BIT(3)); /* VBUS detect+override */
	rp2350_dpram_zero(udc);
	udc_writel(udc, USB_MAIN_CTRL, USB_MAIN_CTRL_CONTROLLER_EN);
	udc_writel(udc, USB_SIE_CTRL, USB_SIE_CTRL_EP0_INT_1BUF);
	udc_writel(udc, USB_ADDR_ENDP, 0);
	udc->addr = 0;
	udc->deferred_addr = 0;
	udc->set_addr_pending = false;
	udc->configured = false;
	udc->ep0_state = EP0_SETUP;
	return 0;
}

static void rp2350_hw_pullup(struct rp2350_udc *udc, bool on)
{
	u32 sie;

	if (on) {
		writel(USB_SIE_CTRL_EP0_INT_1BUF,
		       udc->regs + 0x2000 + USB_SIE_CTRL);
		writel(USB_SIE_CTRL_PULLUP_EN,
		       udc->regs + 0x2000 + USB_SIE_CTRL);
	} else {
		writel(USB_SIE_CTRL_PULLUP_EN,
		       udc->regs + 0x3000 + USB_SIE_CTRL);
	}
	wmb();	/* the set or clear lands before SIE_CTRL is read back for the pull-up's state */
	sie = udc_readl(udc, USB_SIE_CTRL);
	udc->pullup = on;
	rp2350_udc_pullup_on = on && !!(sie & USB_SIE_CTRL_PULLUP_EN);
}

static void rp2350_ep_reset_pid(struct rp2350_ep *ep, u8 pid)
{
	ep->next_pid = pid;
}

static void rp2350_done(struct rp2350_ep *ep, struct usb_request *req,
			int status);
static void rp2350_kick(struct rp2350_ep *ep);

static struct rp2350_request *to_rp2350_request(struct usb_request *req)
{
	return container_of(req, struct rp2350_request, req);
}

static struct usb_request *rp2350_first_request(struct rp2350_ep *ep)
{
	return &list_first_entry(&ep->queue, struct rp2350_request, queue)->req;
}

static void rp2350_ep0_status(struct rp2350_udc *udc, bool in)
{
	struct rp2350_ep *ep = &udc->ep0;

	udc->ep0_state = in ? EP0_STATUS_IN : EP0_STATUS_OUT;
	ep->is_in = in;
	ep->active = true;
	buf_ctrl_arm(udc, 0, in, BUF_CTRL_LAST | BUF_CTRL_DATA1 |
		     (in ? BUF_CTRL_FULL : 0));
}

static unsigned int rp2350_request_length(struct rp2350_ep *ep,
				     struct usb_request *req)
{
	return ep->hw_ep ? req->length :
		min_t(unsigned int, req->length, ep->udc->ep0_length);
}

static void rp2350_kick(struct rp2350_ep *ep)
{
	struct rp2350_udc *udc = ep->udc;
	struct usb_request *req;
	u32 len, ctrl;

	if (ep->dbuf) {
		dbuf_kick(ep);
		return;
	}
	if (ep->active || ep->halted || ep->stopped || udc->stopping ||
	    list_empty(&ep->queue))
		return;
	req = rp2350_first_request(ep);
	if (!ep->hw_ep) {
		if (udc->ep0_state == EP0_STATUS_IN) {
			rp2350_ep0_status(udc, true);
			return;
		}
		if (udc->ep0_state != EP0_DATA_IN &&
		    udc->ep0_state != EP0_DATA_OUT)
			return;
		ep->is_in = udc->ep0_state == EP0_DATA_IN;
	}
	len = min_t(unsigned int, rp2350_request_length(ep, req) - req->actual,
		    ep->ep.maxpacket);
	ctrl = len | BUF_CTRL_LAST;
	if (ep->is_in) {
		if (len)
			memcpy_toio(udc->dpram + ep->dpram_off,
				    req->buf + req->actual, len);
		ctrl |= BUF_CTRL_FULL;
	}
	if (ep->next_pid)
		ctrl |= BUF_CTRL_DATA1;
	/* PID advances on completion, not on queue/cancel/re-arm. */
	ep->active = true;
	buf_ctrl_arm(udc, ep->hw_ep, ep->is_in, ctrl);
}

/* RP2350 supports EP_ABORT (RP2040 E2 workaround is not needed here). */
static int rp2350_abort(struct rp2350_ep *ep)
{
	struct rp2350_udc *udc = ep->udc;
	u32 mask = ep->hw_ep ? BIT(ep->hw_ep * 2 + !ep->is_in) : 3;
	unsigned int i;
	int ret = 0;

	writel(mask, udc->regs + 0x2000 + USB_EP_ABORT);
	for (i = 0; i < 1000; i++) {
		if ((udc_readl(udc, USB_EP_ABORT_DONE) & mask) == mask)
			break;
		udelay(1);
	}
	if (i == 1000) {
		/* Stop hardware before giving request storage back to the gadget. */
		udc_writel(udc, USB_INTE, 0);
		udc_writel(udc, USB_MAIN_CTRL, 0);
		udc->stopping = true;
		rp2350_udc_probe_stage = -6;
		ret = -ETIMEDOUT;
	}
	dpram_writel(udc, ep_buf_ctrl_off(ep->hw_ep, ep->is_in), 0);
	if (!ep->hw_ep)
		dpram_writel(udc, ep_buf_ctrl_off(0, !ep->is_in), 0);
	udc_writel(udc, USB_BUFF_STATUS, mask);
	writel(mask, udc->regs + 0x3000 + USB_EP_ABORT);
	udc_writel(udc, USB_EP_ABORT_DONE, mask);
	ep->active = false;
	if (ep->dbuf)
		dbuf_forget(ep);
	return ret;
}

static void rp2350_nuke(struct rp2350_ep *ep, int status)
{
	ep->stopped = true;
	rp2350_abort(ep);
	while (!list_empty(&ep->queue)) {
		struct usb_request *req = rp2350_first_request(ep);

		rp2350_done(ep, req, status);
	}
}

static int rp2350_ep_enable(struct usb_ep *_ep,
			    const struct usb_endpoint_descriptor *desc)
{
	struct rp2350_ep *ep = container_of(_ep, struct rp2350_ep, ep);
	struct rp2350_udc *udc = ep->udc;
	unsigned long flags;
	u32 mps, type;

	if (!desc || desc->bDescriptorType != USB_DT_ENDPOINT || !ep->hw_ep)
		return -EINVAL;
	mps = usb_endpoint_maxp(desc);
	type = usb_endpoint_type(desc);
	if (usb_endpoint_num(desc) != ep->hw_ep ||
	    !!usb_endpoint_dir_in(desc) != ep->is_in || !mps ||
	    mps > _ep->maxpacket_limit ||
	    (type == USB_ENDPOINT_XFER_BULK && !_ep->caps.type_bulk) ||
	    (type == USB_ENDPOINT_XFER_INT && !_ep->caps.type_int) ||
	    (type != USB_ENDPOINT_XFER_BULK && type != USB_ENDPOINT_XFER_INT))
		return -EINVAL;

	spin_lock_irqsave(&udc->lock, flags);
	_ep->desc = desc;
	_ep->maxpacket = mps;
	ep->halted = false;
	ep->stopped = false;
	ep->active = false;
	rp2350_ep_reset_pid(ep, 0);
	ep->dbuf = type == USB_ENDPOINT_XFER_BULK && mps == UDC_DBUF_HALF_BYTES;
	ep->armed = ep->held = ep->arm_half = ep->take_half = 0;
	ep->in_flight = 0;
	dpram_writel(udc, ep_buf_ctrl_off(ep->hw_ep, ep->is_in), 0);
	dpram_writel(udc, ep_ctrl_off(ep->hw_ep, ep->is_in),
		     EP_CTRL_ENABLE | EP_CTRL_IRQ_EVERY_BUFFER |
		     (ep->dbuf ? EP_CTRL_DOUBLE_BUFFERED : 0) |
		     (type << 26) | ep->dpram_off);
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

static int rp2350_ep_disable(struct usb_ep *_ep)
{
	struct rp2350_ep *ep = container_of(_ep, struct rp2350_ep, ep);
	struct rp2350_udc *udc = ep->udc;
	unsigned long flags;

	if (!ep->hw_ep)
		return -EINVAL;
	spin_lock_irqsave(&udc->lock, flags);
	_ep->desc = NULL;
	rp2350_nuke(ep, -ESHUTDOWN);
	dpram_writel(udc, ep_ctrl_off(ep->hw_ep, ep->is_in), 0);
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

static struct usb_request *rp2350_ep_alloc_request(struct usb_ep *ep, gfp_t gfp)
{
	struct rp2350_request *req = kzalloc(sizeof(*req), gfp);

	if (!req)
		return NULL;
	INIT_LIST_HEAD(&req->req.list);
	INIT_LIST_HEAD(&req->queue);
	return &req->req;
}

static void rp2350_ep_free_request(struct usb_ep *ep, struct usb_request *req)
{
	kfree(to_rp2350_request(req));
}

static int rp2350_ep_queue(struct usb_ep *_ep, struct usb_request *req,
			   gfp_t gfp_flags)
{
	struct rp2350_ep *ep = container_of(_ep, struct rp2350_ep, ep);
	struct rp2350_udc *udc = ep->udc;
	unsigned long flags;
	int ret = 0;

	if (!req || !req->complete || (req->length && !req->buf))
		return -EINVAL;
	spin_lock_irqsave(&udc->lock, flags);
	if (udc->stopping || ep->stopped || (ep->hw_ep && !_ep->desc)) {
		ret = -ESHUTDOWN;
		goto out;
	}
	if (!list_empty(&to_rp2350_request(req)->queue)) {
		ret = -EBUSY;
		goto out;
	}
	if (!ep->hw_ep &&
	    (!list_empty(&ep->queue) ||
	     (udc->ep0_state != EP0_DATA_IN &&
	      udc->ep0_state != EP0_DATA_OUT &&
	      udc->ep0_state != EP0_STATUS_IN))) {
		ret = -EINVAL;
		goto out;
	}
	req->status = -EINPROGRESS;
	req->actual = 0;
	if (list_empty(&ep->queue))
		ep->zlp_sent = false;
	list_add_tail(&to_rp2350_request(req)->queue, &ep->queue);
	rp2350_kick(ep);
out:
	spin_unlock_irqrestore(&udc->lock, flags);
	return ret;
}

static int rp2350_ep_dequeue(struct usb_ep *_ep, struct usb_request *req)
{
	struct rp2350_ep *ep = container_of(_ep, struct rp2350_ep, ep);
	struct rp2350_udc *udc = ep->udc;
	struct rp2350_request *queued;
	unsigned long flags;
	bool found = false, was_stopped;

	spin_lock_irqsave(&udc->lock, flags);
	list_for_each_entry(queued, &ep->queue, queue) {
		if (&queued->req == req) {
			found = true;
			break;
		}
	}
	if (!found) {
		spin_unlock_irqrestore(&udc->lock, flags);
		return -EINVAL;
	}
	if (req == rp2350_first_request(ep)) {
		rp2350_abort(ep);
		ep->zlp_sent = false;
	}
	was_stopped = ep->stopped;
	ep->stopped = true;
	rp2350_done(ep, req, -ECONNRESET);
	ep->stopped = was_stopped;
	rp2350_kick(ep);
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

/* Caller holds udc->lock. */
static int rp2350_set_halt(struct rp2350_ep *ep, int value)
{
	struct rp2350_udc *udc = ep->udc;
	u32 off = ep_buf_ctrl_off(ep->hw_ep, ep->is_in);

	if (value && ep->hw_ep && ep->is_in && !list_empty(&ep->queue))
		return -EAGAIN;
	if (rp2350_abort(ep))
		return -ETIMEDOUT;
	ep->halted = !!value;
	if (!ep->hw_ep) {
		udc->ep0_state = value ? EP0_STALL : EP0_SETUP;
		dpram_writel(udc, ep_buf_ctrl_off(0, true),
			     value ? BUF_CTRL_STALL : 0);
		dpram_writel(udc, ep_buf_ctrl_off(0, false),
			     value ? BUF_CTRL_STALL : 0);
		udc_writel(udc, USB_EP_STALL_ARM, value ? 3 : 0);
	} else {
		dpram_writel(udc, off, value ? BUF_CTRL_STALL : 0);
		if (!value) {
			ep->next_pid = 0;
			if (ep->dbuf)
				dbuf_forget(ep);
			rp2350_kick(ep);
		}
	}
	return 0;
}

static int rp2350_ep_set_halt(struct usb_ep *_ep, int value)
{
	struct rp2350_ep *ep = container_of(_ep, struct rp2350_ep, ep);
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&ep->udc->lock, flags);
	ret = rp2350_set_halt(ep, value);
	spin_unlock_irqrestore(&ep->udc->lock, flags);
	return ret;
}

static const struct usb_ep_ops rp2350_ep_ops = {
	.enable		= rp2350_ep_enable,
	.disable	= rp2350_ep_disable,
	.alloc_request	= rp2350_ep_alloc_request,
	.free_request	= rp2350_ep_free_request,
	.queue		= rp2350_ep_queue,
	.dequeue	= rp2350_ep_dequeue,
	.set_halt	= rp2350_ep_set_halt,
};

static void rp2350_done(struct rp2350_ep *ep, struct usb_request *req, int status)
{
	list_del_init(&to_rp2350_request(req)->queue);
	if (req->status == -EINPROGRESS)
		req->status = status;
	spin_unlock(&ep->udc->lock);
	if (req->complete)
		req->complete(&ep->ep, req);
	spin_lock(&ep->udc->lock);
}

static void rp2350_handle_buff_ep(struct rp2350_udc *udc, struct rp2350_ep *ep)
{
	struct usb_request *req;
	u32 len, remaining, copied, target;
	bool data_in, need_zlp;
	int status = 0;

	if (!ep->active)
		return;
	ep->active = false;
	len = dpram_readl(udc, ep_buf_ctrl_off(ep->hw_ep, ep->is_in)) &
		BUF_CTRL_LEN;
	ep->next_pid ^= 1;
	if (!ep->hw_ep && ep->is_in)
		rp2350_progress(4); /* EP0 IN acknowledged */

	if (!ep->hw_ep && (udc->ep0_state == EP0_STATUS_IN ||
			  udc->ep0_state == EP0_STATUS_OUT)) {
		if (len) {
			rp2350_set_halt(ep, 1);
			return;
		}
		if (udc->set_addr_pending) {
			udc->addr = udc->deferred_addr;
			udc_writel(udc, USB_ADDR_ENDP, udc->addr);
			udc->set_addr_pending = false;
		}
		if (udc->config_pending) {
			udc->configured = !!udc->config_value;
			udc->config_pending = false;
			rp2350_udc_configured = udc->configured;
			if (udc->configured)
				rp2350_progress(5); /* configured */
		}
		udc->ep0_state = EP0_SETUP;
		if (!list_empty(&ep->queue)) {
			req = rp2350_first_request(ep);
			rp2350_done(ep, req, 0);
		}
		return;
	}
	if (list_empty(&ep->queue))
		return;
	req = rp2350_first_request(ep);
	target = rp2350_request_length(ep, req);
	remaining = target - req->actual;
	copied = min_t(u32, len, min_t(u32, remaining, ep->ep.maxpacket));
	if (len > remaining || len > ep->ep.maxpacket)
		status = -EOVERFLOW;
	if (!ep->is_in && copied)
		memcpy_fromio(req->buf + req->actual,
			      udc->dpram + ep->dpram_off, copied);
	req->actual += copied;

	if (!status && len == ep->ep.maxpacket && req->actual < target) {
		rp2350_kick(ep);
		return;
	}
	need_zlp = ep->is_in && !status && !ep->zlp_sent &&
		len == ep->ep.maxpacket && req->actual == target &&
		(ep->hw_ep ? req->zero : target < udc->ep0_length);
	if (need_zlp) {
		ep->zlp_sent = true;
		rp2350_kick(ep);
		return;
	}
	if (!status && !ep->is_in && len < ep->ep.maxpacket &&
	    req->actual < target && req->short_not_ok)
		status = -EREMOTEIO;

	data_in = ep->is_in;
	ep->zlp_sent = false;
	if (!ep->hw_ep && !data_in)
		rp2350_touch_data(udc, req, status);
	if (!ep->hw_ep) {
		if (status)
			rp2350_set_halt(ep, 1);
		else
			udc->ep0_state = data_in ? EP0_STATUS_OUT : EP0_STATUS_IN;
	}
	rp2350_done(ep, req, status);
	/* A giveback may queue and arm the next request. Never arm it twice. */
	if (!ep->hw_ep) {
		if (!ep->active && !ep->halted && !ep->stopped && !udc->stopping &&
		    (udc->ep0_state == EP0_STATUS_IN ||
		     udc->ep0_state == EP0_STATUS_OUT))
			rp2350_ep0_status(udc, !data_in);
	} else {
		rp2350_kick(ep);
	}
}

static struct rp2350_ep *rp2350_find_ep(struct rp2350_udc *udc, u16 addr)
{
	if (addr == 0 || addr == USB_DIR_IN)
		return &udc->ep0;
	if (addr == (USB_DIR_IN | 1))
		return &udc->ep_in;
	if (addr == 2)
		return &udc->ep_out;
	if (addr == (USB_DIR_IN | 3))
		return &udc->ep_int;
	return NULL;
}

static void rp2350_internal_complete(struct usb_ep *ep, struct usb_request *req)
{
}

/* Chapter 9 requests owned by the controller, not the composite function. */
static int rp2350_standard_request(struct rp2350_udc *udc,
				   const struct usb_ctrlrequest *ctrl)
{
	u16 value = le16_to_cpu(ctrl->wValue);
	u16 index = le16_to_cpu(ctrl->wIndex);
	u16 length = le16_to_cpu(ctrl->wLength);
	u8 recip = ctrl->bRequestType & USB_RECIP_MASK;
	struct rp2350_ep *ep;
	struct usb_request *req = &udc->internal_req.req;
	u16 status = 0;
	int ret;

	if ((ctrl->bRequestType & USB_TYPE_MASK) != USB_TYPE_STANDARD)
		return 0;
	if (ctrl->bRequest == USB_REQ_SET_ADDRESS) {
		if (ctrl->bRequestType != USB_RECIP_DEVICE || index || length ||
		    value > 127)
			return -EINVAL;
		udc->deferred_addr = value;
		udc->set_addr_pending = true;
		rp2350_ep0_status(udc, true);
		return 1;
	}
	if (ctrl->bRequest == USB_REQ_GET_STATUS &&
	    (recip == USB_RECIP_DEVICE || recip == USB_RECIP_ENDPOINT)) {
		if (ctrl->bRequestType != (USB_DIR_IN | recip) || value || length != 2)
			return -EINVAL;
		if (recip == USB_RECIP_DEVICE) {
			if (index)
				return -EINVAL;
			status = udc->gadget.is_selfpowered ? 1 : 0;
		} else {
			ep = rp2350_find_ep(udc, index);
			if (!ep || (ep->hw_ep && !ep->ep.desc))
				return -EINVAL;
			status = ep->halted ? 1 : 0;
		}
		udc->status_reply[0] = status;
		udc->status_reply[1] = 0;
		req->buf = udc->status_reply;
		req->length = 2;
		req->actual = 0;
		req->status = -EINPROGRESS;
		req->complete = rp2350_internal_complete;
		list_add_tail(&udc->internal_req.queue, &udc->ep0.queue);
		rp2350_kick(&udc->ep0);
		return 1;
	}
	if ((ctrl->bRequest == USB_REQ_SET_FEATURE ||
	     ctrl->bRequest == USB_REQ_CLEAR_FEATURE) && recip == USB_RECIP_ENDPOINT) {
		if (ctrl->bRequestType != USB_RECIP_ENDPOINT ||
		    value != USB_ENDPOINT_HALT || length)
			return -EINVAL;
		ep = rp2350_find_ep(udc, index);
		if (!ep || !ep->hw_ep || !ep->ep.desc)
			return -EINVAL;
		ret = rp2350_set_halt(ep, ctrl->bRequest == USB_REQ_SET_FEATURE);
		if (ret)
			return ret;
		rp2350_ep0_status(udc, true);
		return 1;
	}
	return 0;
}

static void rp2350_handle_setup(struct rp2350_udc *udc)
{
	struct usb_ctrlrequest ctrl;
	int ret;

	rp2350_progress(3); /* received SETUP */
	memcpy_fromio(&ctrl, udc->dpram + DPRAM_SETUP, sizeof(ctrl));
	udc_writel(udc, USB_SIE_STATUS, USB_SIE_STATUS_SETUP_REC);
	udc->set_addr_pending = false;
	udc->config_pending = false;
	/* New SETUP cancels both old directions and their stale completions. */
	rp2350_nuke(&udc->ep0, -ECONNRESET);
	if (udc->stopping)
		return;
	udc->ep0.stopped = false;
	udc->ep0.halted = false;
	udc->ep0.zlp_sent = false;
	udc_writel(udc, USB_EP_STALL_ARM, 0);
	rp2350_ep_reset_pid(&udc->ep0, 1);
	udc->ep0_length = le16_to_cpu(ctrl.wLength);
	udc->ep0_state = !udc->ep0_length ? EP0_STATUS_IN :
		(ctrl.bRequestType & USB_DIR_IN) ? EP0_DATA_IN : EP0_DATA_OUT;
	rp2350_touch_setup(udc, &ctrl);

	ret = rp2350_standard_request(udc, &ctrl);
	if (ret > 0)
		return;
	if (!ret && udc->driver && udc->driver->setup) {
		spin_unlock(&udc->lock);
		ret = udc->driver->setup(&udc->gadget, &ctrl);
		spin_lock(&udc->lock);
	} else if (!ret) {
		ret = -ENODEV;
	}
	if (ret < 0) {
		rp2350_nuke(&udc->ep0, -ECONNRESET);
		udc->ep0.stopped = false;
		rp2350_set_halt(&udc->ep0, 1);
		return;
	}
	if (ctrl.bRequestType == USB_RECIP_DEVICE &&
	    ctrl.bRequest == USB_REQ_SET_CONFIGURATION) {
		udc->config_pending = true;
		udc->config_value = le16_to_cpu(ctrl.wValue);
	}
}

static void rp2350_stop_activity(struct rp2350_udc *udc)
{
	udc->stopping = true;
	udc->set_addr_pending = false;
	udc->config_pending = false;
	udc->configured = false;
	udc->ep0_state = EP0_SETUP;
	rp2350_udc_configured = false;
	rp2350_nuke(&udc->ep0, -ESHUTDOWN);
	rp2350_nuke(&udc->ep_in, -ESHUTDOWN);
	rp2350_nuke(&udc->ep_out, -ESHUTDOWN);
	rp2350_nuke(&udc->ep_int, -ESHUTDOWN);
	dpram_writel(udc, ep_ctrl_off(1, true), 0);
	dpram_writel(udc, ep_ctrl_off(2, false), 0);
	dpram_writel(udc, ep_ctrl_off(3, true), 0);
}

static void rp2350_handle_bus_reset(struct rp2350_udc *udc)
{
	rp2350_progress(2); /* received bus reset IRQ */
	udc_writel(udc, USB_SIE_STATUS, USB_SIE_STATUS_BUS_RESET);
	rp2350_stop_activity(udc);
	udc_writel(udc, USB_ADDR_ENDP, 0);
	udc->addr = 0;
	udc->deferred_addr = 0;
	udc_writel(udc, USB_BUFF_STATUS, 0xffffffffu);
	udc_writel(udc, USB_EP_STALL_ARM, 0);
	/* Let composite reset its configuration and function endpoint state. */
	if (udc->driver) {
		spin_unlock(&udc->lock);
		usb_gadget_udc_reset(&udc->gadget, udc->driver);
		spin_lock(&udc->lock);
	}
	udc->gadget.speed = USB_SPEED_FULL;
	udc->ep0.halted = false;
	udc->ep0.stopped = false;
	udc->ep0.next_pid = 1;
	if (rp2350_udc_probe_stage != -6)
		udc->stopping = false;
}

static void rp2350_handle_buff_one(struct rp2350_udc *udc, struct rp2350_ep *ep, unsigned int bit)
{
	if (ep->dbuf)
		dbuf_done(udc, ep, bit);
	else
		rp2350_handle_buff_ep(udc, ep);
}

static void rp2350_handle_buff_status(struct rp2350_udc *udc)
{
	unsigned int pass;

	/*
	 * Both halves of a double-buffered endpoint can be done: "The cleared BUFF_STATUS bit will be set again, and
	 * BUFF_CPU_SHOULD_HANDLE will change" (datasheet 12.7.3.8): read again until clear, one half per bit a pass.
	 */
	for (pass = 0; pass < 4; pass++) {
		u32 st = udc_readl(udc, USB_BUFF_STATUS);

		if (!st)
			break;
		udc_writel(udc, USB_BUFF_STATUS, st);
		/* Only consume the EP0 direction that belongs to this control stage. */
		if (st & BIT(!udc->ep0.is_in))
			rp2350_handle_buff_ep(udc, &udc->ep0);
		if (st & BIT(2))
			rp2350_handle_buff_one(udc, &udc->ep_in, 2);
		if (st & BIT(5))
			rp2350_handle_buff_one(udc, &udc->ep_out, 5);
		if (st & BIT(6))
			rp2350_handle_buff_ep(udc, &udc->ep_int);
	}
}

static irqreturn_t rp2350_udc_irq(int irq, void *data)
{
	struct rp2350_udc *udc = data;
	u32 ints;

	rp2350_progress(1); /* IRQ entry, before lock/MMIO */
	spin_lock(&udc->lock);
	ints = udc_readl(udc, USB_INTS);
	if (!ints) {
		spin_unlock(&udc->lock);
		return IRQ_NONE;
	}
	if (ints & USB_INTS_BUS_RESET) {
		rp2350_handle_bus_reset(udc);
		/* Reset invalidates completions/setup sampled from the old bus. */
		udc_writel(udc, USB_SIE_STATUS, USB_SIE_STATUS_SETUP_REC);
	} else {
		if (ints & USB_INTS_SETUP_REQ)
			rp2350_handle_setup(udc);
		if (ints & USB_INTS_BUFF_STATUS)
			rp2350_handle_buff_status(udc);
	}
	/* Acknowledge W1C sources above; never write interrupt FORCE here. */
	spin_unlock(&udc->lock);
	return IRQ_HANDLED;
}

static int rp2350_gadget_get_frame(struct usb_gadget *g)
{
	struct rp2350_udc *udc = container_of(g, struct rp2350_udc, gadget);

	return udc_readl(udc, 0x48) & 0x7ff; /* SOF_RD */
}

static int rp2350_gadget_pullup(struct usb_gadget *g, int is_on)
{
	struct rp2350_udc *udc = container_of(g, struct rp2350_udc, gadget);
	unsigned long flags;

	spin_lock_irqsave(&udc->lock, flags);
	rp2350_hw_pullup(udc, !!is_on);
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

static int rp2350_gadget_udc_start(struct usb_gadget *g,
				   struct usb_gadget_driver *driver)
{
	struct rp2350_udc *udc = container_of(g, struct rp2350_udc, gadget);
	unsigned long flags;

	spin_lock_irqsave(&udc->lock, flags);
	udc->driver = driver;
	udc->stopping = false;
	udc->ep0.stopped = false;
	udc_writel(udc, USB_INTF, 0);
	udc_writel(udc, USB_INTE, 0);
	/* UDC core calls pullup only after the gadget has finished binding. */
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

static int rp2350_gadget_udc_stop(struct usb_gadget *g)
{
	struct rp2350_udc *udc = container_of(g, struct rp2350_udc, gadget);
	unsigned long flags;

	spin_lock_irqsave(&udc->lock, flags);
	rp2350_hw_pullup(udc, false);
	udc_writel(udc, USB_INTE, 0);
	rp2350_stop_activity(udc);
	udc->driver = NULL;
	spin_unlock_irqrestore(&udc->lock, flags);
	return 0;
}

static int rp2350_gadget_set_selfpowered(struct usb_gadget *g, int is_self)
{
	g->is_selfpowered = !!is_self;
	return 0;
}

static void rp2350_gadget_async_callbacks(struct usb_gadget *g, bool enable)
{
	struct rp2350_udc *udc = container_of(g, struct rp2350_udc, gadget);
	unsigned long flags;

	spin_lock_irqsave(&udc->lock, flags);
	udc_writel(udc, USB_INTE, enable ? USB_INTS_SETUP_REQ |
		   USB_INTS_BUS_RESET | USB_INTS_BUFF_STATUS : 0);
	spin_unlock_irqrestore(&udc->lock, flags);
}

static const struct usb_gadget_ops rp2350_gadget_ops = {
	.get_frame		= rp2350_gadget_get_frame,
	.pullup			= rp2350_gadget_pullup,
	.udc_start		= rp2350_gadget_udc_start,
	.udc_stop		= rp2350_gadget_udc_stop,
	.set_selfpowered	= rp2350_gadget_set_selfpowered,
	.udc_async_callbacks	= rp2350_gadget_async_callbacks,
};

enum rp2350_ep_kind {
	RP2350_EP_CTRL = 0,
	RP2350_EP_BULK,
	RP2350_EP_INT,
};

static void rp2350_ep_init(struct rp2350_ep *ep, struct rp2350_udc *udc,
			   const char *name, unsigned int hw_ep,
			   enum rp2350_ep_kind kind, bool dir_in, u16 dpram_off)
{
	ep->udc = udc;
	ep->hw_ep = hw_ep;
	ep->dpram_off = dpram_off;
	ep->is_in = dir_in;
	ep->next_pid = 0;
	ep->stopped = hw_ep != 0;
	INIT_LIST_HEAD(&ep->queue);
	INIT_LIST_HEAD(&ep->ep.ep_list);
	ep->ep.name = name;
	ep->ep.ops = &rp2350_ep_ops;
	memset(&ep->ep.caps, 0, sizeof(ep->ep.caps));
	if (kind == RP2350_EP_CTRL) {
		ep->ep.caps.type_control = true;
		ep->ep.caps.dir_in = true;
		ep->ep.caps.dir_out = true;
		usb_ep_set_maxpacket_limit(&ep->ep, EP0_MAX);
	} else if (kind == RP2350_EP_INT) {
		ep->ep.caps.type_int = true;
		ep->ep.caps.dir_in = dir_in;
		ep->ep.caps.dir_out = !dir_in;
		usb_ep_set_maxpacket_limit(&ep->ep, RP2350_INT_MPS);
	} else {
		ep->ep.caps.type_bulk = true;
		ep->ep.caps.dir_in = dir_in;
		ep->ep.caps.dir_out = !dir_in;
		usb_ep_set_maxpacket_limit(&ep->ep, BULK_MAX);
	}
}

static int rp2350_udc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rp2350_udc *udc;
	struct resource *res;
	int ret;

	rp2350_udc_probe_stage = 1;
	udc = devm_kzalloc(dev, sizeof(*udc), GFP_KERNEL);
	if (!udc) {
		rp2350_udc_probe_stage = -1;
		return -ENOMEM;
	}
	udc->dev = dev;
	spin_lock_init(&udc->lock);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "regs");
	if (!res)
		res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	udc->regs = devm_ioremap_resource(dev, res);
	if (IS_ERR(udc->regs)) {
		rp2350_udc_probe_stage = -2;
		return PTR_ERR(udc->regs);
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dpram");
	if (!res)
		res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!res) {
		rp2350_udc_probe_stage = -3;
		return -EINVAL;
	}
	udc->dpram = devm_ioremap_resource(dev, res);
	if (IS_ERR(udc->dpram)) {
		rp2350_udc_probe_stage = -3;
		return PTR_ERR(udc->dpram);
	}
	rp2350_udc_probe_stage = 2;
	/* platform_get_irq returns a Linux domain mapping, never a raw NVIC ID. */
	udc->irq = platform_get_irq(pdev, 0);
	if (udc->irq < 0)
		return udc->irq;

	INIT_LIST_HEAD(&udc->gadget.ep_list);
	rp2350_ep_init(&udc->ep0, udc, "ep0", 0, RP2350_EP_CTRL, true,
		       DPRAM_EP0_BUF_A);
	rp2350_ep_init(&udc->ep_in, udc, "ep1in-bulk", 1, RP2350_EP_BULK, true,
		       UDC_DBUF_IN_OFF);
	rp2350_ep_init(&udc->ep_out, udc, "ep2out-bulk", 2, RP2350_EP_BULK, false,
		       UDC_DBUF_OUT_OFF);
	rp2350_ep_init(&udc->ep_int, udc, "ep3in-int", 3, RP2350_EP_INT, true,
		       UDC_DBUF_INT_OFF);
	list_add_tail(&udc->ep_in.ep.ep_list, &udc->gadget.ep_list);
	list_add_tail(&udc->ep_out.ep.ep_list, &udc->gadget.ep_list);
	list_add_tail(&udc->ep_int.ep.ep_list, &udc->gadget.ep_list);

	udc->gadget.ops = &rp2350_gadget_ops;
	udc->gadget.ep0 = &udc->ep0.ep;
	udc->gadget.name = RP2350_UDC_GADGET_NAME;
	udc->gadget.max_speed = USB_SPEED_FULL;
	udc->gadget.irq = udc->irq;
	udc->gadget.speed = USB_SPEED_UNKNOWN;
	INIT_LIST_HEAD(&udc->internal_req.req.list);
	INIT_LIST_HEAD(&udc->internal_req.queue);

	platform_set_drvdata(pdev, udc);
	ret = rp2350_hw_init(udc);
	if (ret)
		return ret;
	ret = devm_request_irq(dev, udc->irq, rp2350_udc_irq, 0, DRV_NAME, udc);
	if (ret) {
		rp2350_udc_probe_stage = -5;
		return ret;
	}
	rp2350_udc_probe_stage = 3;

	rp2350_udc_probe_stage = 4;
	ret = usb_add_gadget_udc(dev, &udc->gadget);
	if (ret) {
		rp2350_udc_probe_stage = -4;
		return ret;
	}

#if defined(CONFIG_FRUITJAM_DEV) && defined(CONFIG_PROC_FS)
	proc_create("fjudc", 0644, NULL, &rp2350_fjudc_ops);
#endif
	rp2350_udc_probed = true;
	rp2350_udc_probe_stage = 5;
	return 0;
}

static void rp2350_udc_remove(struct platform_device *pdev)
{
	struct rp2350_udc *udc = platform_get_drvdata(pdev);

	if (!udc)
		return;
	rp2350_hw_pullup(udc, false);
	udc_writel(udc, USB_INTE, 0);
	usb_del_gadget_udc(&udc->gadget);
	rp2350_udc_probed = false;
	rp2350_udc_probe_stage = 0;
}

static const struct of_device_id rp2350_udc_of_match[] = {
	{ .compatible = "raspberrypi,rp2350-usbd" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, rp2350_udc_of_match);

static struct platform_driver rp2350_udc_driver = {
	.probe	= rp2350_udc_probe,
	.remove	= rp2350_udc_remove,
	.driver	= {
		.name		= DRV_NAME,
		.of_match_table	= rp2350_udc_of_match,
	},
};

module_platform_driver(rp2350_udc_driver);

MODULE_DESCRIPTION("Fruit Jam / RP2350 UDC (EP0+bulk+INT CDC ACM path)");
MODULE_AUTHOR("Bradley Hawthorne");
MODULE_LICENSE("GPL v2");
