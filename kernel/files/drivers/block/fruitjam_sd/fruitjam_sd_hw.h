/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The Fruit Jam's SD card wiring and the RP2350 blocks the engine (fruitjam_sd.c) drives, as inline register
 * accesses: the card on GPIO34-39 (CLK 34, CMD 35, DAT0-3 36-39; the card-detect switch on GPIO33 is not read),
 * PIO1's state machines 1 and 2 with instruction slots 4-27, DMA channels 0 and 12 and the DMA's interrupt 1, and
 * SIO for the bit-banged paths. Register offsets and fields are the RP2350 datasheet's (PIO chapter 11, DMA 12.6,
 * GPIO 9, resets 7.5, the XIP cache 4.4).
 *
 * The engine sets up what it uses itself, and owns nothing it did not set up: fj_hw_acquire() takes PIO1, the DMA,
 * IO_BANK0 and PADS_BANK0 out of reset if a boot loader left them in it (never into reset: PIO1's state machine 0
 * may be driving the board's LEDs), sets PIO1's GPIO window to GPIO16-47 unless another state machine already runs
 * in the other window, and refuses state machines and DMA channels that are already running.
 */
#ifndef FRUITJAM_SD_HW_LINUX_H
#define FRUITJAM_SD_HW_LINUX_H

#include <linux/io.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/of.h>
#include <linux/types.h>
#include <asm/cacheflush.h>
#include "fruitjam_sd_rx_instr.h"
#include "fruitjam_sd_tx_instr.h"
#include "fruitjam_sd_cmd_instr.h"
extern u32 fj_sd_pio_tx_diag;

/* Fixed RP2350B addresses. */
#define FJ_SIO_BASE         0xd0000000ul
#define FJ_IO_BANK0_BASE    0x40028000ul
#define FJ_PADS_BANK0_BASE  0x40038000ul
#define FJ_RESETS_BASE      0x40020000ul
#define FJ_PIO1_BASE        0x50300000ul
#define FJ_DMA_BASE         0x50000000ul

#define FJ_RESETS_RESET        0x00u
#define FJ_RESETS_RESET_DONE   0x08u
#define FJ_REG_ALIAS_CLR       0x3000u	/* the atomic clear alias of a peripheral register */
#define FJ_RESET_DMA           (1u << 2)
#define FJ_RESET_IO_BANK0      (1u << 6)
#define FJ_RESET_PADS_BANK0    (1u << 9)
#define FJ_RESET_PIO1          (1u << 12)
#define FJ_SD_RESETS           (FJ_RESET_DMA | FJ_RESET_IO_BANK0 | FJ_RESET_PADS_BANK0 | FJ_RESET_PIO1)
#define FJ_RESET_US            1000u

#define FJ_PIO_CTRL            0x00u
#define FJ_PIO_FDEBUG          0x08u
#define FJ_PIO_TXF0            0x10u
#define FJ_PIO_RXF0            0x20u
#define FJ_PIO_INSTR_MEM0      0x48u
#define FJ_PIO_SM0_CLKDIV      0xc8u
#define FJ_PIO_SM_STRIDE       0x18u
#define FJ_PIO_GPIOBASE        0x168u
#define FJ_PIO_SM_ENABLE_ALL   0xfu

#define FJ_DMA_CH_STRIDE       0x40u
#define FJ_DMA_CHAN_ABORT      0x464u
#define FJ_DMA_AL1_CTRL        0x10u
#define FJ_DMA_AL1_COUNT_TRIG  0x1cu
#define FJ_DMA_AL3_CTRL        0x30u
#define FJ_DMA_INTE1           0x414u	/* DMA_IRQ_1: a stream block's completion */
#define FJ_DMA_INTS1           0x41cu
#define FJ_DMA_CTRL_EN         1u
#define FJ_DMA_CTRL_SIZE_32    (2u << 2)
#define FJ_DMA_CTRL_INCR_READ  (1u << 4)
#define FJ_DMA_CTRL_INCR_WRITE (1u << 6)
#define FJ_DMA_CTRL_RING_SIZE(n) ((u32)(n) << 8)
#define FJ_DMA_CTRL_RING_WRITE (1u << 12)
#define FJ_DMA_CTRL_CHAIN_TO(c) ((u32)(c) << 13)
#define FJ_DMA_CTRL_TREQ(s)    ((u32)(s) << 17)
#define FJ_DMA_CTRL_IRQ_QUIET  (1u << 23)
#define FJ_DMA_CTRL_BUSY       (1u << 26)
#define FJ_DMA_ERR_W1C         (0x40000000u | 0x20000000u)	/* READ_ERROR | WRITE_ERROR */
#define FJ_DREQ_FORCE          63u

#define FJ_SD_CLK_PIN   34u
#define FJ_SD_CMD_PIN   35u
#define FJ_SD_DAT0_PIN  36u
#define FJ_SD_GPIO_BASE 16u		/* PIO1's window, GPIO16-47: the card's pins are its 18-23 */
#define FJ_SD_SM        1
#define FJ_SD_DMA_CH    0
#define FJ_SD_DMA_CHAIN 12u		/* re-arms DMA 0 from a control block between stream blocks */
#define FJ_SD_DMA_CB_SRAM 0x2007b120u	/* one 16-byte control block, just after the captures (fruitjam_sd.c) */
#define FJ_SD_DMA_CB_BYTES 16u
#define FJ_SD_PROG_OFF  12		/* the receiver's and the transmitter's slots, 12 up to 27 */
#define FJ_DREQ_PIO1_RX1 13u
#define FJ_DREQ_PIO1_TX1 9u
#define FJ_FUNCSEL_SIO   5u
#define FJ_FUNCSEL_PIO1  7u

/*
 * The receiver loaded at offset is state: the shipped autopush build of 4, 2 and 1 at divider 3.25 (rx_count 0 until
 * acquire sets it), or a high-speed build at divider 1 pushing after its sample. Acquire, the transmitter's restore
 * and a timing change all load the one held here.
 */
struct fj_sd_hw {
	int sm, dma;
	unsigned int offset;
	u16 rx[FRUITJAM_SD_RX_BUILD_MAX];
	unsigned int rx_count, rx_wrap_target, rx_wrap;
	u32 rx_clkdiv, rx_shiftctrl;
	u16 tx[FRUITJAM_SD_TX_INSTR_COUNT];	/* the transmitter overlaid on the receiver for a write */
	u32 tx_clkdiv;				/* 0 until acquire: the shipped one */
	bool cmd_loaded;			/* the command machine on state machine 2 */
};

/*
 * Linux's memory is the PSRAM, in the cached XIP window (PHYS_OFFSET 0x11000000). The DMA's accesses are not
 * coherent with the XIP cache there, so a DMA source in PSRAM is read through the XIP_NOCACHE_NOALLOC alias
 * (+0x04000000).
 */
#define FJ_XIP_BASE            0x10000000ul
#define FJ_XIP_END             0x14000000ul
#define FJ_XIP_NOCACHE_OFF     0x04000000ul
#define FJ_XIP_MAINT_BASE      0x18000000ul	/* the cache's maintenance window: an access is an operation */
#define FJ_XIP_LINE            8ul
#define FJ_XIP_OP_INVALIDATE   2ul		/* invalidate by address, in the access's low bits */

static inline void *fj_psram_nocache(void *p)
{
	unsigned long a = (unsigned long)p;

	if (a >= FJ_XIP_BASE && a < FJ_XIP_END)
		return (void *)(a + FJ_XIP_NOCACHE_OFF);
	return p;
}
static inline const void *fj_psram_nocache_c(const void *p)
{
	return fj_psram_nocache((void *)(uintptr_t)p);
}

/*
 * The read decode's destination. A sector in the XIP window that the decode writes whole, in whole cache lines, has
 * its lines discarded and is written through the uncached alias: a store into a fresh page through the cache first
 * fills its line from PSRAM, and the sector's 512 bytes are cheaper as one burst past it. Anything else is written
 * where it is. The lines are discarded, not cleaned, because every byte of them is about to be written.
 */
static inline u8 *fj_hw_out_prepare(u8 *out)
{
	unsigned long a = (unsigned long)out, off;

	if (a < FJ_XIP_BASE || a >= FJ_XIP_END - 512 || (a & (FJ_XIP_LINE - 1)))
		return out;
	for (off = a - FJ_XIP_BASE; off < a - FJ_XIP_BASE + 512; off += FJ_XIP_LINE)
		__raw_writeb(0, (void __iomem *)(FJ_XIP_MAINT_BASE + off + FJ_XIP_OP_INVALIDATE));
	mb();	/* every line is discarded before the first store through the alias */
	return (u8 *)(a + FJ_XIP_NOCACHE_OFF);
}
/* ...and its stores complete before anything reads the sector through the cache. */
static inline void fj_hw_out_done(void) { mb(); }

static inline void __iomem *fj_pio1(void) { return (void __iomem *)FJ_PIO1_BASE; }
static inline void __iomem *fj_dma_ch(unsigned int ch)
{
	return (void __iomem *)(FJ_DMA_BASE + (unsigned long)ch * FJ_DMA_CH_STRIDE);
}
static inline void __iomem *fj_sm(unsigned int sm)
{
	return (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_SM0_CLKDIV + sm * FJ_PIO_SM_STRIDE);
}

static inline u64 fj_hw_now(void)
{
	return (u64)ktime_to_us(ktime_get());
}

/*
 * clk_sys, which clocks PIO1 and so every bit's period, as the device tree's /sysclk gives it (the boot stub sets it,
 * and the kernel's delays read the same node); 0 when the node says nothing. The engine runs only at 324 MHz, the
 * rate its dividers and its high-speed ladder are counted in.
 */
static inline u32 fj_hw_sys_hz(void)
{
	static u32 hz;
	struct device_node *np;

	if (hz)
		return hz;
	np = of_find_node_by_path("/sysclk");
	if (np) {
		of_property_read_u32(np, "clock-frequency", &hz);
		of_node_put(np);
	}
	return hz;
}

static inline void fj_hw_delay2(void) { udelay(2); }
/*
 * The data rate's edge, after identification: __delay() counts the kernel's delay timer, the core's own cycles at
 * clk_sys when the machine found DWT's counter (rp2350.c), so 24 is about 74 ns plus the call. ndelay() is udelay(1)
 * on this arch. The card takes 25 MHz at default speed, so a few hundred nanoseconds a half-period is generous.
 */
static inline void fj_hw_delay_data(void) { __delay(24); }

static inline void fj_pad_ie_pu(u32 pin)
{
	void __iomem *pad = (void __iomem *)(FJ_PADS_BANK0_BASE + 0x04u + pin * 4u);
	u32 v = readl(pad);

	v &= ~0x100u; /* clear ISO */
	v &= ~0x04u;  /* clear PDE (reset default); DAT0 busy needs a real pull-up */
	v |= 0x40u | 0x08u; /* IE | PUE */
	writel(v, pad);
}

static inline void fj_gpio_funcsel(u32 pin, u32 func)
{
	void __iomem *ctrl = (void __iomem *)(FJ_IO_BANK0_BASE + 0x04u + pin * 8u);

	writel(func, ctrl);
}

/* RP2350 SIO: GPIO0-31 use the low bank, GPIO32-47 the HI bank (the card's pins are 34-39). */
static inline void fj_gpio_oe_set(u32 pin)
{
	u32 bit = 1u << (pin & 31);
	u32 off = pin >= 32u ? 0x3cu : 0x38u; /* HI_OE_SET : OE_SET */

	writel(bit, (void __iomem *)(FJ_SIO_BASE + off));
}

static inline void fj_gpio_oe_clr(u32 pin)
{
	u32 bit = 1u << (pin & 31);
	u32 off = pin >= 32u ? 0x44u : 0x40u; /* HI_OE_CLR : OE_CLR */

	writel(bit, (void __iomem *)(FJ_SIO_BASE + off));
}

static inline void fj_gpio_put(u32 pin, bool level)
{
	u32 bit = 1u << (pin & 31);
	u32 off;

	if (pin >= 32u)
		off = level ? 0x1cu : 0x24u; /* HI_OUT_SET / HI_OUT_CLR */
	else
		off = level ? 0x18u : 0x20u; /* OUT_SET / OUT_CLR */
	writel(bit, (void __iomem *)(FJ_SIO_BASE + off));
}

static inline bool fj_gpio_get(u32 pin)
{
	u32 bit = 1u << (pin & 31);
	u32 off = pin >= 32u ? 0x08u : 0x04u; /* HI_IN : IN */

	return !!(readl((void __iomem *)(FJ_SIO_BASE + off)) & bit);
}

static inline void fj_hw_clock(bool level) { fj_gpio_put(FJ_SD_CLK_PIN, level); }
static inline void fj_hw_cmd_put(bool level) { fj_gpio_put(FJ_SD_CMD_PIN, level); }
static inline void fj_hw_cmd_output(bool output)
{
	if (output)
		fj_gpio_oe_set(FJ_SD_CMD_PIN);
	else
		fj_gpio_oe_clr(FJ_SD_CMD_PIN);
}
static inline bool fj_hw_cmd_get(void) { return fj_gpio_get(FJ_SD_CMD_PIN); }

static inline bool fj_hw_dat0_get(void) { return fj_gpio_get(FJ_SD_DAT0_PIN); }

/* DAT0-3 bit-banged, for a write the PIO transmitter could not send (the read path leaves them SIO inputs). */
static inline void fj_hw_dat_put(u8 nibble)
{
	unsigned int lane;

	for (lane = 0; lane < 4; ++lane)
		fj_gpio_put(FJ_SD_DAT0_PIN + lane, (nibble >> lane) & 1u);
}

static inline void fj_hw_dat_output(bool output)
{
	unsigned int lane;

	for (lane = 0; lane < 4; ++lane) {
		u32 pin = FJ_SD_DAT0_PIN + lane;

		fj_gpio_funcsel(pin, FJ_FUNCSEL_SIO);
		if (output)
			fj_gpio_oe_set(pin);
		else
			fj_gpio_oe_clr(pin);
	}
}

static inline u8 fj_hw_dat_get(void)
{
	u8 n = 0;
	unsigned int lane;

	for (lane = 0; lane < 4; ++lane)
		if (fj_gpio_get(FJ_SD_DAT0_PIN + lane))
			n |= (u8)(1u << lane);
	return n;
}

static inline void fj_hw_wire_init(void)
{
	unsigned int pin;

	/* CMD and CLK bit-banged on SIO; DAT0-3 inputs with pull-ups. */
	fj_pad_ie_pu(FJ_SD_CLK_PIN);
	fj_pad_ie_pu(FJ_SD_CMD_PIN);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4; ++pin)
		fj_pad_ie_pu(pin);

	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_SIO);
	fj_gpio_funcsel(FJ_SD_CMD_PIN, FJ_FUNCSEL_SIO);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4; ++pin)
		fj_gpio_funcsel(pin, FJ_FUNCSEL_SIO);

	fj_gpio_put(FJ_SD_CLK_PIN, false);
	fj_gpio_oe_set(FJ_SD_CLK_PIN);
	fj_gpio_put(FJ_SD_CMD_PIN, true);
	fj_gpio_oe_set(FJ_SD_CMD_PIN);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4; ++pin)
		fj_gpio_oe_clr(pin);
}

