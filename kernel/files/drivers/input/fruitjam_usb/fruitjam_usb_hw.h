/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam PIO-USB host: fixed RP2350B bindings, no SDK.
 *
 * PIO0 is the USB host's alone (GPIO base 0): TX on SM0 (words 0-1), the ACK
 * handshake on SM2 (words 5-19), and the two run meters, SM1 on D+ and SM3 on
 * D-, sharing words 20-27. In PIO2 the host has SM0 only, the 1 ms frame clock,
 * at words 0-11; the ESP32-C6 link has PIO2 SM2 at words 20-22. Every write to
 * a PIO CTRL register goes through the atomic SET and CLR aliases, so it never
 * touches another state machine's bits.
 *
 * DMA channels: 1 (TX), 2 (D+'s runs), 11 (D-'s runs), 6 (ACK), 7 (the frame
 * tick) and 8 (SOF). The display has 3, 4, 5, 9 and 10, the SD card 0 and 12,
 * the ESP32-C6 14 and 15.
 *
 * Pins: D+ GPIO1, D- GPIO2, USBH_PWR GPIO11.
 */
#ifndef FJ_USB_HW_H
#define FJ_USB_HW_H

#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/types.h>

#define FJ_USB_PIO0_BASE	0x50200000ul
#define FJ_USB_DMA_BASE		0x50000000ul
#define FJ_USB_SIO_BASE		0xd0000000ul
#define FJ_USB_IO_BANK0_BASE	0x40028000ul
#define FJ_USB_PADS_BANK0_BASE	0x40038000ul
#define FJ_USB_RESETS_BASE	0x40020000ul

/* a peripheral register's atomic aliases: XOR, SET and CLR */
#define FJ_USB_ALIAS_XOR	0x1000u
#define FJ_USB_ALIAS_SET	0x2000u
#define FJ_USB_ALIAS_CLR	0x3000u

#define FJ_USB_DP_PIN		1u
#define FJ_USB_DM_PIN		2u
#define FJ_USB_VBUS_PIN		11u
#define FJ_USB_FUNCSEL_PIO0	6u
#define FJ_USB_FUNCSEL_SIO	5u

#define FJ_USB_TX_SM		0u
#define FJ_USB_RX_SM		1u	/* the run meter on D+ */
#define FJ_USB_RXM_SM		3u	/* the run meter on D-: the same words, its own jump pin */
#define FJ_USB_TX_OFF		0u	/* 2 instructions */
#define FJ_USB_RX_OFF		20u	/* 8 instructions, both meters' (2-4 are free) */
#define FJ_USB_ACK_SM		2u	/* the hardware-timed handshake: two EOPs, then a pre-loaded ACK stream */
#define FJ_USB_ACK_OFF		5u	/* 15 instructions */
#define FJ_USB_ACK_DMA		6u
#define FJ_USB_TX_DMA		1u
#define FJ_USB_RX_DMA		2u	/* D+'s runs */
#define FJ_USB_RXM_DMA		11u	/* D-'s runs (9 and 10 are the display's) */
#define FJ_USB_DREQ_PIO0_TX0	0u
#define FJ_USB_DREQ_PIO0_TX2	2u

/*
 * DMA buffers are in on-chip SRAM: DMA to PSRAM was measured as not coherent
 * with the CPU (it read zeros) and the uncached alias timed out. Linux does not
 * manage SRAM; it is placed by hand:
 *   0x20000000-0x20070800  the display plane
 *   ...       -0x2007ad00  the display's command lists and frame table
 *   0x2007ad00-0x2007b130  the SD card's DMA captures and control block
 *   0x2007ba00             the fault record
 *   0x2007bc00-0x2007c000  pstore's ramoops
 *   0x2007c000-0x2007c618  the ESP32-C6 link's DMA bounce
 *   0x2007c980             the USB SOF ring (32 bytes)
 *   0x2007c9c0             the USB tick sink (one word)
 *   0x2007c9c4             the USB encoded streams (FJ_USB_MEMO_BYTES)
 * fruitjam_usb_host.c checks the USB's part of this at build time.
 */
