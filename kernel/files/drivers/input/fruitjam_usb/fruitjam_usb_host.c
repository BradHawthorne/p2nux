// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Fruit Jam PIO-USB host engine (fruitjam_usb_host.h).
 *
 * Wire: TX SM0 runs `out pindirs,2 ; out pins,2 [cpb - 2]` fed by DMA from
 * 4-bit entries. Two run meters, SM1 on D+ and SM3 on D-, push the length of
 * each line's runs, and DMA writes them into the USB DPRAM. The meters are
 * armed before every TX, so a capture holds our packet(s) and the device's
 * reply; it ends when neither line has moved for a while after our stream,
 * or at a deadline.
 */
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/build_bug.h>
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/mutex.h>
#include <linux/string.h>

#include "fruitjam_usb_hw.h"
#include "fruitjam_usb_host.h"

/* The USB's part of the SRAM map (fruitjam_usb_hw.h): above the C6 link's bounce, below the end of SRAM. */
static_assert(FJ_USB_SOF_WORDS_ADDR >= FJ_USB_C6_BOUNCE_END);
static_assert(FJ_USB_SOF_WORDS_ADDR % (1u << FJ_USB_SOF_RING) == 0);
static_assert(FJ_USB_SOF_WORDS_ADDR + 4 * FJ_USB_SOF_WORDS <= FJ_USB_TICK_SINK_ADDR);
static_assert(FJ_USB_TICK_SINK_ADDR + 4 <= FJ_USB_MEMO_ADDR);
static_assert(FJ_USB_MEMO_ADDR + FJ_USB_MEMO_BYTES <= FJ_USB_SRAM_END);
/* PIO2's instruction words: the frame clock's 0-11 end below the C6 link's 20 */
static_assert(FJ_USB_FRAME_OFF + FJ_USB_FRAME_WORDS <= 20);

#define FJ_USB_SYS_HZ		324000000u
#define FJ_USB_RESET_HOLD_MS	50u
#define FJ_USB_RESET_SOF_MS	100u
/* the capture ends when neither line has moved for this long after our stream: past a device's turnaround */
#define FJ_USB_QUIET_CELLS_FS	24u
#define FJ_USB_QUIET_CELLS_LS	12u
#define FJ_USB_CTRL_TIMEOUT_US	2000u
#define FJ_USB_IN_NAKS		32u
#define FJ_USB_IN_SILENCES	6u
#define FJ_USB_EP0_SIZE		8u

static u32 *const tx_words = (u32 *)FJ_USB_TX_WORDS_ADDR;
static u8 *const rx_dp = (u8 *)FJ_USB_RX_WORDS_ADDR;
static u8 *const rx_dm = (u8 *)FJ_USB_RXM_ADDR;
static bool rx_ls;		/* the speed the next capture is armed for: set with the stream that arms it */
static unsigned int rx_width = 1;	/* the pushes' bytes the meters' words are patched for */
static u32 *const sof_words = (u32 *)FJ_USB_SOF_WORDS_ADDR;

static DEFINE_MUTEX(host_lock);	/* one transaction at a time; the wire timing is all in hardware */
static bool ready;
static struct fj_usb_timing timing;
static u16 frame;
static struct fj_usb_last last;
static u8 states[2 * (32 + FJ_USB_LS_REPEAT * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)) + 64];	/* two LS packets with PREs */
static bool frames_on;
static int ack_request;	/* armed at the gate: 1 full speed, 2 low speed */

/* DWT's cycle counter: enabled at boot by the machine, so only read here */
#define DWT_CYCCNT		0xe0001004ul

static u32 dwt_cycles(void)
{
	return readl((void __iomem *)DWT_CYCCNT);
}
static void frames_gate(unsigned long *irq);
static u8 ack_states[256];
static bool ack_armed;
static u8 recovered[4096];	/* the capture's cells: a 64-byte reply and our token are some 800 */

const struct fj_usb_last *fj_usb_host_last(void)
{
	return &last;
}

/* n instructions at off in the instruction memory of the block a handle's machine is in */
static void load_program(unsigned int sm, unsigned int off, const u16 *instr, unsigned int n)
{
	void __iomem *mem = fj_usb_pio_of(sm) + FJ_PIO_INSTR_MEM0;

	while (n--)
		writel(*instr++, mem + 4u * off++);
}

/* As the SDK's pio_sm_init: disabled, registers, FIFOs cleared, restarts, jump to entry. */
static void sm_init(unsigned int sm, u32 execctrl, u32 shiftctrl, u32 pinctrl, unsigned int entry)
{
	void __iomem *s = fj_usb_sm(sm);

	fj_usb_sm_enable(sm, false);
	writel(1u << 16, s + FJ_PIO_SM_CLKDIV);	/* divider 1.0 */
	writel(execctrl, s + FJ_PIO_SM_EXECCTRL);
	writel(shiftctrl, s + FJ_PIO_SM_SHIFTCTRL);
	writel(pinctrl, s + FJ_PIO_SM_PINCTRL);
	fj_usb_sm_clear_fifos(sm);
	fj_usb_sm_clkdiv_restart(sm);
	fj_usb_sm_restart(sm);
	fj_usb_sm_exec(sm, FJ_PIO_JMP(entry));
}

static void dma_config(unsigned int ch, u32 ctrl_no_en)
{
	void __iomem *d = fj_usb_dma(ch);

	fj_usb_dma_abort(ch);
	writel(ctrl_no_en | FJ_DMA_CTRL_ERRORS, d + FJ_DMA_AL1_CTRL);	/* clear sticky errors, EN off */
}

static void memos_reset(void);