static inline void fj_sm_disable(unsigned int sm)
{
	void __iomem *pio = fj_pio1();
	u32 ctrl = readl(pio + FJ_PIO_CTRL);

	writel(ctrl & ~(1u << sm), pio + FJ_PIO_CTRL);
}

static inline void fj_sm_enable(unsigned int sm)
{
	void __iomem *pio = fj_pio1();

	writel(readl(pio + FJ_PIO_CTRL) | (1u << sm), pio + FJ_PIO_CTRL);
}

static inline void fj_load_program(const struct fj_sd_hw *h)
{
	unsigned int i;
	void __iomem *mem = (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_INSTR_MEM0);

	/* A JMP's target is an absolute slot: the program's own targets are relocated by its offset. */
	for (i = 0; i < h->rx_count; ++i) {
		u16 instr = h->rx[i];

		if ((instr & 0xe000u) == 0)
			instr = (u16)(instr + h->offset);
		writel(instr, mem + 4u * (h->offset + i));
	}
}

#define FJ_SD_SHIFT_RX		((1u << 31) | (1u << 18))	/* FJOIN_RX, IN_SHIFTDIR right; PUSH_THRESH 0 = 32 */
#define FJ_SD_SHIFT_AUTOPUSH	(1u << 16)

/* The shipped receiver: clkdiv 3.25 = int 3, frac 64, four PIO slots = 13 SYS cycles a bit. */
static inline void fj_hw_rx_default(struct fj_sd_hw *h)
{
	unsigned int i;

	for (i = 0; i < FRUITJAM_SD_RX_INSTR_COUNT; ++i)
		h->rx[i] = fruitjam_sd_rx_instr[i];
	h->rx_count = FRUITJAM_SD_RX_INSTR_COUNT;
	h->rx_wrap_target = FRUITJAM_SD_RX_WRAP_TARGET;
	h->rx_wrap = FRUITJAM_SD_RX_WRAP;
	h->rx_clkdiv = (3u << 16) | (64u << 8);
	h->rx_shiftctrl = FJ_SD_SHIFT_RX | FJ_SD_SHIFT_AUTOPUSH;
}