/*
 * The USB controller's 4 KiB of DPRAM: the device side (udc-rp2350.c) uses
 * its first kilobyte - setup, controls, ep0 and three 64-byte endpoint buffers
 * end at 0x240 - and the datasheet gives the rest to general data (12.7.1.1.3:
 * one-cycle writes, two-cycle reads, no instruction fetch, the controller out
 * of reset). The TX words and each line's runs, which DMA reads and writes,
 * live there. The device driver zeroes only its kilobyte (DPRAM_DEVICE_BYTES);
 * this driver takes the controller out of reset - a clear, never a pulse,
 * which would drop the device's console - before its first DMA.
 */
#define FJ_USB_DPRAM_BASE	0x50100000ul
#define FJ_USB_DPRAM_END	0x50101000ul
#define FJ_USB_DPRAM_STAGING	0x50100400ul	/* the device's kilobyte below it: udc-rp2350.c's DPRAM_DEVICE_BYTES */
#define FJ_USB_TX_WORDS_ADDR	0x50100400ul
#define FJ_USB_RX_WORDS_ADDR	0x50100800ul	/* D+'s runs */
#define FJ_USB_RXM_ADDR		0x50100c00ul	/* D-'s runs */
#define FJ_USB_TX_WORDS		192u	/* 1536 entries: a low-speed SETUP+DATA0 with its PREs is ~1250 */
/*
 * Each line's runs: a byte a run at full speed, two at low speed; a 64-byte
 * reply of zeros, every bit an edge, is some 550 runs a line with our token.
 */
#define FJ_USB_RX_BYTES		1024u
#define FJ_USB_ACK_WORDS	32u	/* an ACK's stream at most: idle, PRE and a x8 ACK is 182 of 256 entries */
/*
 * Frames without the CPU: the frame clock (PIO2 SM0, below) pushes a tick
 * every 288 cycles at clk_sys / 1125 (exactly 1 ms at 324 MHz); DMA 7 takes
 * the tick and chains to DMA 8, which writes an 8-word SOF stream into the
 * TX FIFO and chains back. DMA 8 reads a 32-byte ring (its read address
 * never reloads), so the stream sits on a 32-byte boundary. The frame never
 * stretches: a hub times its end of frame from SOF and does not repeat
 * traffic past it. The clock's program counter is the frame phase instead
 * (nine ~111 us slots after the tick; how ADDR reads them is in
 * fruitjam_usb_sched.h), and a transaction starts only in a slot that leaves
 * it room.
 */
/*
 * A state machine is named by a handle: its PIO block times 16 plus its number
 * in the block. The host's TX, RX and ACK machines are PIO0's 0-3, handles 0-3.
 * The frame clock has no pins and touches PIO0 through nothing - its ticks
 * reach the SOF channel by DMA and its phase is read from its program counter -
 * so it runs in PIO2, which leaves PIO0's words 20-31 and its fourth machine
 * to the wire.
 */
#define FJ_USB_FRAME_PIO	2u
#define FJ_USB_FRAME_SM_NUM	0u
#define FJ_USB_FRAME_SM		(FJ_USB_FRAME_PIO * 16u + FJ_USB_FRAME_SM_NUM)
#define FJ_USB_FRAME_OFF	0u
#define FJ_USB_FRAME_WORDS	12u	/* words 0-11: the C6 link's start at 20 */
#define FJ_USB_PIO2_GPIOBASE	16u	/* the C6 link's window, GPIO16-47 (fruitjam_c6_hw.h); the frame clock has no pins */
#define FJ_USB_FRAME_CLKDIV	1125u
#define FJ_USB_FRAME_PC_SLOT0	3u	/* cycle 3: the tick and its SOF are behind us */
#define FJ_USB_FRAME_PC_LATEST	9u	/* ADDR reads 9 through cycle 195 (677 us): >= 323 us remain; a transaction
					 * takes <= 150. 8 closed the window at cycle 163, a slot early */
#define FJ_USB_TICK_DMA		7u
#define FJ_USB_SOF_DMA		8u
#define FJ_USB_SOF_WORDS_ADDR	0x2007c980ul
#define FJ_USB_SOF_WORDS	8u
#define FJ_USB_SOF_RING		5u	/* 1 << 5 bytes = 8 words */

/*
 * The encoded streams: each IN token's and each ACK's stream, encoded once and
 * kept in SRAM, so the TX and ACK channels read it where it was encoded -
 * nothing is copied before a launch, and nothing with interrupts off. A
 * stream's record is its 8-byte header and FJ_USB_STREAM_WORDS words.
 */