int fj_usb_host_init(void)
{
	void __iomem *pio = fj_usb_pio();
	u16 tx[2], rx[8];

	if (!fj_usb_timing(FJ_USB_SYS_HZ, &timing))
		return -EINVAL;
	mutex_lock(&host_lock);
	if (ready) {
		mutex_unlock(&host_lock);
		return 0;
	}
	memos_reset();
	BUILD_BUG_ON(FJ_USB_TX_WORDS_ADDR < FJ_USB_DPRAM_STAGING ||
		     FJ_USB_TX_WORDS_ADDR + 4 * FJ_USB_TX_WORDS > FJ_USB_RX_WORDS_ADDR ||
		     FJ_USB_RX_WORDS_ADDR + FJ_USB_RX_BYTES > FJ_USB_RXM_ADDR ||
		     FJ_USB_RXM_ADDR + FJ_USB_RX_BYTES > FJ_USB_DPRAM_END);
	/* the TX and RX words are in the USB controller's DPRAM (fruitjam_usb_hw.h): it out of reset too, never pulsed */
	fj_usb_unreset(FJ_RESETS_PIO0 | FJ_RESETS_PIO2 | FJ_RESETS_DMA | FJ_RESETS_USBCTRL);
	fj_usb_pio_ctrl_clr(FJ_USB_TX_SM, FJ_PIO_CTRL_SM_ENABLE_ALL);	/* PIO0 is the USB's alone */
	fj_usb_sm_enable(FJ_USB_FRAME_SM, false);	/* PIO2: only the frame clock's machine */
	writel(0, pio + FJ_PIO_GPIOBASE);
	/*
	 * The frame clock has no pins, so PIO2's GPIO window is the C6 link's to choose (GPIO16-47), and the
	 * link refuses to change it while another of PIO2's machines runs. Set it to that window while
	 * none does, so the order the two drivers start in does not matter.
	 */
	if (!(readl(fj_usb_pio_of(FJ_USB_FRAME_SM) + FJ_PIO_CTRL) & FJ_PIO_CTRL_SM_ENABLE_ALL))
		writel(FJ_USB_PIO2_GPIOBASE, fj_usb_pio_of(FJ_USB_FRAME_SM) + FJ_PIO_GPIOBASE);

	/* VBUS to the hub first: it needs time to come up before the bus reset. */
	fj_usb_pad(FJ_USB_VBUS_PIN, false);
	fj_usb_funcsel(FJ_USB_VBUS_PIN, FJ_USB_FUNCSEL_SIO);
	fj_usb_sio_out(FJ_USB_VBUS_PIN, true);

	/* D+/D-: PIO0 owns them, pulled down (host side), released until a packet drives them. */
	fj_usb_pad(FJ_USB_DP_PIN, true);
	fj_usb_pad(FJ_USB_DM_PIN, true);
	fj_usb_funcsel(FJ_USB_DP_PIN, FJ_USB_FUNCSEL_PIO0);
	fj_usb_funcsel(FJ_USB_DM_PIN, FJ_USB_FUNCSEL_PIO0);

	tx[0] = FJ_PIO_OUT_PINDIRS_2;
	tx[1] = FJ_PIO_DELAY(FJ_PIO_OUT_PINS_2, timing.tx_delay);
	/*
	 * The run meter: a count while the jump pin's line is high, a push and a reload at its fall, a count
	 * while it is low, a push and a reload at its rise - two cycles a count, so a run of count c took 2c + 3 cycles
	 * from the edge before (fj_usb_from_runs). Both meters run these words, D+'s and D-'s, started together; rx_arm
	 * patches the two pushes for the speed (8 bits at full speed, 16 at low).
	 */
	rx[0] = FJ_PIO_JMP_XDEC(FJ_USB_RX_OFF + 1);		/* H_s: count while high */
	rx[1] = FJ_PIO_JMP_PIN(FJ_USB_RX_OFF + 0);		/* H_c */
	rx[2] = FJ_PIO_IN_X(8);					/* fell: the run's count */
	rx[3] = FJ_PIO_MOV_X_NOT_NULL;
	rx[4] = FJ_PIO_JMP_PIN(FJ_USB_RX_OFF + 6);		/* L_c: count while low */
	rx[5] = FJ_PIO_JMP_XDEC(FJ_USB_RX_OFF + 4);
	rx[6] = FJ_PIO_IN_X(8);					/* L_e: rose */
	rx[7] = FJ_PIO_MOV_X_NOT_NULL;				/* wrap to H_c */
	rx_width = 1;
	load_program(FJ_USB_TX_SM, FJ_USB_TX_OFF, tx, 2);
	load_program(FJ_USB_RX_SM, FJ_USB_RX_OFF, rx, 8);
	/*
	 * The handshake state machine: count two EOPs (our token, then the reply),
	 * then shift out whatever stream was pre-loaded into its FIFO: two idle
	 * bits, a PRE for a low-speed device, and the ACK. A device gives the
	 * host 16 bit times to acknowledge; software takes far longer, and a
	 * SET_ADDRESS whose status stage is not acknowledged never takes.
	 */
	{
		u16 ack[15];

		/*
		 * SE0 is both lines low for two bit times. At every transition the
		 * lines cross, and a packet the hub repeats from a low-speed port
		 * shows both-low for ~50 ns at each edge, so both-low must persist:
		 * wait for D+ low, then D- low, settle (y+1) x 16 cycles, then
		 * sample both lines at once and require both still low. The settle
		 * count is patched per transaction (0 at full speed, 5 at low).
		 */
		ack[0] = FJ_PIO_SET_X(1);
		ack[1] = FJ_PIO_WAIT_0_PIN_0;			/* D+ low: K or SE0 */
		ack[2] = FJ_PIO_WAIT_0_PIN_1;			/* D- low: J after K, or SE0 */
		ack[3] = FJ_PIO_SET_Y(0);			/* settle count, patched by ack_arm */
		ack[4] = FJ_PIO_DELAY(FJ_PIO_NOP, 15);
		ack[5] = FJ_PIO_JMP_YDEC(FJ_USB_ACK_OFF + 4);
		ack[6] = FJ_PIO_MOV_ISR_NULL;
		ack[7] = FJ_PIO_IN_PINS_2;			/* both lines in one sample */
		ack[8] = FJ_PIO_MOV_Y_ISR;
		ack[9] = FJ_PIO_JMP_NOTY(FJ_USB_ACK_OFF + 11);	/* still both low: SE0 */
		ack[10] = FJ_PIO_JMP(FJ_USB_ACK_OFF + 1);	/* a crossing; look again */
		ack[11] = FJ_PIO_WAIT_1_PIN_0;			/* SE0 then J: the EOP ends */
		ack[12] = FJ_PIO_JMP_XDEC(FJ_USB_ACK_OFF + 1);
		ack[13] = FJ_PIO_OUT_PINDIRS_2;
		ack[14] = FJ_PIO_DELAY(FJ_PIO_OUT_PINS_2, timing.tx_delay);
		load_program(FJ_USB_ACK_SM, FJ_USB_ACK_OFF, ack, 15);
	}
	/*
	 * The frame clock (PIO2 SM0 at clk_sys / 1125 = 288 kHz): 3 cycles to offer
	 * a tick, then eight 32-cycle slots and one of 29: 288 cycles = 1.000 ms.
	 * The slot the program counter is in is the phase software reads. A
	 * tick is only pushed while none is waiting, so frames never queue.
	 */
	{
		u16 fr[FJ_USB_FRAME_WORDS];
		unsigned int i;

		fr[0] = FJ_PIO_MOV_X_STATUS;			/* all ones while no tick is waiting */
		fr[1] = FJ_PIO_JMP_NOTX(FJ_USB_FRAME_OFF + 3);	/* one is: do not queue another */
		fr[2] = FJ_PIO_PUSH_NB;
		for (i = 3; i < 11; i++)
			fr[i] = FJ_PIO_DELAY(FJ_PIO_NOP, 31);
		fr[11] = FJ_PIO_DELAY(FJ_PIO_NOP, 28);
		load_program(FJ_USB_FRAME_SM, FJ_USB_FRAME_OFF, fr, FJ_USB_FRAME_WORDS);
	}
	/* The SOF stream: a constant frame number (a hub keeps time by SOF, not by its number), padded with release. */
	{
		u8 sof[3], st[64];
		size_t n;

		fj_usb_sof(sof, 0);
		n = fj_usb_states_packet(st, sizeof(st), 0, sof, 3, 1);
		memset(sof_words, 0, FJ_USB_SOF_WORDS * sizeof(u32));
		if (!n || !fj_usb_pack(sof_words, FJ_USB_SOF_WORDS, st, n)) {
			mutex_unlock(&host_lock);
			return -EINVAL;
		}
	}

	/* TX: out pins D+,D- (count 2); shift right, autopull 32; TX-joined FIFO; wrap 0..1. */
	sm_init(FJ_USB_TX_SM,
		((FJ_USB_TX_OFF + 1) << 12) | (FJ_USB_TX_OFF << 7),
		FJ_PIO_SHIFTCTRL_FJOIN_TX | FJ_PIO_SHIFTCTRL_OUT_RIGHT | FJ_PIO_SHIFTCTRL_AUTOPULL,
		(2u << 20) | FJ_USB_DP_PIN, FJ_USB_TX_OFF);
	fj_usb_sm_set_dpdm(FJ_USB_TX_SM, true, 0);		/* released */
	fj_usb_sm_set_dpdm(FJ_USB_TX_SM, false, FJ_USB_J);	/* J when driven */
	/* RX: the run meters, D+ and D- each a machine's jump pin; wrap from the last reload to H_c; rx_arm sets the rest */
	sm_init(FJ_USB_RX_SM,
		FJ_PIO_EXECCTRL_JMP_PIN(FJ_USB_DP_PIN) | ((FJ_USB_RX_OFF + 7) << 12) | ((FJ_USB_RX_OFF + 1) << 7),
		FJ_PIO_SHIFTCTRL_FJOIN_RX | FJ_PIO_SHIFTCTRL_IN_RIGHT | FJ_PIO_SHIFTCTRL_AUTOPUSH |
		FJ_PIO_SHIFTCTRL_PUSH_THRESH(8), FJ_USB_DP_PIN << 15, FJ_USB_RX_OFF + 1);
	sm_init(FJ_USB_RXM_SM,
		FJ_PIO_EXECCTRL_JMP_PIN(FJ_USB_DM_PIN) | ((FJ_USB_RX_OFF + 7) << 12) | ((FJ_USB_RX_OFF + 1) << 7),
		FJ_PIO_SHIFTCTRL_FJOIN_RX | FJ_PIO_SHIFTCTRL_IN_RIGHT | FJ_PIO_SHIFTCTRL_AUTOPUSH |
		FJ_PIO_SHIFTCTRL_PUSH_THRESH(8), FJ_USB_DM_PIN << 15, FJ_USB_RX_OFF + 4);

	dma_config(FJ_USB_TX_DMA, FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ |
		   FJ_DMA_CTRL_CHAIN_TO(FJ_USB_TX_DMA) | FJ_DMA_CTRL_TREQ(FJ_USB_DREQ_PIO0_TX0));
	writel(FJ_USB_PIO0_BASE + FJ_PIO_TXF0 + 4u * FJ_USB_TX_SM, fj_usb_dma(FJ_USB_TX_DMA) + FJ_DMA_WRITE_ADDR);
	/* ACK SM: out pins D+,D- like TX; in base D+ for the waits; the jump pin is D+; wrap on the out pair. */
	sm_init(FJ_USB_ACK_SM,
		((FJ_USB_ACK_OFF + 14) << 12) | ((FJ_USB_ACK_OFF + 13) << 7),
		FJ_PIO_SHIFTCTRL_FJOIN_TX | FJ_PIO_SHIFTCTRL_OUT_RIGHT | FJ_PIO_SHIFTCTRL_AUTOPULL,
		(2u << 20) | FJ_USB_DP_PIN | (FJ_USB_DP_PIN << 15), FJ_USB_ACK_OFF);
	dma_config(FJ_USB_ACK_DMA, FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ |
		   FJ_DMA_CTRL_CHAIN_TO(FJ_USB_ACK_DMA) | FJ_DMA_CTRL_TREQ(FJ_USB_DREQ_PIO0_TX2));
	writel(FJ_USB_PIO0_BASE + FJ_PIO_TXF0 + 4u * FJ_USB_ACK_SM, fj_usb_dma(FJ_USB_ACK_DMA) + FJ_DMA_WRITE_ADDR);
	dma_config(FJ_USB_RX_DMA, 0);		/* rx_arm writes each meter's channel for the speed */
	dma_config(FJ_USB_RXM_DMA, 0);

	fj_usb_sm_enable(FJ_USB_TX_SM, true);	/* stalls on the empty FIFO, bus released */
	ready = true;
	mutex_unlock(&host_lock);
	pr_info("PIO0 sm0 tx, sm1/sm3 the run meters, dma1/dma2/dma11, %u cycles/bit, D+/D- GPIO%u/%u, VBUS on\n",
		timing.cycles_per_bit, FJ_USB_DP_PIN, FJ_USB_DM_PIN);
	return 0;
}

