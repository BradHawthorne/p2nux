// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The C6 link's engine: PIO2's state machine 2 as a one-bit SPI-HD master to the ESP32-C6, the data phases past
 * eight bytes by DMA channels 14 and 15, CS and READY on SIO (fruitjam_c6_hw.h). Every call but fj_c6_ready() is
 * made with the driver's link lock held (fruitjam_c6_nic.c), so one transaction is on the wires at a time.
 *
 * The engine sets up what it uses itself and owns nothing it did not set up: fj_c6_acquire() takes PIO2, the DMA,
 * IO_BANK0 and PADS_BANK0 out of reset if a boot loader left them in it (never into reset), sets PIO2's GPIO window
 * to GPIO16-47 unless another state machine already runs in the other window, and refuses state machine 2 and DMA
 * channels 14 and 15 if they are already running. fj_c6_open() saves the five pins' functions and pads and takes
 * them; fj_c6_close() gives them back as they were.
 */
#define pr_fmt(fmt) "fruitjam-c6: " fmt

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/printk.h>

#include "fruitjam_c6.h"
#include "fruitjam_c6_hw.h"

#define FJ_C6_SPIN	200000		/* FIFO polls before a byte is given up as lost */
#define FSTAT_RXEMPTY	BIT(8 + FJ_C6_SM)
#define FSTAT_TXFULL	BIT(16 + FJ_C6_SM)
#define CS_BIT		BIT(FJ_C6_CS_GPIO - 32)

static const u16 fj_c6_program[] = FJ_C6_PIO_PROGRAM;
static const unsigned int fj_c6_pins[] = { FJ_C6_MISO_GPIO, FJ_C6_SCK_GPIO, FJ_C6_MOSI_GPIO, FJ_C6_CS_GPIO,
					   FJ_C6_READY_GPIO };
static u32 saved_ctrl[ARRAY_SIZE(fj_c6_pins)], saved_pad[ARRAY_SIZE(fj_c6_pins)];
static bool opened;
static u8 fj_c6_zero, fj_c6_sink;	/* DMA's source of zeros and sink of the bytes nobody keeps */

static void __iomem *io(unsigned long a) { return (void __iomem *)a; }
static void __iomem *pio(u32 off) { return io(FJ_C6_PIO2_BASE + off); }
static void __iomem *sm(u32 off) { return io(FJ_C6_PIO2_BASE + FJ_C6_PIO_SM(FJ_C6_SM) + off); }
static void __iomem *dma(unsigned int ch, u32 off) { return io(FJ_C6_DMA_CH(ch) + off); }

static bool dma_busy(unsigned int ch)
{
	return readl(dma(ch, FJ_C6_DMA_CTRL_TRIG)) & FJ_C6_DMA_BUSY;
}

int fj_c6_acquire(void)
{
	void __iomem *resets = io(FJ_C6_RESETS_BASE);
	u32 held = readl(resets + FJ_C6_RESETS_RESET) & FJ_C6_RESETS, ctrl;
	u64 until;

	if (held) {
		writel(held, resets + FJ_C6_ALIAS_CLR + FJ_C6_RESETS_RESET);
		until = ktime_get_ns() + FJ_C6_RESET_US * NSEC_PER_USEC;
		while ((readl(resets + FJ_C6_RESETS_DONE) & held) != held) {
			if (ktime_get_ns() > until)
				return -ETIMEDOUT;
			cpu_relax();
		}
	}
	ctrl = readl(pio(FJ_C6_PIO_CTRL));
	if (ctrl & BIT(FJ_C6_SM))
		return -EBUSY;
	if (dma_busy(FJ_C6_DMA_TX) || dma_busy(FJ_C6_DMA_RX))
		return -EBUSY;
	if ((readl(pio(FJ_C6_PIO_GPIOBASE)) & 0x1fu) != FJ_C6_GPIO_BASE) {
		if (ctrl & FJ_C6_PIO_SM_ENABLE_ALL)
			return -EBUSY;		/* another state machine runs in the other window */
		writel(FJ_C6_GPIO_BASE, pio(FJ_C6_PIO_GPIOBASE));
	}
	return 0;
}