/*
 * A high-speed build at divider 1 - a bit of `period` SYS cycles, `high` of them high, sampled `sample` after the
 * rise - pushing after its sample with autopush off (fruitjam_sd_rx_instr.h). False for a timing the build cannot
 * keep, the receiver held unchanged.
 */
static inline bool fj_hw_rx_timing(struct fj_sd_hw *h, unsigned int period, unsigned int high, unsigned int sample)
{
	unsigned int wt, wr, n = fruitjam_sd_rx_build(h->rx, period, high, sample, true, &wt, &wr);

	if (!n)
		return false;
	h->rx_count = n;
	h->rx_wrap_target = wt;
	h->rx_wrap = wr;
	h->rx_clkdiv = 1u << 16;
	h->rx_shiftctrl = FJ_SD_SHIFT_RX;
	return true;
}

/* The held receiver into the SM, disabled and at its entry: program, divider, wrap, shift and pins. */
static inline void fj_hw_rx_apply(struct fj_sd_hw *h)
{
	void __iomem *sm = fj_sm((unsigned int)h->sm);
	unsigned int rel_clk = FJ_SD_CLK_PIN - FJ_SD_GPIO_BASE;
	unsigned int rel_dat = FJ_SD_DAT0_PIN - FJ_SD_GPIO_BASE;

	fj_sm_disable((unsigned int)h->sm);
	fj_load_program(h);
	writel(h->rx_clkdiv, sm + 0x00);
	writel(((rel_dat & 0x1fu) << 24) |					/* JMP_PIN = DAT0 */
	       (((h->offset + h->rx_wrap) & 0x1fu) << 12) |
	       (((h->offset + h->rx_wrap_target) & 0x1fu) << 7), sm + 0x04);
	writel(h->rx_shiftctrl, sm + 0x08);
	writel((1u << 29) |							/* SIDESET_COUNT = 1 */
	       ((rel_dat & 0x1fu) << 15) |
	       ((rel_clk & 0x1fu) << 10), sm + 0x14);
	writel(h->offset & 0x1fu, sm + 0x10);					/* jmp to entry */
}