/* ---- receive ---- */

/*
 * Both run meters armed for a capture at @ls's speed, started in one write: each machine in the loop its line idles
 * in (D+ high, D- low - full speed's polarity, which a hub keeps for low speed upstream), X all ones, its pushes
 * @width bytes, its DMA taking each push from the top lane of its FIFO (the field is in the top bits, shifting right)
 * into its half of the staging. The capture opens with our own stream's first K, which ends both lines' first runs.
 */
static void rx_arm(bool ls)
{
	const unsigned int width = ls ? 2u : 1u;
	void __iomem *pio = fj_usb_pio();
	unsigned int k;

	if (width != rx_width) {
		void __iomem *mem = pio + FJ_PIO_INSTR_MEM0;

		writel(FJ_PIO_IN_X(8 * width), mem + 4u * (FJ_USB_RX_OFF + 2));
		writel(FJ_PIO_IN_X(8 * width), mem + 4u * (FJ_USB_RX_OFF + 6));
		rx_width = width;
	}
	for (k = 0; k < 2; k++) {
		const unsigned int sm = k ? FJ_USB_RXM_SM : FJ_USB_RX_SM, ch = k ? FJ_USB_RXM_DMA : FJ_USB_RX_DMA;
		void __iomem *d = fj_usb_dma(ch);

		fj_usb_sm_enable(sm, false);
		fj_usb_dma_abort(ch);
		writel(FJ_PIO_SHIFTCTRL_FJOIN_RX | FJ_PIO_SHIFTCTRL_IN_RIGHT | FJ_PIO_SHIFTCTRL_AUTOPUSH |
		       FJ_PIO_SHIFTCTRL_PUSH_THRESH(8 * width), fj_usb_sm(sm) + FJ_PIO_SM_SHIFTCTRL);
		fj_usb_sm_clear_fifos(sm);
		fj_usb_sm_restart(sm);
		fj_usb_sm_exec(sm, FJ_PIO_MOV_X_NOT_NULL);
		fj_usb_sm_exec(sm, FJ_PIO_JMP(FJ_USB_RX_OFF + (k ? 4 : 1)));	/* D+ idles high, D- low */
		writel((width == 2 ? FJ_DMA_CTRL_SIZE_16 : FJ_DMA_CTRL_SIZE_8) | FJ_DMA_CTRL_INCR_WRITE |
		       FJ_DMA_CTRL_CHAIN_TO(ch) | FJ_DMA_CTRL_TREQ(FJ_USB_DREQ_RX(sm)) | FJ_DMA_CTRL_EN |
		       FJ_DMA_CTRL_ERRORS, d + FJ_DMA_AL1_CTRL);
		writel(FJ_USB_PIO0_BASE + FJ_PIO_RXF0 + 4u * FJ_USB_SM_NUM(sm) + 4u - width, d + FJ_DMA_READ_ADDR);
		writel((u32)(uintptr_t)(k ? rx_dm : rx_dp), d + FJ_DMA_WRITE_ADDR);
		writel(FJ_USB_RX_BYTES / width, d + FJ_DMA_AL1_TRANS_COUNT_TRIG);
	}
	/* both meters enabled and their dividers restarted in one write */
	fj_usb_pio_ctrl_set(FJ_USB_RX_SM, FJ_PIO_CTRL_SM_ENABLE(FJ_USB_SM_NUM(FJ_USB_RX_SM)) |
			    FJ_PIO_CTRL_SM_ENABLE(FJ_USB_SM_NUM(FJ_USB_RXM_SM)) |
			    FJ_PIO_CTRL_CLKDIV_RESTART(FJ_USB_SM_NUM(FJ_USB_RX_SM)) |
			    FJ_PIO_CTRL_CLKDIV_RESTART(FJ_USB_SM_NUM(FJ_USB_RXM_SM)));
}