static void cs(bool low)
{
	writel(CS_BIT, io(FJ_C6_SIO_BASE + (low ? FJ_C6_SIO_HI_OUT_CLR : FJ_C6_SIO_HI_OUT_SET)));
}

bool fj_c6_ready(void)
{
	return readl(io(FJ_C6_SIO_BASE + FJ_C6_SIO_IN)) & BIT(FJ_C6_READY_GPIO);
}

/* one byte each way through the state machine; bounded */
static int xfer_byte(u8 out, u8 *in)
{
	int n;

	for (n = 0; readl(pio(FJ_C6_PIO_FSTAT)) & FSTAT_TXFULL; n++)
		if (n > FJ_C6_SPIN)
			return -ETIMEDOUT;
	writel((u32)out << 24, pio(FJ_C6_PIO_TXF(FJ_C6_SM)));
	for (n = 0; readl(pio(FJ_C6_PIO_FSTAT)) & FSTAT_RXEMPTY; n++)
		if (n > FJ_C6_SPIN)
			return -ETIMEDOUT;
	*in = readl(pio(FJ_C6_PIO_RXF(FJ_C6_SM))) & 0xff;
	return 0;
}

/*
 * N data bytes by DMA, a byte a transfer (a byte written to TXF lands in all four lanes, so in the top byte the
 * program pulls; RXF's low byte is the one read back): RX armed first, then TX; done when RX has taken the last
 * byte. Bounded by four times the wire time at 1 MHz plus a millisecond; on the bound both channels are aborted.
 */
static int xfer_dma(const u8 *out, u8 *in, int n)
{
	u64 until = ktime_get_ns() + 4ull * n * 8 * 1000 + NSEC_PER_MSEC;

	writel((u32)(uintptr_t)pio(FJ_C6_PIO_RXF(FJ_C6_SM)), dma(FJ_C6_DMA_RX, FJ_C6_DMA_READ));
	writel((u32)(uintptr_t)(in ? in : &fj_c6_sink), dma(FJ_C6_DMA_RX, FJ_C6_DMA_WRITE));
	writel(n, dma(FJ_C6_DMA_RX, FJ_C6_DMA_COUNT));
	writel(FJ_C6_DMA_CTRL(FJ_C6_DMA_RX, in ? FJ_C6_DMA_INCR_WRITE : 0, FJ_C6_DREQ_RX),
	       dma(FJ_C6_DMA_RX, FJ_C6_DMA_CTRL_TRIG));
	writel((u32)(uintptr_t)(out ? out : &fj_c6_zero), dma(FJ_C6_DMA_TX, FJ_C6_DMA_READ));
	writel((u32)(uintptr_t)pio(FJ_C6_PIO_TXF(FJ_C6_SM)), dma(FJ_C6_DMA_TX, FJ_C6_DMA_WRITE));
	writel(n, dma(FJ_C6_DMA_TX, FJ_C6_DMA_COUNT));
	writel(FJ_C6_DMA_CTRL(FJ_C6_DMA_TX, out ? FJ_C6_DMA_INCR_READ : 0, FJ_C6_DREQ_TX),
	       dma(FJ_C6_DMA_TX, FJ_C6_DMA_CTRL_TRIG));
	while (dma_busy(FJ_C6_DMA_RX)) {
		if (ktime_get_ns() > until) {
			writel(BIT(FJ_C6_DMA_TX) | BIT(FJ_C6_DMA_RX), io(FJ_C6_DMA_ABORT));
			while (readl(io(FJ_C6_DMA_ABORT)) & (BIT(FJ_C6_DMA_TX) | BIT(FJ_C6_DMA_RX)))
				cpu_relax();
			return -ETIMEDOUT;
		}
		cpu_relax();
	}
	return 0;
}