#define FJ_USB_STREAM_WORDS	48u	/* a low-speed token with its PRE is 42 words */
#define FJ_USB_IN_STREAMS	8u	/* the hub, a keyboard and a mouse, with room */
#define FJ_USB_MEMO_STREAMS	(FJ_USB_IN_STREAMS + 2u)	/* and the two ACKs, full and low speed */
#define FJ_USB_MEMO_BYTES	(FJ_USB_MEMO_STREAMS * (8u + 4u * FJ_USB_STREAM_WORDS))
#define FJ_USB_MEMO_ADDR	0x2007c9c4ul	/* straight after the tick sink; a record needs 4-byte alignment */
#define FJ_USB_TICK_SINK_ADDR	0x2007c9c0ul
#define FJ_USB_C6_BOUNCE_END	0x2007c618ul	/* the SRAM below is other drivers' */
#define FJ_USB_SRAM_END		0x20080000ul

/* PIO registers */
#define FJ_PIO_CTRL		0x000u
#define FJ_PIO_FSTAT		0x004u
#define FJ_PIO_FDEBUG		0x008u
#define FJ_PIO_TXF0		0x010u
#define FJ_PIO_RXF0		0x020u
#define FJ_PIO_INSTR_MEM0	0x048u
#define FJ_PIO_SM0_CLKDIV	0x0c8u
#define FJ_PIO_SM_STRIDE	0x018u
#define FJ_PIO_SM_CLKDIV	0x00u
#define FJ_PIO_SM_EXECCTRL	0x04u
#define FJ_PIO_SM_SHIFTCTRL	0x08u
#define FJ_PIO_SM_ADDR		0x0cu
#define FJ_PIO_SM_INSTR		0x10u
#define FJ_PIO_SM_PINCTRL	0x14u
#define FJ_PIO_DBG_PADOUT	0x03cu
#define FJ_PIO_DBG_PADOE	0x040u
#define FJ_PIO_GPIOBASE		0x168u

#define FJ_PIO_CTRL_SM_ENABLE(sm)	(1u << (sm))
#define FJ_PIO_CTRL_SM_ENABLE_ALL	0xfu
#define FJ_PIO_CTRL_SM_RESTART(sm)	(1u << (4 + (sm)))
#define FJ_PIO_CTRL_CLKDIV_RESTART(sm)	(1u << (8 + (sm)))
#define FJ_PIO_FSTAT_TXEMPTY(sm)	(1u << (24 + (sm)))
#define FJ_PIO_FSTAT_RXEMPTY(sm)	(1u << (8 + (sm)))
#define FJ_PIO_EXECCTRL_STALLED		(1u << 31)
#define FJ_PIO_EXECCTRL_OUT_STICKY	(1u << 17)
#define FJ_PIO_SHIFTCTRL_FJOIN_RX	(1u << 31)
#define FJ_PIO_SHIFTCTRL_FJOIN_TX	(1u << 30)
#define FJ_PIO_SHIFTCTRL_OUT_RIGHT	(1u << 19)
#define FJ_PIO_SHIFTCTRL_IN_RIGHT	(1u << 18)
#define FJ_PIO_SHIFTCTRL_AUTOPULL	(1u << 17)
#define FJ_PIO_SHIFTCTRL_AUTOPUSH	(1u << 16)