/* DMA: read PIO1 RXF[SM1], 32-bit, write-increment, DREQ PIO1_RX1, chained to itself; not enabled yet. */
static inline void fj_hw_rx_dma_setup(struct fj_sd_hw *h)
{
	void __iomem *dch = fj_dma_ch((unsigned int)h->dma);

	writel(0, dch + 0x00);	/* read_addr placeholder; set each transfer */
	writel(0, dch + 0x04);
	writel(0, dch + 0x08);
	writel((FJ_DREQ_PIO1_RX1 << 17) | (((u32)h->dma & 0xfu) << 13) |
	       (1u << 6) |	/* INCR_WRITE */
	       (2u << 2),	/* DATA_SIZE word */
	       dch + 0x0c);	/* CTRL_TRIG with EN=0 */
}

static inline void fj_hw_tx_default(struct fj_sd_hw *h);	/* with the transmitter, below */
static inline void fj_hw_cmd_load(struct fj_sd_hw *h);	/* with the command machine, below */

/*
 * The blocks out of reset. A block already out is left alone: the clear alias touches only the bits written, and
 * none is ever put into reset here.
 */
static inline bool fj_hw_unreset(void)
{
	void __iomem *resets = (void __iomem *)FJ_RESETS_BASE;
	u32 held = readl(resets + FJ_RESETS_RESET) & FJ_SD_RESETS;
	u64 end;

	if (held)
		writel(held, resets + FJ_REG_ALIAS_CLR + FJ_RESETS_RESET);
	end = fj_hw_now() + FJ_RESET_US;
	while ((readl(resets + FJ_RESETS_RESET_DONE) & FJ_SD_RESETS) != FJ_SD_RESETS)
		if (fj_hw_now() >= end)
			return false;
	return true;
}

static inline bool fj_hw_dma_ch_busy(unsigned int ch)
{
	return !!(readl(fj_dma_ch(ch) + 0x0c) & FJ_DMA_CTRL_BUSY);
}

/*
 * The engine's resources, set up from whatever the boot loader left: false, and nothing written but a block's reset
 * release, when one is already someone else's - PIO1 running a state machine with its window at GPIO0-31, one of
 * the engine's two state machines enabled, or one of its two DMA channels busy.
 */
static inline bool fj_hw_acquire(struct fj_sd_hw *h)
{
	void __iomem *pio = fj_pio1();
	u32 ctrl, gbase;

	if (!fj_hw_unreset())
		return false;
	ctrl = readl(pio + FJ_PIO_CTRL);
	gbase = readl(pio + FJ_PIO_GPIOBASE) & 0x1fu;
	if (ctrl & ((1u << FJ_SD_SM) | (1u << FRUITJAM_SD_CMD_SM)))
		return false;
	if (fj_hw_dma_ch_busy(FJ_SD_DMA_CH) || fj_hw_dma_ch_busy(FJ_SD_DMA_CHAIN))
		return false;
	if (gbase != FJ_SD_GPIO_BASE) {
		if (ctrl & FJ_PIO_SM_ENABLE_ALL)
			return false;
		writel(FJ_SD_GPIO_BASE, pio + FJ_PIO_GPIOBASE);
	}

	h->sm = FJ_SD_SM;
	h->dma = FJ_SD_DMA_CH;
	h->offset = FJ_SD_PROG_OFF;
	if (!h->rx_count)
		fj_hw_rx_default(h);
	if (!h->tx_clkdiv)
		fj_hw_tx_default(h);
	fj_hw_rx_apply(h);
	fj_hw_rx_dma_setup(h);
	fj_hw_cmd_load(h);
	return true;
}

static inline void fj_hw_stop(struct fj_sd_hw *h)
{
	fj_sm_disable((unsigned int)h->sm);
	/*
	 * CLK back to SIO, low and driven. PINCTRL's SIDESET_COUNT stays: clearing it left the next transfer without
	 * the PIO's clock (FJ_SD_DMA_TIMEOUT).
	 */
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_SIO);
	fj_gpio_put(FJ_SD_CLK_PIN, false);
	fj_gpio_oe_set(FJ_SD_CLK_PIN);
}

/*
 * The receiver made ready for a transfer: disabled, both FIFOs empty, X set from the given words (a block's count, or
 * CMD6's status block's: fruitjam_sd_rx_instr.h), restarted and at its entry.
 */
static inline void fj_hw_prepare_with(struct fj_sd_hw *h, const u16 *x_instr)
{
	void __iomem *pio = fj_pio1();
	void __iomem *sm = fj_sm((unsigned int)h->sm);
	u32 shift;
	unsigned int i;

	fj_sm_disable((unsigned int)h->sm);
	/* FJOIN_RX toggled twice: a change of the FIFOs' join empties both. */
	shift = readl(sm + 0x08);
	writel(shift ^ (1u << 31), sm + 0x08);
	writel(shift, sm + 0x08);
	/*
	 * X = a block's nibbles less one (fruitjam_sd_rx_instr.h): the transmitter leaves its own count there, so
	 * every read sets it, from an empty ISR - a stream leaves one part full. The restart below clears the ISR the
	 * constant was built in; X keeps it. An instruction written to SMx_INSTR runs at once, whatever the clock
	 * divider and whether the SM is enabled (RP2350 datasheet 11.5.7).
	 */
	for (i = 0; i < FRUITJAM_SD_RX_X_COUNT; ++i)
		writel(x_instr[i], sm + 0x10);
	/* CTRL's SM_RESTART bit (4 + sm) */
	writel(readl(pio + FJ_PIO_CTRL) | (1u << (4 + (unsigned int)h->sm)), pio + FJ_PIO_CTRL);
	writel(h->offset & 0x1fu, sm + 0x10); /* jmp to entry */
}

static inline void fj_hw_prepare(struct fj_sd_hw *h)
{
	fj_hw_prepare_with(h, fruitjam_sd_rx_x_instr);
}

/* The receiver set for CMD6's 64-byte status (145 nibbles, 19 words). */
static inline void fj_hw_prepare_status(struct fj_sd_hw *h)
{
	fj_hw_prepare_with(h, fruitjam_sd_rx_x_status_instr);
}

static inline bool fj_sm_exec_timeout(unsigned int sm, u32 instr, u64 timeout_us)
{
	void __iomem *s = fj_sm(sm);
	u64 end;

	/* An instruction written to SMx_INSTR runs at once; EXECCTRL's EXEC_STALLED says whether it has finished. */
	writel(instr, s + 0x10);
	end = fj_hw_now() + timeout_us;
	while (readl(s + 0x04) & (1u << 31)) {
		if (fj_hw_now() >= end)
			return false;
	}
	return true;
}

static inline void fj_sm_exec(unsigned int sm, u32 instr)
{
	(void)fj_sm_exec_timeout(sm, instr, 5000u);
}