/* the runs a meter's DMA has written so far */
static u32 rx_runs(unsigned int ch, const u8 *base)
{
	u32 n = (fj_usb_dma_write_addr(ch) - (u32)(uintptr_t)base) / rx_width;

	return n > FJ_USB_RX_BYTES / rx_width ? FJ_USB_RX_BYTES / rx_width : n;
}

/*
 * The capture ends when neither line has moved for FJ_USB_QUIET_CELLS_FS (or _LS) after our stream is out - a reply's
 * EOP ends in J, a run that is never pushed, and a device turns around within 7.5 bit times of our EOP - or when a
 * meter's half is full, or at the deadline.
 */
static s64 rx_clock(void)
{
	return ktime_get_ns();
}

static void rx_wait(unsigned int timeout_us)
{
	const s64 quiet_ns = rx_ls ? (s64)FJ_USB_QUIET_CELLS_LS * 1000000000 / 1500000 :
				     (s64)FJ_USB_QUIET_CELLS_FS * 1000000000 / 12000000;
	ktime_t start = ktime_get(), deadline = ktime_add_us(start, timeout_us);
	struct fj_usb_runs_quiet q;
	bool timed_out = false;

	fj_usb_runs_quiet_start(&q, ktime_to_ns(start));
	while (fj_usb_dma_busy(FJ_USB_RX_DMA) && fj_usb_dma_busy(FJ_USB_RXM_DMA)) {
		/*
		 * The clock first, then the look, and a change stamped by the clock after it (fj_usb_runs_quiet_step): an
		 * interrupt anywhere in a look only makes the quiet look shorter. With the runs read before the clock, a
		 * stale "nothing new" got a late time (16 hub polls failed in a row under a 1 kHz NMI profiler); stamped
		 * with the clock before, our stream seen going after an interrupt was dated from before it.
		 */
		ktime_t now = ktime_get();
		u32 runs = rx_runs(FJ_USB_RX_DMA, rx_dp) + rx_runs(FJ_USB_RXM_DMA, rx_dm);
		/* Our own stream is in the capture too: it must be out before quiet can mean anything. */
		bool own = fj_usb_dma_busy(FJ_USB_TX_DMA) || !fj_usb_tx_fifo_empty();

		if (fj_usb_runs_quiet_step(&q, ktime_to_ns(now), runs, own, rx_clock, quiet_ns))
			break;
		if (ktime_after(now, deadline)) {
			timed_out = true;
			break;
		}
	}
	fj_usb_dma_abort(FJ_USB_RX_DMA);
	fj_usb_dma_abort(FJ_USB_RXM_DMA);
	fj_usb_sm_enable(FJ_USB_RX_SM, false);
	fj_usb_sm_enable(FJ_USB_RXM_SM, false);
	last.captured_words = rx_runs(FJ_USB_RX_DMA, rx_dp);
	last.quiet_words = rx_runs(FJ_USB_RXM_DMA, rx_dm);
	last.timed_out = timed_out;
	last.wait_us = (u32)ktime_us_delta(ktime_get(), start);
}