/* PIO instruction encodings (delay in bits 12:8). */
#define FJ_PIO_OUT_PINDIRS_2	0x6082u
#define FJ_PIO_OUT_PINS_2	0x6002u
#define FJ_PIO_WAIT_0_PIN_0	0x2020u
#define FJ_PIO_WAIT_1_PIN_0	0x20a0u
#define FJ_PIO_WAIT_0_PIN_1	0x2021u
#define FJ_PIO_JMP_PIN(addr)	(0x00c0u | ((addr) & 0x1fu))	/* jump if the EXECCTRL JMP_PIN gpio is high */
#define FJ_PIO_JMP_XDEC(addr)	(0x0040u | ((addr) & 0x1fu))	/* jump if x-- was non-zero */
#define FJ_PIO_SET_X(v)		(0xe020u | ((v) & 0x1fu))
#define FJ_PIO_SET_Y(v)		(0xe040u | ((v) & 0x1fu))
#define FJ_PIO_JMP_YDEC(addr)	(0x0080u | ((addr) & 0x1fu))	/* jump if y-- was non-zero */
#define FJ_PIO_JMP_NOTY(addr)	(0x0060u | ((addr) & 0x1fu))	/* jump if y is zero */
#define FJ_PIO_MOV_ISR_NULL	0xa0c3u
#define FJ_PIO_MOV_X_STATUS	0xa025u
#define FJ_PIO_JMP_NOTX(addr)	(0x0020u | ((addr) & 0x1fu))	/* jump if x is zero */
#define FJ_PIO_PUSH_NB		0x8000u
#define FJ_PIO_EXECCTRL_STATUS_RX_LT(n)	((1u << 5) | ((n) & 0x1fu))	/* status = all ones while RX level < n */
#define FJ_PIO_MOV_Y_ISR	0xa046u
#define FJ_PIO_EXECCTRL_JMP_PIN(gpio)	((u32)(gpio) << 24)
#define FJ_PIO_NOP		0xa042u
#define FJ_PIO_IN_PINS_2	0x4002u
#define FJ_PIO_SET_PINS(v)	(0xe000u | ((v) & 0x1fu))
#define FJ_PIO_SET_PINDIRS(v)	(0xe080u | ((v) & 0x1fu))
#define FJ_PIO_JMP(addr)	((addr) & 0x1fu)
#define FJ_PIO_IN_X(bits)	(0x4020u | ((bits) & 0x1fu))	/* in x, bits */
#define FJ_PIO_MOV_X_NOT_NULL	0xa02bu				/* mov x, ~null */
#define FJ_PIO_SHIFTCTRL_PUSH_THRESH(n)	(((u32)(n) & 0x1fu) << 20)
#define FJ_PIO_DELAY(instr, d)	((u16)(((instr) & ~0x1f00u) | (((d) & 0x1fu) << 8)))

/* DMA registers (per channel, stride 0x40) */
#define FJ_DMA_CH_STRIDE	0x40u
#define FJ_DMA_READ_ADDR	0x00u
#define FJ_DMA_WRITE_ADDR	0x04u
#define FJ_DMA_TRANS_COUNT	0x08u
#define FJ_DMA_CTRL_TRIG	0x0cu
#define FJ_DMA_AL1_CTRL		0x10u
#define FJ_DMA_AL1_TRANS_COUNT_TRIG 0x1cu
#define FJ_DMA_CHAN_ABORT	0x464u
#define FJ_DMA_CTRL_EN		(1u << 0)
#define FJ_DMA_CTRL_SIZE_8	(0u << 2)
#define FJ_DMA_CTRL_SIZE_16	(1u << 2)
#define FJ_DMA_CTRL_SIZE_32	(2u << 2)
#define FJ_DMA_CTRL_INCR_READ	(1u << 4)
#define FJ_DMA_CTRL_INCR_WRITE	(1u << 6)
#define FJ_DMA_CTRL_CHAIN_TO(ch) ((u32)(ch) << 13)
#define FJ_DMA_CTRL_TREQ(sel)	((u32)(sel) << 17)
#define FJ_DMA_CTRL_BUSY	(1u << 26)
#define FJ_DMA_CTRL_RING_SIZE(n) ((u32)(n) << 8)	/* RING_SEL 0: reads wrap */
#define FJ_DMA_CTRL_IRQ_QUIET	(1u << 23)
#define FJ_DMA_CTRL_TREQ_MASK	(0x3fu << 17)
#define FJ_DMA_TREQ_FORCE	0x3fu
#define FJ_DMA_CTRL_ERRORS	(3u << 29)
#define FJ_DMA_CTRL_AHB_ERROR	(1u << 31)

#define FJ_RESETS_RESET		0x00u
#define FJ_RESETS_RESET_DONE	0x08u
#define FJ_RESETS_PIO0		(1u << 11)
#define FJ_RESETS_PIO2		(1u << 13)
#define FJ_RESETS_DMA		(1u << 2)
#define FJ_RESETS_USBCTRL	(1u << 28)	/* the DPRAM answers only with the controller out of reset */