/*
 * The clock pin is side-set by both PIO programs, and a side-set pin is only driven once the PIO's own pin direction
 * says so. That direction is set here, through the state machine, and nowhere else: the receiver's start did it and
 * the transmitter's did not, so a write as the first data transfer after init clocked nothing onto the wire and the
 * card never answered (FJ_SD_NO_RESPONSE, while the same write after any read succeeded). Both paths call this.
 */
static inline void fj_hw_clk_pindir_out(struct fj_sd_hw *h)
{
	void __iomem *s = fj_sm((unsigned int)h->sm);
	u32 pinctrl_saved = readl(s + 0x14);
	u32 execctrl_saved = readl(s + 0x04);
	unsigned int rel_clk = FJ_SD_CLK_PIN - FJ_SD_GPIO_BASE;

	writel(execctrl_saved & ~(1u << 17), s + 0x04); /* clear OUT_STICKY */
	writel((1u << 26) | ((rel_clk & 0x1fu) << 5), s + 0x14); /* SET_COUNT=1, SET_BASE=rel_clk */
	fj_sm_exec((unsigned int)h->sm, 0xe081u); /* SET PINDIRS, 1 */
	writel(pinctrl_saved, s + 0x14);
	writel(execctrl_saved, s + 0x04);
}

static inline void fj_hw_start(struct fj_sd_hw *h)
{
	fj_hw_clk_pindir_out(h);
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_PIO1);
	fj_sm_enable((unsigned int)h->sm);
}

static inline bool fj_hw_dma_busy(struct fj_sd_hw *h)
{
	return fj_hw_dma_ch_busy((unsigned int)h->dma);
}

static inline bool fj_hw_dma_aborting(struct fj_sd_hw *h)
{
	u32 abort = readl((void __iomem *)(FJ_DMA_BASE + FJ_DMA_CHAN_ABORT));

	return !!(abort & (1u << h->dma));
}

static inline void fj_hw_dma_abort(struct fj_sd_hw *h)
{
	writel(1u << h->dma, (void __iomem *)(FJ_DMA_BASE + FJ_DMA_CHAN_ABORT));
}

static inline void fj_hw_dma_disable(struct fj_sd_hw *h)
{
	void __iomem *dch = fj_dma_ch((unsigned int)h->dma);
	u32 ctrl = readl(dch + 0x0c);

	writel(ctrl & ~1u, dch + 0x0c);
}

static inline void fj_hw_dma_start(struct fj_sd_hw *h, u32 *capture, unsigned int words)
{
	void __iomem *dch = fj_dma_ch((unsigned int)h->dma);
	u32 rxf = FJ_PIO1_BASE + FJ_PIO_RXF0 + 4u * (unsigned int)h->sm;
	u32 ctrl = readl(dch + 0x0c);

	/*
	 * Sticky errors cleared and the channel enabled through AL1_CTRL, which does not trigger it, then the write
	 * address, then the transfer count through its triggering alias: no write can start the previous, partial
	 * descriptor.
	 */
	ctrl |= 0x40000000u | 0x20000000u | 1u; /* READ_ERROR | WRITE_ERROR | EN */
	writel(ctrl, dch + 0x10); /* AL1_CTRL */
	writel(rxf, dch + 0x00);  /* read_addr = RXF */
	writel((u32)(uintptr_t)capture, dch + 0x04);
	writel(words, dch + 0x1c); /* AL1_TRANS_COUNT_TRIG */
}

/*
 * A stream block's next capture. The CPU writes one 16-byte control block; channel FJ_SD_DMA_CHAIN copies it onto
 * DMA 0's alias 3, and the last word triggers DMA 0. The data channel stays chained to itself, so its registers are
 * still the finished transfer when the completion interrupt runs. CHAIN_TO on the chain channel is itself: the
 * reset value targets channel 0.
 */
static inline void fj_hw_dma_chain_fire(struct fj_sd_hw *h, u32 *capture, unsigned int words)
{
	u32 *cb = (u32 *)(uintptr_t)FJ_SD_DMA_CB_SRAM;
	void __iomem *ch = fj_dma_ch(FJ_SD_DMA_CHAIN);
	u32 rxf = FJ_PIO1_BASE + FJ_PIO_RXF0 + 4u * (unsigned int)h->sm;
	u32 ctrl = (FJ_DREQ_PIO1_RX1 << 17) | FJ_DMA_CTRL_CHAIN_TO(FJ_SD_DMA_CH) |
		   FJ_DMA_CTRL_INCR_WRITE | FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_EN | FJ_DMA_ERR_W1C;

	cb[0] = ctrl;
	cb[1] = (u32)(uintptr_t)capture;
	cb[2] = words;
	cb[3] = rxf;
	dmac_flush_range(cb, cb + 4);
	writel((u32)(uintptr_t)cb, ch + 0x00);
	writel(FJ_DMA_BASE + FJ_DMA_AL3_CTRL, ch + 0x04);
	writel(FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ | FJ_DMA_CTRL_INCR_WRITE |
	       FJ_DMA_CTRL_RING_WRITE | FJ_DMA_CTRL_RING_SIZE(4) |
	       FJ_DMA_CTRL_TREQ(FJ_DREQ_FORCE) | FJ_DMA_CTRL_CHAIN_TO(FJ_SD_DMA_CHAIN) |
	       FJ_DMA_CTRL_IRQ_QUIET | FJ_DMA_CTRL_EN | FJ_DMA_ERR_W1C,
	       ch + FJ_DMA_AL1_CTRL);
	writel(4, ch + FJ_DMA_AL1_COUNT_TRIG);
}

static inline void fj_hw_dma_chain_quiet(void)
{
	void __iomem *ch = fj_dma_ch(FJ_SD_DMA_CHAIN);
	u32 ctrl = readl(ch + 0x0c);

	writel(ctrl & ~FJ_DMA_CTRL_EN, ch + 0x0c);
	if (ctrl & FJ_DMA_CTRL_BUSY)
		writel(1u << FJ_SD_DMA_CHAIN, (void __iomem *)(FJ_DMA_BASE + FJ_DMA_CHAN_ABORT));
}

static inline void fj_hw_dma_stream_irq_on(void)
{
	void __iomem *inte = (void __iomem *)(FJ_DMA_BASE + FJ_DMA_INTE1);

	writel(readl(inte) | 1u, inte);
}

static inline bool fj_hw_dma_stream_irq(void)
{
	return !!(readl((void __iomem *)(FJ_DMA_BASE + FJ_DMA_INTS1)) & 1u);
}

static inline void fj_hw_dma_stream_ack(void)
{
	writel(1u, (void __iomem *)(FJ_DMA_BASE + FJ_DMA_INTS1));
}

/*
 * The transmitter's feed: PIO1 TXF[SM], read-increment, fixed write, DREQ TX. It is the receiver's channel; the lease
 * keeps reads and writes apart.
 */