/* Decode packet @index of the last capture into last.reply; returns its length or FJ_USB_E*. */
static int rx_packet(unsigned int index, bool ls)
{
	const u32 t0 = dwt_cycles();
	size_t n = fj_usb_from_runs(recovered, sizeof(recovered), rx_dp, last.captured_words, rx_dm, last.quiet_words,
				    false, timing.cycles_per_bit * (ls ? FJ_USB_LS_REPEAT : 1u), rx_width, index + 1);
	size_t i, count = 0;

	for (i = 0; i < n; i++)
		if (recovered[i] == FJ_USB_SE0 && i && recovered[i - 1] != FJ_USB_SE0)
			count++;
	last.packets = (u32)count;
	last.reply_len = fj_usb_packet(last.reply, sizeof(last.reply), recovered, n, index);
	last.decode_cycles = dwt_cycles() - t0;
	return last.reply_len;
}

/*
 * ---- streams encoded once ----
 *
 * An endpoint's IN token and the ACK at each speed are the same words on every poll: a stream depends on the
 * address, the endpoint and the speed alone (fj_usb_stream()), so these are a memo, never stale - an address
 * reused by another device of the same speed has the same token. Encoding them on every poll was the driver's
 * largest cost (2.6% of the idle machine, profiled), and the ACK's ran inside the gate, interrupts off. The
 * memos are in SRAM and the channels read them in place, with no copy; tx_words keeps the packets packed on
 * each send.
 */
struct fj_usb_tx_stream {
	bool valid, ls;
	u8 addr, ep;
	u16 states, words;
	u32 w[FJ_USB_STREAM_WORDS];
};

/* in SRAM (fruitjam_usb_hw.h), the channels reading a stream's words where it was encoded; zeroed at init */
static struct fj_usb_tx_stream *const in_streams = (struct fj_usb_tx_stream *)FJ_USB_MEMO_ADDR;
static struct fj_usb_tx_stream *const ack_streams =	/* full speed, low speed */
	(struct fj_usb_tx_stream *)FJ_USB_MEMO_ADDR + FJ_USB_IN_STREAMS;
static bool tx_settle(void);

/* SRAM, not .bss: no stream is valid until encoded */
static void memos_reset(void)
{
	BUILD_BUG_ON(sizeof(struct fj_usb_tx_stream) * FJ_USB_MEMO_STREAMS != FJ_USB_MEMO_BYTES);
	memset(in_streams, 0, FJ_USB_MEMO_BYTES);
}

/* The IN token's stream for an endpoint: encoded the first time it is asked for, under host_lock. */
static const struct fj_usb_tx_stream *in_stream(u8 addr, u8 ep, bool ls)
{
	struct fj_usb_tx_stream *s, *slot = &in_streams[addr % FJ_USB_IN_STREAMS];	/* full: one is replaced */
	u8 tok[3];
	size_t n = 0;

	for (s = in_streams; s < in_streams + FJ_USB_IN_STREAMS; s++) {
		if (s->valid && s->addr == addr && s->ep == ep && s->ls == ls)
			return s;
		if (!s->valid)
			slot = s;
	}
	tx_settle();	/* the channel may still be reading the slot about to be encoded */
	fj_usb_token(tok, FJ_USB_PID_IN, addr, ep);
	slot->words = (u16)fj_usb_stream(slot->w, FJ_USB_STREAM_WORDS, states, sizeof(states), 0, tok, 3, ls, &n);
	slot->valid = slot->words != 0;
	slot->addr = addr;
	slot->ep = ep;
	slot->ls = ls;
	slot->states = (u16)n;
	return slot->valid ? slot : NULL;
}

/*
 * The ACK's stream at a speed. The lead: the EOP detector fires at the SE0->J edge, which is the START of the
 * sender's one-bit J. Drive J through that bit and the turnaround (released would read both-high while D-
 * decays): 3 bit times at full speed; at low speed the sender's J is 8 of our entries and the PRE that follows
 * must not start inside it, so 8 + 12.
 */
static const struct fj_usb_tx_stream *ack_stream(bool ls)
{
	struct fj_usb_tx_stream *s = &ack_streams[ls];
	u8 ack = fj_usb_pid_byte(FJ_USB_PID_ACK);
	size_t n = 0;

	if (!s->valid) {
		s->words = (u16)fj_usb_stream(s->w, min_t(size_t, FJ_USB_STREAM_WORDS, FJ_USB_ACK_WORDS), ack_states,
					      sizeof(ack_states), ls ? FJ_USB_LS_REPEAT + 12u : 3u, &ack, 1, ls, &n);
		s->states = (u16)n;
		s->ls = ls;
		s->valid = s->words != 0;
	}
	return s->valid ? s : NULL;
}

/* ---- the hardware handshake ---- */

/* Load the ACK stream and start the state machine before the IN token goes out. */
static void ack_arm(bool ls)
{
	void __iomem *d = fj_usb_dma(FJ_USB_ACK_DMA);
	const struct fj_usb_tx_stream *s = ack_stream(ls);
	size_t words;

	last.acked = false;
	if (!s)
		return;
	words = s->words;
	fj_usb_sm_enable(FJ_USB_ACK_SM, false);
	fj_usb_dma_abort(FJ_USB_ACK_DMA);
	fj_usb_sm_clear_fifos(FJ_USB_ACK_SM);
	{	/* the settle count: (y + 1) x 16 cycles before both-low is believed */
		u16 settle = FJ_PIO_SET_Y(ls ? 5u : 0u);

		load_program(FJ_USB_ACK_SM, FJ_USB_ACK_OFF + 3, &settle, 1);
	}
	fj_usb_sm_restart(FJ_USB_ACK_SM);
	fj_usb_sm_exec(FJ_USB_ACK_SM, FJ_PIO_JMP(FJ_USB_ACK_OFF));
	writel(readl(d + FJ_DMA_AL1_CTRL) | FJ_DMA_CTRL_EN | FJ_DMA_CTRL_ERRORS, d + FJ_DMA_AL1_CTRL);
	writel((u32)(uintptr_t)s->w, d + FJ_DMA_READ_ADDR);	/* the stream in place */
	writel((u32)words, d + FJ_DMA_AL1_TRANS_COUNT_TRIG);	/* fills the FIFO, then waits for the SM */
	fj_usb_sm_enable(FJ_USB_ACK_SM, true);
	ack_armed = true;
}