#define FJ_USB_PIO_STRIDE	0x100000ul	/* PIO0 0x50200000, PIO1 0x50300000, PIO2 0x50400000 */
#define FJ_USB_SM_BLOCK(sm)	((sm) / 16u)
#define FJ_USB_SM_NUM(sm)	((sm) % 16u)
/* a handle's block, as the address DMA is given */
#define FJ_USB_PIO_ADDR(sm)	(FJ_USB_PIO0_BASE + FJ_USB_SM_BLOCK(sm) * FJ_USB_PIO_STRIDE)
/* the DREQ of a handle's RX FIFO: each block has TX0-3 then RX0-3 (the SDK's dreq.h) */
#define FJ_USB_DREQ_RX(sm)	(FJ_USB_SM_BLOCK(sm) * 8u + 4u + FJ_USB_SM_NUM(sm))

/* PIO0, the wire's block */
static inline void __iomem *fj_usb_pio(void)
{
	return (void __iomem *)FJ_USB_PIO0_BASE;
}

/* the block a handle's machine is in */
static inline void __iomem *fj_usb_pio_of(unsigned int sm)
{
	return (void __iomem *)FJ_USB_PIO_ADDR(sm);
}

static inline void __iomem *fj_usb_sm(unsigned int sm)
{
	return fj_usb_pio_of(sm) + FJ_PIO_SM0_CLKDIV + FJ_USB_SM_NUM(sm) * FJ_PIO_SM_STRIDE;
}

static inline void __iomem *fj_usb_dma(unsigned int ch)
{
	return (void __iomem *)(FJ_USB_DMA_BASE + ch * FJ_DMA_CH_STRIDE);
}

/* A reset is done within a few cycles, and an instruction run at once unless it waits on a pin or FIFO; 1 ms is far
 * beyond either (the SD driver's FJ_RESET_US). */
#define FJ_USB_RESET_US		1000u
#define FJ_USB_EXEC_US		1000u

static inline u64 fj_usb_now_us(void)
{
	return ktime_to_us(ktime_get());
}

/* Out of reset through the CLR alias: other blocks' reset bits are never written, and nothing is pulsed. */
static inline void fj_usb_unreset(u32 bits)
{
	void __iomem *r = (void __iomem *)FJ_USB_RESETS_BASE;
	u32 held = readl(r + FJ_RESETS_RESET) & bits;
	u64 end;

	if (held) {
		writel(held, r + FJ_USB_ALIAS_CLR + FJ_RESETS_RESET);
		end = fj_usb_now_us() + FJ_USB_RESET_US;
		while ((readl(r + FJ_RESETS_RESET_DONE) & held) != held)
			if (fj_usb_now_us() >= end)
				break;
	}
}

/* Pad: input enabled, ISO off, pull as asked (pico-sdk gpio_pull_down / gpio_set_pulls). */
static inline void fj_usb_pad(u32 pin, bool pull_down)
{
	void __iomem *pad = (void __iomem *)(FJ_USB_PADS_BANK0_BASE + 0x04u + pin * 4u);
	u32 v = readl(pad);

	v &= ~(0x100u | 0x08u | 0x04u);	/* ISO, PUE, PDE */
	v |= 0x40u | (pull_down ? 0x04u : 0u);	/* IE */
	writel(v, pad);
}

static inline void fj_usb_funcsel(u32 pin, u32 func)
{
	writel(func, (void __iomem *)(FJ_USB_IO_BANK0_BASE + 0x04u + pin * 8u));
}

static inline void fj_usb_sio_out(u32 pin, bool level)
{
	writel(1u << pin, (void __iomem *)(FJ_USB_SIO_BASE + (level ? 0x18u : 0x20u)));
	writel(1u << pin, (void __iomem *)(FJ_USB_SIO_BASE + 0x38u));	/* OE_SET */
}

static inline u32 fj_usb_line(void)
{
	return (readl((void __iomem *)(FJ_USB_SIO_BASE + 0x04u)) >> FJ_USB_DP_PIN) & 3u;
}

/*
 * A block's CTRL bits set or cleared through its atomic aliases, never read and
 * written back: PIO2 is shared with the ESP32-C6 link, and a read-modify-write
 * could clobber or race its machine's bits. The restart bits clear themselves.
 */
static inline void fj_usb_pio_ctrl_set(unsigned int sm, u32 bits)
{
	writel(bits, fj_usb_pio_of(sm) + FJ_USB_ALIAS_SET + FJ_PIO_CTRL);
}