static inline void fj_hw_dma_start_tx(struct fj_sd_hw *h, const u32 *words,
				      unsigned int nwords)
{
	void __iomem *dch = fj_dma_ch((unsigned int)h->dma);
	u32 txf = FJ_PIO1_BASE + FJ_PIO_TXF0 + 4u * (unsigned int)h->sm;
	u32 src = (u32)(uintptr_t)fj_psram_nocache_c(words);
	u32 dmactrl;

	/* TREQ TX1 | CHAIN_TO self | INCR_READ | DATA_SIZE word | EN */
	dmactrl = (FJ_DREQ_PIO1_TX1 << 17) |
		  (((u32)h->dma & 0xfu) << 13) |
		  (1u << 4) | (2u << 2) | 1u;
	dmactrl |= 0x40000000u | 0x20000000u; /* sticky error W1C bits */
	writel(dmactrl, dch + 0x10); /* AL1_CTRL (non-triggering) */
	writel(src, dch + 0x00);     /* read_addr = frame words */
	writel(txf, dch + 0x04);     /* write_addr = TXF (no incr) */
	writel(nwords, dch + 0x1c);  /* AL1_TRANS_COUNT_TRIG */
}

static inline u32 fj_hw_dma_moved(struct fj_sd_hw *h, const u32 *capture)
{
	u32 write_addr = readl(fj_dma_ch((unsigned int)h->dma) + 0x04);

	return (write_addr - (u32)(uintptr_t)capture) / 4u;
}

static inline u32 fj_hw_dma_remaining(struct fj_sd_hw *h)
{
	return readl(fj_dma_ch((unsigned int)h->dma) + 0x08) & 0x0fffffffu;
}

static inline bool fj_hw_dma_error(struct fj_sd_hw *h)
{
	return !!(readl(fj_dma_ch((unsigned int)h->dma) + 0x0c) & 0x80000000u);
}

static inline void fj_hw_release(struct fj_sd_hw *h)
{
	unsigned int i;

	if (h->sm >= 0) {
		fj_sm_disable((unsigned int)h->sm);
		/* the slots loaded, zeroed */
		for (i = 0; i < h->rx_count; ++i)
			writel(0, (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_INSTR_MEM0 +
						   4u * (h->offset + i)));
	}
	if (h->dma >= 0)
		fj_hw_dma_disable(h);
	if (h->cmd_loaded) {
		fj_sm_disable(FRUITJAM_SD_CMD_SM);
		for (i = 0; i < FRUITJAM_SD_CMD_INSTR_COUNT; ++i)
			writel(0, (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_INSTR_MEM0 + 4u * (FRUITJAM_SD_CMD_OFFSET + i)));
		h->cmd_loaded = false;
	}
	h->sm = -1;
	h->dma = -1;
}

/* ---- the card's commands on PIO1's state machine 2 (fruitjam_sd_cmd_instr.h) ---- */

#define FJ_PIO_FLEVEL		0x0cu
#define FJ_SD_CMD_REL		(FJ_SD_CMD_PIN - FJ_SD_GPIO_BASE)
#define FJ_SD_CLK_REL		(FJ_SD_CLK_PIN - FJ_SD_GPIO_BASE)
/* side-set CLK; SET, OUT and IN on CMD; one pin each */
#define FJ_SD_CMD_PINCTRL	(1u << 29 | 1u << 26 | 1u << 20 | FJ_SD_CMD_REL << 15 | FJ_SD_CLK_REL << 10 | \
				 FJ_SD_CMD_REL << 5 | FJ_SD_CMD_REL)
#define FJ_SD_CMD_PINCTRL_CLK	(1u << 26 | FJ_SD_CLK_REL << 5)	/* SET on CLK: its level and direction */
#define FJ_SD_CMD_SHIFT		(1u << 17 | 1u << 16)		/* MSB first both ways, autopull and autopush at 32 */
#define FJ_SD_CMD_PIO_US	100u	/* a command and 64 clocks of NCR take 7 us at 23 MHz */

/* The shipped build into words 4-11 and SM2 set up for it: divider 1, CMD the jump pin, wrapping 11 -> 4. */
static inline void fj_hw_cmd_load(struct fj_sd_hw *h)
{
	void __iomem *s = fj_sm(FRUITJAM_SD_CMD_SM);
	u16 w[FRUITJAM_SD_CMD_INSTR_COUNT];
	unsigned int i, n;

	n = fruitjam_sd_cmd_build(w, FRUITJAM_SD_CMD_OFFSET, FRUITJAM_SD_CMD_TX_LOW, FRUITJAM_SD_CMD_TX_HIGH,
				  FRUITJAM_SD_CMD_SAMPLE, FRUITJAM_SD_CMD_HIGH, FRUITJAM_SD_CMD_LOW);
	fj_sm_disable(FRUITJAM_SD_CMD_SM);
	for (i = 0; i < n; ++i)
		writel(w[i], (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_INSTR_MEM0 + 4u * (FRUITJAM_SD_CMD_OFFSET + i)));
	writel(1u << 16, s + 0x00);
	writel(FJ_SD_CMD_REL << 24 | (FRUITJAM_SD_CMD_OFFSET + FRUITJAM_SD_CMD_WRAP) << 12 | FRUITJAM_SD_CMD_OFFSET << 7,
	       s + 0x04);
	writel(FJ_SD_CMD_SHIFT, s + 0x08);
	writel(FJ_SD_CMD_PINCTRL, s + 0x14);
	h->cmd_loaded = n == FRUITJAM_SD_CMD_INSTR_COUNT;
}

/*
 * One command with a 48-bit response through the machine: 1 with the response's six bytes, 0 when no start bit came
 * by the deadline, -1 when the machine is not loaded. CLK and CMD are the machine's for the command and SIO's again
 * after it - the clock low, the line released - as the bit-banged path leaves them. X, Y and the line are set by
 * instructions written to SMx_INSTR, which run at once whether the machine is enabled or not.
 */