static void ack_disarm(void)
{
	if (!ack_armed)
		return;
	/* Fired if the stream was consumed (the SM is stalled on the empty FIFO with the DMA done). */
	if (!fj_usb_dma_busy(FJ_USB_ACK_DMA) &&
	    (readl(fj_usb_pio() + FJ_PIO_FSTAT) & FJ_PIO_FSTAT_TXEMPTY(FJ_USB_ACK_SM)))
		last.acked = true;
	fj_usb_sm_enable(FJ_USB_ACK_SM, false);
	fj_usb_dma_abort(FJ_USB_ACK_DMA);
	fj_usb_sm_clear_fifos(FJ_USB_ACK_SM);
	ack_armed = false;
}

/* ---- transmit ---- */

static bool tx_settle(void)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), 2);

	while (fj_usb_dma_busy(FJ_USB_TX_DMA)) {
		if (ktime_after(ktime_get(), deadline)) {
			fj_usb_dma_abort(FJ_USB_TX_DMA);
			return false;
		}
	}
	return true;
}

/*
 * Wait for the previous packet to leave, 2 us of idle, arm RX (unless this is
 * a SOF), then DMA the words into the TX FIFO.
 */
static void tx_launch(const struct fj_usb_tx_stream *s, size_t n, bool arm)
{
	void __iomem *d = fj_usb_dma(FJ_USB_TX_DMA);
	ktime_t deadline = ktime_add_ms(ktime_get(), 2);
	s64 t0 = ktime_get_ns(), t1, t2, t3;
	unsigned long irq;
	const u32 *src = tx_words;
	size_t words;

	while (!fj_usb_tx_fifo_empty()) {
		if (ktime_after(ktime_get(), deadline)) {
			fj_usb_sm_clear_fifos(FJ_USB_TX_SM);
			break;
		}
	}
	udelay(2);
	tx_settle();	/* the previous stream's DMA must be done with tx_words before they are rewritten */
	t1 = ktime_get_ns();
	if (s) {		/* a stream encoded once: read in place */
		words = s->words;
		n = s->states;
		src = s->w;
	} else {
		words = fj_usb_pack(tx_words, FJ_USB_TX_WORDS, states, n);
	}
	if (!words)
		return;
	last.tx_entries = (u32)n;
	t2 = ktime_get_ns();
	frames_gate(&irq);	/* interrupts off from here until the stream is launched */
	t3 = ktime_get_ns();
	if (ack_request) {
		ack_arm(ack_request > 1);
		ack_request = 0;
	}
	if (arm)
		rx_arm(rx_ls);
	writel(readl(d + FJ_DMA_AL1_CTRL) | FJ_DMA_CTRL_EN | FJ_DMA_CTRL_ERRORS, d + FJ_DMA_AL1_CTRL);
	writel((u32)(uintptr_t)src, d + FJ_DMA_READ_ADDR);
	writel((u32)words, d + FJ_DMA_AL1_TRANS_COUNT_TRIG);
	last.launch_ns = ktime_get_ns();
	local_irq_restore(irq);
	last.settle_us = (u32)div_s64(t1 - t0, 1000);
	last.pack_us = (u32)div_s64(t2 - t1, 1000);
	last.gate_us = (u32)div_s64(t3 - t2, 1000);
	last.arm_us = (u32)div_s64(last.launch_ns - t3, 1000);
}

static void tx_states(size_t n, bool arm)
{
	tx_launch(NULL, n, arm);
}

/* One packet; behind the hub at low speed it carries a PRE and runs at x8. */
static size_t states_one(size_t n, const u8 *pkt, size_t len, bool ls)
{
	if (ls) {
		n = fj_usb_states_pre(states, sizeof(states), n);
		if (!n)
			return 0;
	}
	return fj_usb_states_packet(states, sizeof(states), n, pkt, len, ls ? FJ_USB_LS_REPEAT : 1u);
}

static void tx_packet(const u8 *pkt, size_t len, bool arm, bool ls)
{
	size_t n = states_one(0, pkt, len, ls);

	if (arm)
		rx_ls = ls;
	if (n)
		tx_states(n, arm);
}

/* Two packets in one stream with two J bit times between: SETUP + DATA0, OUT + DATA1. */
static void tx_two(const u8 *a, size_t alen, const u8 *b, size_t blen, bool ls)
{
	unsigned int gap = 2u * (ls ? FJ_USB_LS_REPEAT : 1u), i;
	size_t n = states_one(0, a, alen, ls);

	if (!n || n + gap > sizeof(states))
		return;
	for (i = 0; i < gap; i++)
		states[n++] = FJ_USB_J;
	n = states_one(n, b, blen, ls);
	rx_ls = ls;
	if (n)
		tx_states(n, true);
}

void fj_usb_host_frame_now(void)
{
	u8 sof[3];

	if (!ready || frames_on)	/* the hardware is framing the bus */
		return;
	fj_usb_sof(sof, frame);
	frame = (u16)((frame + 1) & 0x7ff);
	tx_packet(sof, 3, false, false);
}

/* ---- frames in hardware ---- */

/*
 * Wait for a point in the frame that leaves room for a whole transaction
 * and return with interrupts off; the caller launches its stream and
 * restores them. The window is closed for the frame's last 323 us and its
 * SOF, so it opens again within ~430 us: the wait spins to it with
 * interrupts on. A sleep here paid a whole wake per try - the timer's firing,
 * the switch - and set the manager's worst launch: spinning took the gate's
 * longest wait from 2.3 ms to 0.7 and the latest launch from 3.8 ms to 2.6
 * (the launches past 1 ms are the wake's own tail). Past
 * FJ_USB_GATE_SPIN_NS the frames have stalled and the wait sleeps, so a
 * stuck frame machine cannot hold the CPU. Without hardware frames it only
 * disables interrupts.
 */