/* one transaction: the phase bytes by the CPU, then n bytes out or in (by DMA past eight), CS framing it */
int fj_c6_xfer(u8 cmd, u32 addr, const u8 *out, u8 *in, int n)
{
	u8 ph[3], dummy;
	int k, len, ret = 0;

	if (!opened)
		return -ENODEV;
	len = fj_hd_phase(ph, cmd, addr);
	cs(true);
	for (k = 0; k < len && !ret; k++)
		ret = xfer_byte(ph[k], &dummy);
	if (!ret && n > 8)
		ret = xfer_dma(out, in, n);
	else
		for (k = 0; k < n && !ret; k++)
			ret = xfer_byte(out ? out[k] : 0, in ? &in[k] : &dummy);
	cs(false);
	return ret;
}

/*
 * c6-nic's registers: the whole block read twice in a row and taken only when the two agree; -EIO when four tries
 * never agreed, -EPROTO when they agreed on something without the magic.
 */
int fj_c6_regs(struct fj_nic_regs *r)
{
	u8 a[FJ_NIC_REGS_BYTES], b[FJ_NIC_REGS_BYTES];
	int k, ret;

	for (k = 0; k < 4; k++) {
		ret = fj_c6_xfer(FJ_HD_RDBUF, 0, NULL, a, sizeof(a));
		if (!ret)
			ret = fj_c6_xfer(FJ_HD_RDBUF, 0, NULL, b, sizeof(b));
		if (ret)
			return ret;
		if (!memcmp(a, b, sizeof(a)))
			return fj_nic_regs_unpack(a, r);
	}
	return -EIO;
}

static void take_pins(void)
{
	unsigned int k;

	for (k = 0; k < ARRAY_SIZE(fj_c6_pins); k++) {
		saved_ctrl[k] = readl(io(FJ_C6_GPIO_CTRL(fj_c6_pins[k])));
		saved_pad[k] = readl(io(FJ_C6_PAD(fj_c6_pins[k])));
	}
	/* READY and MISO: inputs only */
	writel((saved_pad[4] & ~FJ_C6_PAD_ISO) | FJ_C6_PAD_IE | FJ_C6_PAD_OD, io(FJ_C6_PAD(FJ_C6_READY_GPIO)));
	writel(FJ_C6_FUNCSEL_SIO, io(FJ_C6_GPIO_CTRL(FJ_C6_READY_GPIO)));
	cs(false);
	writel(CS_BIT, io(FJ_C6_SIO_BASE + FJ_C6_SIO_HI_OE_SET));
	writel((saved_pad[3] & ~(FJ_C6_PAD_ISO | FJ_C6_PAD_OD)) | FJ_C6_PAD_IE, io(FJ_C6_PAD(FJ_C6_CS_GPIO)));
	writel(FJ_C6_FUNCSEL_SIO, io(FJ_C6_GPIO_CTRL(FJ_C6_CS_GPIO)));
	writel((saved_pad[0] & ~FJ_C6_PAD_ISO) | FJ_C6_PAD_IE | FJ_C6_PAD_OD, io(FJ_C6_PAD(FJ_C6_MISO_GPIO)));
	writel(FJ_C6_FUNCSEL_PIO2, io(FJ_C6_GPIO_CTRL(FJ_C6_MISO_GPIO)));
	/* SCK idles high: inverted at the pad */
	writel((saved_pad[1] & ~(FJ_C6_PAD_ISO | FJ_C6_PAD_OD)) | FJ_C6_PAD_IE, io(FJ_C6_PAD(FJ_C6_SCK_GPIO)));
	writel(FJ_C6_FUNCSEL_PIO2 | FJ_C6_OUTOVER_INVERT, io(FJ_C6_GPIO_CTRL(FJ_C6_SCK_GPIO)));
	writel((saved_pad[2] & ~(FJ_C6_PAD_ISO | FJ_C6_PAD_OD)) | FJ_C6_PAD_IE, io(FJ_C6_PAD(FJ_C6_MOSI_GPIO)));
	writel(FJ_C6_FUNCSEL_PIO2, io(FJ_C6_GPIO_CTRL(FJ_C6_MOSI_GPIO)));
}