static inline int fj_hw_cmd_pio(struct fj_sd_hw *h, const u8 frame[6], u8 resp[6])
{
	void __iomem *pio = fj_pio1(), *s = fj_sm(FRUITJAM_SD_CMD_SM);
	void __iomem *txf = pio + FJ_PIO_TXF0 + 4u * FRUITJAM_SD_CMD_SM;
	void __iomem *rxf = pio + FJ_PIO_RXF0 + 4u * FRUITJAM_SD_CMD_SM;
	u32 shift, r0, r1;
	u64 v, end;
	unsigned int i;
	int got = 0;

	if (!h->cmd_loaded)
		return -1;
	fj_sm_disable(FRUITJAM_SD_CMD_SM);
	shift = readl(s + 0x08);			/* both FIFOs emptied: FJOIN_RX toggled twice */
	writel(shift ^ (1u << 31), s + 0x08);
	writel(shift, s + 0x08);
	writel(readl(pio + FJ_PIO_CTRL) | 1u << (4 + FRUITJAM_SD_CMD_SM), pio + FJ_PIO_CTRL);	/* ISR, OSR, delay */
	writel(FJ_SD_CMD_PINCTRL_CLK, s + 0x14);
	writel(0xe000, s + 0x10);			/* set pins, 0: the clock low */
	writel(0xe081, s + 0x10);			/* set pindirs, 1 */
	writel(FJ_SD_CMD_PINCTRL, s + 0x14);
	writel(0xe001, s + 0x10);			/* set pins, 1: the line high */
	writel(0xe081, s + 0x10);			/* set pindirs, 1 */
	writel(47u << 24 | 46u << 16 | (u32)frame[0] << 8 | frame[1], txf);
	writel(0x80a0, s + 0x10);			/* pull block */
	writel(0x6028, s + 0x10);			/* out x, 8: the command's bits less one */
	writel(0x6048, s + 0x10);			/* out y, 8: the response's after its start, less one */
	writel((u32)frame[2] << 24 | (u32)frame[3] << 16 | (u32)frame[4] << 8 | frame[5], txf);
	writel(FRUITJAM_SD_CMD_OFFSET, s + 0x10);	/* jmp to the machine */
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_PIO1);
	fj_gpio_funcsel(FJ_SD_CMD_PIN, FJ_FUNCSEL_PIO1);
	fj_sm_enable(FRUITJAM_SD_CMD_SM);
	end = fj_hw_now() + FJ_SD_CMD_PIO_US;
	for (;;) {
		/*
		 * The clock read before the level: a thread preempted between a level read and the clock read would
		 * find the deadline past with the response in the FIFO and call it lost. Read in this order, a
		 * response in by the deadline counts.
		 */
		bool late = fj_hw_now() >= end;

		if ((readl(pio + FJ_PIO_FLEVEL) >> (8 * FRUITJAM_SD_CMD_SM + 4) & 15u) >= 2)
			break;
		if (late)
			goto out;
	}
	r0 = readl(rxf);
	r1 = readl(rxf);
	v = (u64)r0 << 15 | (r1 & 0x7fffu);		/* bits 1-47, the start bit's 0 above them */
	for (i = 0; i < 6; ++i)
		resp[i] = (u8)(v >> (40 - 8 * i));
	got = 1;
out:
	fj_sm_disable(FRUITJAM_SD_CMD_SM);
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_SIO);
	fj_gpio_funcsel(FJ_SD_CMD_PIN, FJ_FUNCSEL_SIO);
	return got;
}

/* ---- the transmitter, overlaid on state machine 1 for a write ---- */

/* The shipped transmitter: the build of 2 and 2 at divider 3.25, 13 SYS cycles a bit. */
static inline void fj_hw_tx_default(struct fj_sd_hw *h)
{
	unsigned int i;

	for (i = 0; i < FRUITJAM_SD_TX_INSTR_COUNT; ++i)
		h->tx[i] = fruitjam_sd_tx_instr[i];
	h->tx_clkdiv = (3u << 16) | (64u << 8);
}

/* A build at divider 1: `low` SYS cycles of setup before the card's rising edge, `high` of hold. */
static inline bool fj_hw_tx_timing(struct fj_sd_hw *h, unsigned int low, unsigned int high)
{
	u16 w[FRUITJAM_SD_TX_INSTR_COUNT];
	unsigned int i;

	if (fruitjam_sd_tx_build(w, low, high) != FRUITJAM_SD_TX_INSTR_COUNT)
		return false;
	for (i = 0; i < FRUITJAM_SD_TX_INSTR_COUNT; ++i)
		h->tx[i] = w[i];
	h->tx_clkdiv = 1u << 16;
	return true;
}

static inline void fj_load_tx_program(const struct fj_sd_hw *h)
{
	unsigned int i;
	void __iomem *mem = (void __iomem *)(FJ_PIO1_BASE + FJ_PIO_INSTR_MEM0);

	for (i = 0; i < FRUITJAM_SD_TX_INSTR_COUNT; ++i) {
		u16 instr = h->tx[i];

		/* JMP class (bits 15:13 == 000): relocate absolute targets. */
		if ((instr & 0xe000u) == 0)
			instr = (u16)(instr + h->offset);
		writel(instr, mem + 4u * (h->offset + i));
	}
}

static inline void fj_hw_tx_restore_rx(struct fj_sd_hw *h)
{
	fj_hw_rx_apply(h);
	fj_hw_rx_dma_setup(h);
}

/*
 * A packed write frame shifted out through state machine 1: the first FIFO word is the count, nibbles less one, for
 * the program's `out x, 32` (autopull), then the DMA feeds the 131 data words. The count goes through the FIFO, not
 * an executed PULL: an executed PULL stalled on the board.
 */