#define FJ_USB_GATE_SPIN_NS	1500000
static void frames_gate(unsigned long *irq)
{
	s64 spin_until = 0;

	last.gate_pc = 12;
	last.gate_waits = 0;
	for (;;) {
		u32 pc;

		local_irq_save(*irq);
		if (!frames_on)
			return;
		pc = readl(fj_usb_sm(FJ_USB_FRAME_SM) + FJ_PIO_SM_ADDR) - FJ_USB_FRAME_OFF;
		if (!last.gate_waits)
			last.gate_pc = pc < 12 ? (u8)pc : 12;
		if (pc >= FJ_USB_FRAME_PC_SLOT0 && pc <= FJ_USB_FRAME_PC_LATEST &&
		    !fj_usb_dma_busy(FJ_USB_SOF_DMA) && fj_usb_tx_fifo_empty())
			return;
		local_irq_restore(*irq);
		if (!last.gate_waits) {
			last.gate_waits = 1;	/* this launch found the window closed */
			spin_until = ktime_get_ns() + FJ_USB_GATE_SPIN_NS;
		}
		if (ktime_get_ns() < spin_until)
			cpu_relax();
		else
			usleep_range(100, 200);
	}
}

void fj_usb_host_frames(bool on)
{
	void __iomem *tick = fj_usb_dma(FJ_USB_TICK_DMA), *sofd = fj_usb_dma(FJ_USB_SOF_DMA);

	if (!ready || on == frames_on)
		return;
	mutex_lock(&host_lock);
	if (on) {
		sm_init(FJ_USB_FRAME_SM,
			((FJ_USB_FRAME_OFF + 11) << 12) | (FJ_USB_FRAME_OFF << 7) | FJ_PIO_EXECCTRL_STATUS_RX_LT(1),
			0, 0, FJ_USB_FRAME_OFF);
		writel(FJ_USB_FRAME_CLKDIV << 16, fj_usb_sm(FJ_USB_FRAME_SM) + FJ_PIO_SM_CLKDIV);
		fj_usb_sm_clkdiv_restart(FJ_USB_FRAME_SM);
		/* SOF channel: enabled, not triggered; the tick channel's chain starts it. */
		dma_config(FJ_USB_SOF_DMA, FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ | FJ_DMA_CTRL_RING_SIZE(FJ_USB_SOF_RING) |
			   FJ_DMA_CTRL_CHAIN_TO(FJ_USB_TICK_DMA) | FJ_DMA_CTRL_TREQ(FJ_USB_DREQ_PIO0_TX0) | FJ_DMA_CTRL_IRQ_QUIET);
		writel((u32)(uintptr_t)sof_words, sofd + FJ_DMA_READ_ADDR);
		writel(FJ_USB_PIO0_BASE + FJ_PIO_TXF0 + 4u * FJ_USB_TX_SM, sofd + FJ_DMA_WRITE_ADDR);
		writel(FJ_USB_SOF_WORDS, sofd + FJ_DMA_TRANS_COUNT);
		writel(readl(sofd + FJ_DMA_AL1_CTRL) | FJ_DMA_CTRL_EN, sofd + FJ_DMA_AL1_CTRL);
		/* Tick channel: one word from the frame clock's RX FIFO into a sink, then the SOF channel. */
		dma_config(FJ_USB_TICK_DMA, FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_CHAIN_TO(FJ_USB_SOF_DMA) |
			   FJ_DMA_CTRL_TREQ(FJ_USB_DREQ_RX(FJ_USB_FRAME_SM)) | FJ_DMA_CTRL_IRQ_QUIET);
		writel(FJ_USB_PIO_ADDR(FJ_USB_FRAME_SM) + FJ_PIO_RXF0 + 4u * FJ_USB_FRAME_SM_NUM, tick + FJ_DMA_READ_ADDR);
		writel((u32)FJ_USB_TICK_SINK_ADDR, tick + FJ_DMA_WRITE_ADDR);
		writel(readl(tick + FJ_DMA_AL1_CTRL) | FJ_DMA_CTRL_EN, tick + FJ_DMA_AL1_CTRL);
		writel(1, tick + FJ_DMA_AL1_TRANS_COUNT_TRIG);	/* armed: waits for the first tick */
		frames_on = true;
		fj_usb_sm_enable(FJ_USB_FRAME_SM, true);
	} else {
		ktime_t deadline;

		frames_on = false;
		fj_usb_sm_enable(FJ_USB_FRAME_SM, false);
		/*
		 * As erratum RP2350-E5 asks, both halves of a chained pair are disabled before either is aborted; the
		 * tick channel waits on a request that will not come, so it is pointed at the permanent one.
		 */
		writel((readl(sofd + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN), sofd + FJ_DMA_AL1_CTRL);
		writel((readl(tick + FJ_DMA_AL1_CTRL) & ~(FJ_DMA_CTRL_EN | FJ_DMA_CTRL_TREQ_MASK)) |
		       FJ_DMA_CTRL_TREQ(FJ_DMA_TREQ_FORCE), tick + FJ_DMA_AL1_CTRL);
		fj_usb_dma_abort(FJ_USB_SOF_DMA);
		fj_usb_dma_abort(FJ_USB_TICK_DMA);
		fj_usb_sm_clear_fifos(FJ_USB_FRAME_SM);
		deadline = ktime_add_us(ktime_get(), 1000);
		while (!fj_usb_tx_fifo_empty() && !ktime_after(ktime_get(), deadline))
			;
		udelay(2);
	}
	mutex_unlock(&host_lock);
}
EXPORT_SYMBOL_GPL(fj_usb_host_frames);

/* Bus reset, with the TX SM driving SE0 through the PIO pin group. */
void fj_usb_host_bus_reset(void)
{
	unsigned int ms;
	bool frames = frames_on;

	if (!ready)
		return;
	fj_usb_host_frames(false);	/* no frame may be transmitted into the reset */
	tx_settle();
	fj_usb_sm_enable(FJ_USB_TX_SM, false);
	fj_usb_sm_set_dpdm(FJ_USB_TX_SM, false, 0);	/* SE0 */
	fj_usb_sm_set_dpdm(FJ_USB_TX_SM, true, 3);	/* drive both */
	msleep(FJ_USB_RESET_HOLD_MS);
	fj_usb_sm_set_dpdm(FJ_USB_TX_SM, true, 0);	/* release */
	fj_usb_sm_clear_fifos(FJ_USB_TX_SM);
	fj_usb_sm_restart(FJ_USB_TX_SM);
	fj_usb_sm_exec(FJ_USB_TX_SM, FJ_PIO_JMP(FJ_USB_TX_OFF));
	fj_usb_sm_enable(FJ_USB_TX_SM, true);
	for (ms = 0; ms < FJ_USB_RESET_SOF_MS; ms++) {
		fj_usb_host_frame_now();
		udelay(1000);
	}
	if (frames)
		fj_usb_host_frames(true);
}

/* ---- transactions ---- */

bool fj_usb_host_setup2(u8 addr, const u8 setup8[8], bool ls)
{
	u8 tok[3], data[11];
	int len;

	if (!ready)
		return false;
	mutex_lock(&host_lock);
	fj_usb_token(tok, FJ_USB_PID_SETUP, addr, 0);
	fj_usb_data(data, FJ_USB_PID_DATA0, setup8, 8);
	tx_two(tok, 3, data, 11, ls);
	rx_wait(FJ_USB_CTRL_TIMEOUT_US);
	len = rx_packet(2, ls);	/* our SETUP, our DATA0, then the device's ACK */
	mutex_unlock(&host_lock);
	return len == 1 && (last.reply[0] & 0x0f) == FJ_USB_PID_ACK;
}
EXPORT_SYMBOL_GPL(fj_usb_host_setup2);

int fj_usb_host_in2(u8 addr, u8 ep, u8 *out, size_t out_max, bool ls)
{
	const struct fj_usb_tx_stream *s;
	int len, ret;

	if (!ready)
		return FJ_USB_NOTREADY;
	mutex_lock(&host_lock);
	ack_request = ls ? 2 : 1;	/* the hardware ACKs at the reply's EOP, before its CRC is known */
	s = in_stream(addr, ep, ls);	/* the token's stream, encoded once */
	if (s) {
		rx_ls = ls;
		tx_launch(s, 0, true);
	} else {
		u8 tok[3];

		fj_usb_token(tok, FJ_USB_PID_IN, addr, ep);
		tx_packet(tok, 3, true, ls);
	}
	rx_wait(FJ_USB_CTRL_TIMEOUT_US);
	ack_disarm();
	len = rx_packet(1, ls);
	if (len == FJ_USB_ENOPKT) {
		ret = FJ_USB_SILENT;
	} else if (len < 0) {
		ret = FJ_USB_BAD;
	} else if ((last.reply[0] & 0x0f) == FJ_USB_PID_NAK) {
		ret = FJ_USB_NAK;
	} else if ((last.reply[0] & 0x0f) == FJ_USB_PID_STALL) {
		ret = FJ_USB_STALL;
	} else if ((last.reply[0] & 0x0f) != FJ_USB_PID_DATA0 &&
		   (last.reply[0] & 0x0f) != FJ_USB_PID_DATA1) {
		ret = FJ_USB_BAD;
	} else if (len < 3 || !fj_usb_crc16_ok(last.reply + 1, (size_t)len - 1)) {
		ret = FJ_USB_BAD;	/* a bad CRC, which the hardware has already acknowledged */
	} else {
		ret = len - 3;
		if ((size_t)ret > out_max)
			ret = (int)out_max;
		memcpy(out, last.reply + 1, (size_t)ret);
	}
	mutex_unlock(&host_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(fj_usb_host_in2);

int fj_usb_host_control_nodata(u8 addr, const u8 setup8[8], bool ls)
{
	unsigned int naks = 0, silences = 0;
	u8 dummy[8];
	int r;

	if (!fj_usb_host_setup2(addr, setup8, ls))
		return FJ_USB_SILENT;
	for (;;) {
		if (naks + silences) {
			fj_usb_host_frame_now();
			udelay(8);
		}
		r = fj_usb_host_in2(addr, 0, dummy, sizeof(dummy), ls);	/* the zero-length status DATA1 */
		if (r == FJ_USB_NAK && ++naks < FJ_USB_IN_NAKS)
			continue;
		if (r == FJ_USB_SILENT && ++silences < FJ_USB_IN_SILENCES)
			continue;
		break;
	}
	return r >= 0 ? 0 : r;
}
EXPORT_SYMBOL_GPL(fj_usb_host_control_nodata);

int fj_usb_host_control_read2(u8 addr, const u8 setup8[8], u8 *out, size_t out_max, bool ls, unsigned int ep0)
{
	size_t want = (size_t)setup8[6] | ((size_t)setup8[7] << 8), got = 0;
	u8 tok[3], data[3];

	if (!ep0)
		ep0 = FJ_USB_EP0_SIZE;
	if (!fj_usb_host_setup2(addr, setup8, ls))
		return FJ_USB_SILENT;
	if (want > out_max)
		want = out_max;
	while (got < want) {
		unsigned int naks = 0, silences = 0;
		int r;

		for (;;) {
			if (naks + silences) {
				fj_usb_host_frame_now();
				udelay(8);
			}
			r = fj_usb_host_in2(addr, 0, out + got, want - got, ls);
			if (r == FJ_USB_NAK && ++naks < FJ_USB_IN_NAKS)
				continue;
			if (r == FJ_USB_SILENT && ++silences < FJ_USB_IN_SILENCES)
				continue;
			break;
		}
		if (r < 0)
			return got ? (int)got : r;
		got += (size_t)r;
		if ((size_t)r < ep0)
			break;
	}
	/* Status stage: OUT + zero-length DATA1; the reply is not required. */
	mutex_lock(&host_lock);
	fj_usb_token(tok, FJ_USB_PID_OUT, addr, 0);
	fj_usb_data(data, FJ_USB_PID_DATA1, NULL, 0);
	tx_two(tok, 3, data, 3, ls);
	rx_wait(FJ_USB_CTRL_TIMEOUT_US);
	mutex_unlock(&host_lock);
	return (int)got;
}
EXPORT_SYMBOL_GPL(fj_usb_host_control_read2);