static inline void fj_usb_pio_ctrl_clr(unsigned int sm, u32 bits)
{
	writel(bits, fj_usb_pio_of(sm) + FJ_USB_ALIAS_CLR + FJ_PIO_CTRL);
}

static inline void fj_usb_sm_enable(unsigned int sm, bool on)
{
	u32 bit = FJ_PIO_CTRL_SM_ENABLE(FJ_USB_SM_NUM(sm));

	if (on)
		fj_usb_pio_ctrl_set(sm, bit);
	else
		fj_usb_pio_ctrl_clr(sm, bit);
}

static inline void fj_usb_sm_restart(unsigned int sm)
{
	fj_usb_pio_ctrl_set(sm, FJ_PIO_CTRL_SM_RESTART(FJ_USB_SM_NUM(sm)));
}

static inline void fj_usb_sm_clkdiv_restart(unsigned int sm)
{
	fj_usb_pio_ctrl_set(sm, FJ_PIO_CTRL_CLKDIV_RESTART(FJ_USB_SM_NUM(sm)));
}

/* pico-sdk pio_sm_clear_fifos: toggle FJOIN_RX twice. */
static inline void fj_usb_sm_clear_fifos(unsigned int sm)
{
	void __iomem *s = fj_usb_sm(sm);
	u32 v = readl(s + FJ_PIO_SM_SHIFTCTRL);

	writel(v ^ FJ_PIO_SHIFTCTRL_FJOIN_RX, s + FJ_PIO_SM_SHIFTCTRL);
	writel(v, s + FJ_PIO_SM_SHIFTCTRL);
}

static inline void fj_usb_sm_exec(unsigned int sm, u16 instr)
{
	void __iomem *s = fj_usb_sm(sm);

	u64 end = fj_usb_now_us() + FJ_USB_EXEC_US;

	writel(instr, s + FJ_PIO_SM_INSTR);
	while (readl(s + FJ_PIO_SM_EXECCTRL) & FJ_PIO_EXECCTRL_STALLED)
		if (fj_usb_now_us() >= end)
			break;
}

/*
 * pico-sdk pio_sm_set_pins_with_mask / set_consecutive_pindirs on D+ and D-:
 * borrow the SET pin group (count 2 at D+), execute one SET, restore.
 */
static inline void fj_usb_sm_set_dpdm(unsigned int sm, bool dirs, u32 value)
{
	void __iomem *s = fj_usb_sm(sm);
	u32 pinctrl = readl(s + FJ_PIO_SM_PINCTRL), execctrl = readl(s + FJ_PIO_SM_EXECCTRL);

	writel(execctrl & ~FJ_PIO_EXECCTRL_OUT_STICKY, s + FJ_PIO_SM_EXECCTRL);
	writel((2u << 26) | (FJ_USB_DP_PIN << 5), s + FJ_PIO_SM_PINCTRL);	/* SET_COUNT 2, SET_BASE D+ */
	fj_usb_sm_exec(sm, dirs ? FJ_PIO_SET_PINDIRS(value) : FJ_PIO_SET_PINS(value));
	writel(pinctrl, s + FJ_PIO_SM_PINCTRL);
	writel(execctrl, s + FJ_PIO_SM_EXECCTRL);
}

static inline bool fj_usb_tx_fifo_empty(void)
{
	return !!(readl(fj_usb_pio() + FJ_PIO_FSTAT) & FJ_PIO_FSTAT_TXEMPTY(FJ_USB_TX_SM));
}

static inline bool fj_usb_dma_busy(unsigned int ch)
{
	return !!(readl(fj_usb_dma(ch) + FJ_DMA_CTRL_TRIG) & FJ_DMA_CTRL_BUSY);
}

/* pico-sdk dma_channel_abort: request, wait for the request to clear and the channel to idle. */
static inline void fj_usb_dma_abort(unsigned int ch)
{
	void __iomem *abort = (void __iomem *)(FJ_USB_DMA_BASE + FJ_DMA_CHAN_ABORT);
	unsigned int spins = 100000;

	writel(1u << ch, abort);
	while (--spins && ((readl(abort) & (1u << ch)) || fj_usb_dma_busy(ch)))
		;
}

static inline u32 fj_usb_dma_write_addr(unsigned int ch)
{
	return readl(fj_usb_dma(ch) + FJ_DMA_WRITE_ADDR);
}

#endif