static inline bool fj_hw_tx_shift_frame(struct fj_sd_hw *h, const u32 *words,
					unsigned int nwords, unsigned int nibbles)
{
	void __iomem *pio = fj_pio1();
	void __iomem *sm;
	u32 clkdiv, execctrl, shiftctrl, pinctrl;
	u32 txf = FJ_PIO1_BASE + FJ_PIO_TXF0 + 4u * (unsigned int)h->sm;
	unsigned int rel_clk = FJ_SD_CLK_PIN - FJ_SD_GPIO_BASE;
	unsigned int rel_dat = FJ_SD_DAT0_PIN - FJ_SD_GPIO_BASE;
	unsigned int park = (h->offset + FRUITJAM_SD_TX_OFFSET_PARK) & 0x1fu;
	u64 deadline;
	bool finished = false;
	unsigned int pin;

	fj_sd_pio_tx_diag = 0;

	if (!h || h->sm < 0 || !words ||
	    nwords != FRUITJAM_SD_TX_FRAME_WORDS ||
	    nibbles != FRUITJAM_SD_TX_FRAME_NIBBLES) {
		fj_sd_pio_tx_diag = 0x100u;
		return false;
	}

	if (h->dma >= 0)
		fj_hw_dma_abort(h);
	fj_sm_disable((unsigned int)h->sm);
	fj_load_tx_program(h);

	clkdiv = h->tx_clkdiv;
	execctrl = ((park & 0x1fu) << 12) | ((park & 0x1fu) << 7);
	/* FJOIN_TX | OUT right | AUTOPULL */
	shiftctrl = (1u << 30) | (1u << 19) | (1u << 17);
	pinctrl = (1u << 29) | (4u << 26) | (4u << 20) |
		  ((rel_dat & 0x1fu) << 15) |
		  ((rel_clk & 0x1fu) << 10) |
		  ((rel_dat & 0x1fu) << 5) |
		  (rel_dat & 0x1fu);

	sm = fj_sm((unsigned int)h->sm);
	writel(clkdiv, sm + 0x00);
	writel(execctrl, sm + 0x04);
	writel(shiftctrl, sm + 0x08);
	writel(pinctrl, sm + 0x14);

	shiftctrl = readl(sm + 0x08);
	writel(shiftctrl ^ (1u << 30), sm + 0x08);
	writel(shiftctrl, sm + 0x08);
	writel(readl(pio + FJ_PIO_CTRL) | (1u << (8 + (unsigned int)h->sm)) |
	       (1u << (4 + (unsigned int)h->sm)), pio + FJ_PIO_CTRL);

	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_PIO1);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4u; ++pin)
		fj_gpio_funcsel(pin, FJ_FUNCSEL_PIO1);

	/* Count word, then PC at entry, then run - autopull feeds `out x, 32`. */
	writel((u32)(nibbles - 1u), (void __iomem *)txf);
	{
		u32 flevel = readl(pio + 0x0cu);
		u32 tx_lvl = (flevel >> (8u * (unsigned int)h->sm)) & 0xfu;

		fj_sd_pio_tx_diag |= (tx_lvl & 0xfu) << 8;
		if ((readl(pio + 0x04u) >> (24 + (unsigned int)h->sm)) & 1u)
			fj_sd_pio_tx_diag |= 16u;
	}
	/*
	 * The entry is set by a jmp written to SMx_INSTR (0x10), as fj_hw_prepare() and fj_hw_tx_restore_rx() do.
	 * SMx_ADDR (0x0c) is read-only: written there, the jmp did nothing, and the state machine started wherever
	 * the receiver had left its PC, so after a read the first attempt ran out its 200 ms park deadline and only
	 * the retry made the write.
	 */
	writel(h->offset & 0x1fu, sm + 0x10u);
	fj_hw_clk_pindir_out(h);               /* the side-set clock must be an output before the SM runs */
	fj_sm_enable((unsigned int)h->sm);
	/*
	 * The state machine must pull the count word before the DMA feeds data. The TX FIFO level says when it has,
	 * a few PIO cycles after enable, so this polls it, bounded, in place of a fixed 500 us spin that cost more
	 * than the frame itself.
	 */
	{
		u64 settle = fj_hw_now() + 500u;

		while (fj_hw_now() < settle &&
		       ((readl(pio + 0x0cu) >> (8u * (unsigned int)h->sm)) & 0xfu) != 0u)
			;
	}

	/* The data words, fed by the DMA (DREQ TX); a timeout or an error falls to fail_restore, and SIO sends. */
	if (h->dma < 0) {
		fj_sd_pio_tx_diag |= 32u;
		goto fail_restore;
	}
	fj_hw_dma_start_tx(h, words, nwords);
	deadline = fj_hw_now() + 200000u;
	while (fj_hw_dma_busy(h)) {
		if (fj_hw_now() >= deadline || fj_hw_dma_error(h)) {
			fj_sd_pio_tx_diag |= 32u;
			if (fj_hw_dma_error(h))
				fj_sd_pio_tx_diag |= 64u;
			fj_hw_dma_abort(h);
			goto fail_restore;
		}
	}
	/*
	 * BUSY clear: only a sticky DMA error fails here. A nonzero TRANS_COUNT after the transfer was a false
	 * residual; the wait for park below settles it.
	 */
	if (fj_hw_dma_error(h)) {
		fj_sd_pio_tx_diag |= 32u | 64u;
		fj_hw_dma_abort(h);
		goto fail_restore;
	}
	if (fj_hw_dma_remaining(h) != 0)
		fj_sd_pio_tx_diag |= 128u; /* note residual count; still try park */

	/* After the DMA has paced every word, the state machine is given time to reach park. */
	deadline = fj_hw_now() + 200000u;
	while (fj_hw_now() < deadline) {
		u32 pc = readl(sm + 0x0cu) & 0x1fu;

		if (pc == park) {
			finished = true;
			break;
		}
	}
	if (!finished)
		fj_sd_pio_tx_diag |= 8u;

	fj_sm_disable((unsigned int)h->sm);
	if (h->dma >= 0)
		fj_hw_dma_disable(h);
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_SIO);
	fj_gpio_put(FJ_SD_CLK_PIN, false);
	fj_gpio_oe_set(FJ_SD_CLK_PIN);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4u; ++pin) {
		fj_gpio_funcsel(pin, FJ_FUNCSEL_SIO);
		fj_gpio_oe_clr(pin);
	}
	fj_hw_tx_restore_rx(h);
	return finished;

fail_restore:
	fj_sm_disable((unsigned int)h->sm);
	if (h->dma >= 0)
		fj_hw_dma_disable(h);
	fj_gpio_funcsel(FJ_SD_CLK_PIN, FJ_FUNCSEL_SIO);
	fj_gpio_put(FJ_SD_CLK_PIN, false);
	fj_gpio_oe_set(FJ_SD_CLK_PIN);
	for (pin = FJ_SD_DAT0_PIN; pin < FJ_SD_DAT0_PIN + 4u; ++pin) {
		fj_gpio_funcsel(pin, FJ_FUNCSEL_SIO);
		fj_gpio_oe_clr(pin);
	}
	fj_hw_tx_restore_rx(h);
	return false;
}

static inline void fj_hw_info(struct fj_sd_hw *h, struct fruitjam_sd_info *i)
{
	void __iomem *sm;

	i->dma_channel = h->dma;
	i->pio_index = 1;
	i->gpio_base = FJ_SD_GPIO_BASE;
	i->program_offset = h->offset;
	i->dat0_pin = FJ_SD_DAT0_PIN;
	i->clock_pin = FJ_SD_CLK_PIN;
	i->jmp_pin = FJ_SD_DAT0_PIN;
	i->sys_hz = fj_hw_sys_hz();
	if (h->sm < 0)
		return;
	i->sm = (unsigned int)h->sm;
	sm = fj_sm((unsigned int)h->sm);
	i->clkdiv_raw = readl(sm + 0x00);
	i->clkdiv_256 = i->clkdiv_raw >> 8;
	/* no 64-bit division: clkdiv_256 is always a multiple of 64 */
	i->derived_sd_hz = (i->clkdiv_256 >= 64) ?
		(i->sys_hz / (i->clkdiv_256 >> 6)) : 0;
}

#endif /* FRUITJAM_SD_HW_LINUX_H */