static void give_pins(void)
{
	unsigned int k;

	writel(CS_BIT, io(FJ_C6_SIO_BASE + FJ_C6_SIO_HI_OE_CLR));
	for (k = 0; k < ARRAY_SIZE(fj_c6_pins); k++) {
		writel(saved_ctrl[k], io(FJ_C6_GPIO_CTRL(fj_c6_pins[k])));
		writel(saved_pad[k], io(FJ_C6_PAD(fj_c6_pins[k])));
	}
}

/*
 * The program loaded, the pins taken and the state machine started, SCK at FJ_C6_DIV256; MISO bypasses PIO2's input
 * synchronizer (its two-cycle delay is a quarter of a bit at 18 MHz).
 */
int fj_c6_open(void)
{
	unsigned int k;

	if (opened)
		return -EBUSY;
	writel(BIT(FJ_C6_SM), pio(FJ_C6_ALIAS_CLR + FJ_C6_PIO_CTRL));
	for (k = 0; k < FJ_C6_PIO_LEN; k++)	/* JMPs (opcode 0) are relocated to the slot */
		writel(fj_c6_program[k] + ((fj_c6_program[k] >> 13) == 0 ? FJ_C6_PIO_OFF : 0),
		       pio(FJ_C6_PIO_INSTR_MEM(FJ_C6_PIO_OFF + k)));
	writel(FJ_C6_DIV256 << 8, sm(FJ_C6_SM_CLKDIV));
	writel(((FJ_C6_PIO_OFF + FJ_C6_PIO_WRAP_TOP) << 12) | ((FJ_C6_PIO_OFF + FJ_C6_PIO_WRAP_BOTTOM) << 7),
	       sm(FJ_C6_SM_EXECCTRL));
	writel(FJ_C6_PIO_SHIFTCTRL, sm(FJ_C6_SM_SHIFTCTRL));
	writel(FJ_C6_PIO_PINCTRL, sm(FJ_C6_SM_PINCTRL));
	take_pins();
	writel(BIT(FJ_C6_MISO), pio(FJ_C6_ALIAS_SET + FJ_C6_PIO_INPUT_SYNC_BYPASS));
	/* SCK and MOSI as the state machine's outputs: a forced `set pindirs, 1` with the SET window on each in turn */
	writel((1u << 26) | (FJ_C6_SCK << 5), sm(FJ_C6_SM_PINCTRL));
	writel(FJ_C6_PIO_SET_PINDIRS_1, sm(FJ_C6_SM_INSTR));
	writel((1u << 26) | (FJ_C6_MOSI << 5), sm(FJ_C6_SM_PINCTRL));
	writel(FJ_C6_PIO_SET_PINDIRS_1, sm(FJ_C6_SM_INSTR));
	writel(FJ_C6_PIO_PINCTRL, sm(FJ_C6_SM_PINCTRL));
	while (!(readl(pio(FJ_C6_PIO_FSTAT)) & FSTAT_RXEMPTY))
		readl(pio(FJ_C6_PIO_RXF(FJ_C6_SM)));			/* nothing stale in the RX FIFO */
	writel(BIT(FJ_C6_SM) << 4 | BIT(FJ_C6_SM) << 8, pio(FJ_C6_ALIAS_SET + FJ_C6_PIO_CTRL));	/* the restarts */
	writel(FJ_C6_PIO_OFF, sm(FJ_C6_SM_INSTR));				/* jmp to the program */
	writel(BIT(FJ_C6_SM), pio(FJ_C6_ALIAS_SET + FJ_C6_PIO_CTRL));
	opened = true;
	return 0;
}

void fj_c6_close(void)
{
	if (!opened)
		return;
	writel(BIT(FJ_C6_SM), pio(FJ_C6_ALIAS_CLR + FJ_C6_PIO_CTRL));
	writel(BIT(FJ_C6_MISO), pio(FJ_C6_ALIAS_CLR + FJ_C6_PIO_INPUT_SYNC_BYPASS));
	give_pins();
	opened = false;
}
