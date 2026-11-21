// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The Fruit Jam's SD card engine: identification, CMD17 and CMD18 reads, CMD24 and CMD25 writes, over the card's
 * native four-bit bus. The commands go out on PIO1 (state machine 2) or bit-banged through SIO, the data comes in
 * through a PIO receiver (state machine 1) and the DMA, and goes out through a PIO transmitter overlaid on the same
 * state machine. The SD framing, the CRC polynomials and their bit order, and the initialization sequence are the
 * SD Association's Physical Layer Simplified Specification's (sections 4 and 5); the board's pins and blocks are
 * fruitjam_sd_hw.h's.
 */
#define pr_fmt(fmt) "fruitjam-sd: " fmt

#include "fruitjam_sd.h"
#include "fruitjam_sd_hw.h"	/* the board's fixed primitives, inline: no table of operations */
#ifdef __KERNEL__
#include <linux/string.h>
#include <linux/printk.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/errno.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/completion.h>
#include <asm/cacheflush.h>
#include <linux/dma-direction.h>
#else
#include <string.h>
#endif

/*
 * The engine lease: the block device, the bring-up, init and shutdown share one owner for a command, data and busy
 * epoch. It nests for the task that holds it, so the bring-up holds it across several sector operations without
 * releasing the wire.
 */
#ifdef __KERNEL__
static DEFINE_MUTEX(fj_sd_engine_lease);
static struct task_struct *fj_sd_lease_owner;
static unsigned int fj_sd_lease_depth;
static unsigned int fj_sd_lease_timeouts;
/* A bounded wait first, then a warning and an unbounded one: a holder past this is worth a line in the log. */
enum { FJ_SD_LEASE_WAIT_MS = 500 };

static int fj_sd_lease_lock_timeout(unsigned int wait_ms)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(wait_ms);

	for (;;) {
		if (mutex_trylock(&fj_sd_engine_lease))
			return 0;
		if (time_after_eq(jiffies, deadline))
			return -ETIMEDOUT;
		usleep_range(200, 500);
	}
}

void fruitjam_sd_lease_acquire(void)
{
	if (fj_sd_lease_owner == current) {
		fj_sd_lease_depth++;
		return;
	}
	if (fj_sd_lease_lock_timeout(FJ_SD_LEASE_WAIT_MS)) {
		++fj_sd_lease_timeouts;
		pr_warn("lease wait %ums timed out (timeouts=%u); blocking\n",
			FJ_SD_LEASE_WAIT_MS, fj_sd_lease_timeouts);
		mutex_lock(&fj_sd_engine_lease);
	}
	fj_sd_lease_owner = current;
	fj_sd_lease_depth = 1;
}

void fruitjam_sd_lease_release(void)
{
	if (fj_sd_lease_owner != current || !fj_sd_lease_depth) {
		pr_err("lease release mismatch owner=%p current=%p depth=%u\n",
		       fj_sd_lease_owner, current, fj_sd_lease_depth);
		return;
	}
	if (--fj_sd_lease_depth)
		return;
	fj_sd_lease_owner = NULL;
	mutex_unlock(&fj_sd_engine_lease);
}
#else
void fruitjam_sd_lease_acquire(void) {}
void fruitjam_sd_lease_release(void) {}
#endif

enum { CAPTURE_WORDS = 131, INIT_US = 2000000, READ_US = 200000, ABORT_US = 1000 };
/* captures back to back in the SRAM bounce: a CMD18 stream fills one while the other is decoded */
enum { CAPTURE_BUFFERS = 2 };
/* CMD6 mode 0: group 1 (access mode) function 1, high speed, asked; groups 2-6 left (0xf) */
#define FJ_SD_CMD6_ASK_HS 0x00fffff1u
#define FJ_SD_CMD6_SET_HS 0x80fffff1u		/* mode 1: group 1 to function 1, high speed */
#define FJ_SD_CMD6_SET_DEFAULT 0x80fffff0u	/* and back to function 0 */
/* A high-speed trial runs: its failures are expected, and log at debug. */
static bool training;
static struct fruitjam_sd_hs hs;
#ifdef __KERNEL__
#define sd_err(...) do { if (training) pr_debug(__VA_ARGS__); else pr_err(__VA_ARGS__); } while (0)
#endif
static struct fj_sd_hw hw = { .sm = -1, .dma = -1 };
#ifdef __KERNEL__
static DECLARE_COMPLETION(fj_sd_block_done);
static bool fj_sd_dma_irq_ok;
static struct fruitjam_sd_info info;

static irqreturn_t fj_sd_dma_isr(int irq, void *dev)
{
	(void)irq;
	(void)dev;
	if (!fj_hw_dma_stream_irq())
		return IRQ_NONE;
	fj_hw_dma_stream_ack();
	info.dma_irqs++;
	complete(&fj_sd_block_done);
	return IRQ_HANDLED;
}

/*
 * A stream block's completion interrupt, DMA_IRQ_1, named by the device tree's sdma node. Without it a stream still
 * runs: each block's completion is polled instead.
 */
static void fj_sd_dma_irq_claim(void)
{
	struct device_node *np;
	int virq, ret;

	if (fj_sd_dma_irq_ok)
		return;
	np = of_find_compatible_node(NULL, NULL, "fruitjam,sd-dma");
	if (!np) {
		pr_err("sd dma irq: no fruitjam,sd-dma node\n");
		return;
	}
	virq = irq_of_parse_and_map(np, 0);
	of_node_put(np);
	if (!virq) {
		pr_err("sd dma irq: the sdma node's interrupt did not map\n");
		return;
	}
	ret = request_irq((unsigned int)virq, fj_sd_dma_isr, 0, "fjsd-dma", NULL);
	if (ret) {
		pr_err("sd dma irq: request %d failed %d\n", virq, ret);
		return;
	}
	fj_hw_dma_stream_irq_on();
	fj_sd_dma_irq_ok = true;
	pr_info("stream completion on DMA_IRQ_1 virq %d, chain channel %u\n", virq, FJ_SD_DMA_CHAIN);
}
#endif
/* The last PIO transmitter failure's bits (fj_hw_tx_shift_frame): 8 park, 32 feed, 64 DMA error, 0x100 arguments */
u32 fj_sd_pio_tx_diag;

static struct fruitjam_sd_info info = { .dma_channel = -1, .cleanup_ok = true };
static u64 init_deadline;
/*
 * The DMA's captures are in the RP2350's on-chip SRAM, not the PSRAM that is Linux's memory: DMA into PSRAM
 * completed with zeros where the CPU read through the XIP cache, and DMA through the uncached alias timed out.
 * Linux does not manage SRAM on this board (its memory node is the PSRAM alone), so the bounce has a fixed place,
 * CAPTURE_BUFFERS captures of 524 bytes from FJ_SD_CAPTURE_SRAM, then the DMA control block (fruitjam_sd_hw.h). Both
 * lie below the stub's fault record (0x2007ba00) and pstore's ramoops zone (0x2007bc00, the device tree's), and
 * above the boot stub's own SRAM, which is dead once Linux runs.
 */
#ifndef FJ_HW_CAPTURE /* Host tests supply their own buffer through their fruitjam_sd_hw.h. */
enum { FJ_SD_CAPTURE_SRAM = 0x2007ad00u };
#define FJ_HW_CAPTURE ((u32 *)(uintptr_t)FJ_SD_CAPTURE_SRAM)
#endif
static u32 *capture = FJ_HW_CAPTURE;
static bool app_pending;

static bool fail(enum fruitjam_sd_error error)
{
	info.error = error;
#ifdef __KERNEL__
	/*
	 * The bring-up reads three sectors past the card on purpose. That refusal is FJ_SD_RANGE and is reported
	 * once, as range_ok. A real fault stays an error.
	 */
	if (error == FJ_SD_RANGE || training)
		pr_debug("failed: error=%d\n", (int)error);
	else
		pr_err("failed: error=%d\n", (int)error);
#endif
	return false;
}

static u8 crc7(const u8 *bytes, unsigned int count)
{
	u8 crc = 0;

	while (count--) {
		u8 byte = *bytes++;

		for (unsigned int bit = 0; bit < 8; ++bit, byte <<= 1) {
			crc <<= 1;
			if ((byte ^ crc) & 0x80)
				crc ^= 9;
		}
	}
	return crc & 0x7f;
}

/*
 * SD Physical Layer 5.3: CSD[127:0] follows the eight-bit R2 prefix.
 * CRC protects the first 120 register bits, excluding that prefix.
 */
static bool csd_capacity(const u8 response[17])
{
	const u8 *csd = response + 1;

	info.capacity_bytes = info.sectors = 0;
	memcpy(info.csd, csd, sizeof(info.csd));
	if (response[0] != 0x3f) {
#ifdef __KERNEL__
		pr_err("frame: CSD response prefix 0x%02x\n", response[0]);
#endif
		return fail(FJ_SD_FRAME);
	}
	if (csd[15] != ((crc7(csd, 15) << 1) | 1))
		return fail(FJ_SD_CRC7);
	unsigned int structure = csd[0] >> 6, read_len = csd[5] & 15;
	u64 sectors;

	if (structure == 1 && info.high_capacity) {
		if (read_len != 9)
			return fail(FJ_SD_CAPACITY);
		u32 size = (u32)(csd[7] & 63) << 16 | (u32)csd[8] << 8 | csd[9];

		sectors = ((u64)size + 1) << 10; /* Includes 2^32, without wrap. */
	} else if (structure == 0 && !info.high_capacity) {
		if (read_len < 9 || read_len > 11)
			return fail(FJ_SD_CAPACITY);
		u32 size = (u32)(csd[6] & 3) << 10 | (u32)csd[7] << 2 | csd[8] >> 6;
		unsigned int mult = (csd[9] & 3) << 1 | csd[10] >> 7;

		sectors = ((u64)size + 1) << (mult + 2 + read_len - 9);
	} else {
		return fail(FJ_SD_CAPACITY); /* OCR mismatch or unsupported SDUC. */
	}
	info.sectors = sectors;
	info.capacity_bytes = sectors << 9;
	return true;
}

/*
 * The bit-banged clock: 2 us per edge while the card is identified (fOD, at most 400 kHz by the specification), the
 * data rate's delay once it is ready, so that a command then costs tens of microseconds, not half a millisecond, and
 * the busy poll spins a tenth as long before it sleeps.
 */
static bool clk_data_rate;

static void low(void)
{
	fj_hw_clock(false);
	if (clk_data_rate)
		fj_hw_delay_data();
	else
		fj_hw_delay2();
}

static void high(void)
{
	fj_hw_clock(true);
	if (clk_data_rate)
		fj_hw_delay_data();
	else
		fj_hw_delay2();
}

static unsigned int receive_bit(void)
{
	low();
	high();
	return fj_hw_cmd_get();
}

static void idle_clocks(unsigned int n)
{
	while (n--) {
		low();
		high();
	}
	low();
}

static bool init_expired(void)
{
	return init_deadline && fj_hw_now() >= init_deadline;
}

/* Validate commands this driver may emit before touching the wire. */
static bool command(u8 cmd, u32 arg)
{
	bool app = app_pending, allowed = false;
	u32 rca = (u32)info.rca << 16;

	app_pending = false;
	info.last_command = cmd;
	info.last_argument = arg;
	info.status = 0;
	info.response_sent = info.response_valid = info.status_ok = false;
	switch (cmd) {
	case 0:
	case 2:
	case 3:
		allowed = arg == 0;
		break;
	case 8:
		allowed = arg == 0x1aa;
		break;
	case 55:
		allowed = arg == rca;
		break;
	case 41:
		allowed = app && (arg == 0x00ff8000 || arg == 0x40ff8000);
		break;
	case 6:		/* ACMD6: the 4-bit bus; CMD6: the mode 0 query, and the switch only in a high-speed trial */
		allowed = app ? arg == 2 : info.ready && (arg == FJ_SD_CMD6_ASK_HS ||
			  (training && (arg == FJ_SD_CMD6_SET_HS || arg == FJ_SD_CMD6_SET_DEFAULT)));
		break;
	case 7:
	case 9:
		allowed = rca && arg == rca;
		break;
	case 16:
		allowed = arg == 512;
		break;
	case 17:
	case 18:
	case 24:
	case 25:
		allowed = info.ready;
		break;
	case 13:
		allowed = info.ready && arg == rca;
		break;
	case 12:
		allowed = info.ready && arg == 0;
		break;
	default:
		break;
	}
	if ((app && cmd != 6 && cmd != 41 && cmd != 55) || (cmd == 41 && !app))
		return fail(FJ_SD_SEQUENCE);
	if (!allowed)
		return fail(FJ_SD_ARGUMENT);
	if (init_expired())
		return fail(FJ_SD_INIT_TIMEOUT);

	u8 frame[6] = { (u8)(0x40 | cmd), arg >> 24, arg >> 16, arg >> 8, arg, 0 };
	u8 response[17] = {0};
	int by_pio = -1;

	frame[5] = (u8)(crc7(frame, 5) << 1) | 1;
	++info.command_count;
	/* a ready card's commands with 48-bit responses go through the PIO machine, edge for edge the clocks below */
	if (info.cmd_pio_on && info.ready && clk_data_rate && cmd != 0 && cmd != 2 && cmd != 9)
		by_pio = fj_hw_cmd_pio(&hw, frame, response);
	if (by_pio >= 0) {
		++info.cmd_pio;
		/*
		 * No start bit, or a capture failing its frame or CRC: the command fails as a bit-banged one would, and
		 * every later one is bit-banged. Nothing sends again a command the card may have acted on.
		 */
		if (!by_pio || response[0] != cmd || response[5] != ((crc7(response, 5) << 1) | 1)) {
			info.cmd_pio_on = false;
			++info.cmd_pio_errors;
			info.cmd_pio_bad_cmd = cmd;
			memcpy(info.cmd_pio_bad, response, sizeof(info.cmd_pio_bad));
		}
		if (!by_pio)
			return fail(FJ_SD_NO_RESPONSE);
	} else {
		fj_hw_cmd_output(true);
		for (unsigned int i = 0; i < 48; ++i) {
			low();
			fj_hw_cmd_put((frame[i / 8] >> (7 - i % 8)) & 1);
			high();
		}
		low();
		fj_hw_cmd_output(false);
		if (cmd == 0) {
			idle_clocks(8);
			info.response_sent = true;
			return true;
		}

		unsigned int lead;

		for (lead = 0; lead < 256; ++lead) {
			if (init_expired())
				return fail(FJ_SD_INIT_TIMEOUT);
			if (!receive_bit())
				break;
		}
		if (lead == 256) {
			low();
			return fail(FJ_SD_NO_RESPONSE);
		}
		unsigned int bits = (cmd == 2 || cmd == 9) ? 136 : 48;

		for (unsigned int i = 1; i < bits; ++i)
			response[i / 8] |= receive_bit() << (7 - i % 8);
		low(); /* A read's command (CMD17, CMD18) hands CLK over here: no data nibble may be clocked away. */
	}
	info.response_sent = true;
	if (cmd != 17 && cmd != 18 && cmd != 24 && !(cmd == 6 && !app))	/* CMD6's status follows on DAT */
		idle_clocks(8);
	info.status = (u32)response[1] << 24 | (u32)response[2] << 16 |
		      (u32)response[3] << 8 | response[4];
	if (cmd == 9) {
		if (!csd_capacity(response))
			return false;
		info.response_valid = info.status_ok = true;
		return true; /* R2 register bits are not an R1 card-status word. */
	}
	if (cmd == 2 || cmd == 41) {
		if (response[0] != 0x3f || (cmd == 41 && response[5] != 0xff)) {
#ifdef __KERNEL__
			pr_err("frame: CMD%u response 0x%02x .. 0x%02x\n", cmd, response[0], response[5]);
#endif
			return fail(FJ_SD_FRAME);
		}
	} else {
		if (response[0] != cmd) {
#ifdef __KERNEL__
			pr_err("frame: CMD%u response index 0x%02x\n", cmd, response[0]);
#endif
			return fail(FJ_SD_FRAME);
		}
		if (response[5] != ((crc7(response, 5) << 1) | 1))
			return fail(FJ_SD_CRC7);
	}
	info.response_valid = true;
	if (cmd != 2 && cmd != 8 && cmd != 41 &&
	    (info.status & (cmd == 3 ? 0xe000u : 0xfdf90008u)))
		return fail(FJ_SD_STATUS);
	info.status_ok = true;
	if ((cmd == 55 || (cmd == 6 && app)) && !(info.status & 0x20))
		return fail(FJ_SD_APP_CMD);
	if (cmd == 55)
		app_pending = true;
	if (cmd == 7) {
		u64 end = fj_hw_now() + READ_US;

		do {
			low();
			high();
			if (fj_hw_dat0_get()) {
				low();
				return true;
			}
		} while (fj_hw_now() < end && !init_expired());
		low();
		return fail(FJ_SD_BUSY);
	}
	return true;
}

static bool stop_stream(void);

/*
 * A read command that failed on this side, its response lost or misread, may still have set the card sending, and
 * every read after it would be refused by a card left in its data state: the PIO command machine's first board
 * trial misread about one response in 6,000 and showed it. So the card is asked its state (CMD13) and stopped
 * (CMD12) if it is sending; the read's failure stands.
 */
static void read_recover(void)
{
	enum fruitjam_sd_error error = info.error;

	++info.read_recoveries;
	if ((command(13, (u32)info.rca << 16) || info.response_valid) && ((info.status >> 9) & 15) == 5) {
		++info.read_stops;
		(void)stop_stream();
	}
	info.error = error;
}

static bool app_command(u8 cmd, u32 arg)
{
	return command(55, (u32)info.rca << 16) && command(cmd, arg);
}

/* As erratum RP2350-E5 asks, EN is cleared before ABORT, and both BUSY and ABORT must retire. */
static bool abort_dma(void)
{
#ifdef __KERNEL__
	fj_hw_dma_chain_quiet();
#endif
	if (hw.dma < 0)
		return true;
	fj_hw_dma_disable(&hw);
	if (!fj_hw_dma_busy(&hw) && !fj_hw_dma_aborting(&hw))
		return true;
	if (!fj_hw_dma_aborting(&hw))
		fj_hw_dma_abort(&hw);
	u64 end = fj_hw_now() + ABORT_US;

	for (;;) {
		bool late = fj_hw_now() >= end;	/* the clock before the state: a preemption cannot fake a timeout */

		if (!fj_hw_dma_busy(&hw) && !fj_hw_dma_aborting(&hw))
			return true;
		if (late) {
			info.ready = info.cleanup_ok = false;
			info.abort_timed_out = true;
			return fail(FJ_SD_ABORT_TIMEOUT);
		}
	}
}

bool fruitjam_sd_shutdown(void)
{
	bool ok;

	fruitjam_sd_lease_acquire();
	info.ready = false;
	clk_data_rate = false;
	if (hw.sm >= 0)
		fj_hw_stop(&hw);
	ok = abort_dma();
	if (ok) {
		fj_hw_release(&hw);
		fj_hw_rx_default(&hw);	/* the next bring-up's CMD0 returns the card to default speed */
		fj_hw_tx_default(&hw);
		hs.kept = 0;
		hs.tx_fast = false;
		info.cleanup_ok = true;
		init_deadline = 0;
		app_pending = false;
	}
	fruitjam_sd_lease_release();
	return ok;
}

static void ask_speed(void);

bool fruitjam_sd_init(void)
{
	bool ok;
	bool v2 = false;
	u64 start;
	unsigned int tries;

	fruitjam_sd_lease_acquire();
	memset(capture, 0, CAPTURE_WORDS * sizeof(u32));
	if (info.ready) {
		fruitjam_sd_lease_release();
		return true;
	}
	if (hw.sm >= 0 || hw.dma >= 0) {
		fail(FJ_SD_RESOURCE);
		fruitjam_sd_lease_release();
		return false;
	}
	memset(&info, 0, sizeof(info));
	info.cleanup_ok = true;
	info.dma_channel = -1;
	info.expected_words = CAPTURE_WORDS;
	info.crc_bad_lane = -2;
	if (fj_hw_sys_hz() != 324000000u) {
		fail(FJ_SD_CLOCK);
		fruitjam_sd_lease_release();
		return false;
	}
	start = fj_hw_now();
	init_deadline = start + INIT_US;
	/* Acquire before card commands, so a failed reservation cannot disturb it. */
	if (!fj_hw_acquire(&hw)) {
		fail(FJ_SD_RESOURCE);
		fruitjam_sd_lease_release();
		return false;
	}
	fj_hw_wire_init();
	idle_clocks(80);
	ok = command(0, 0);
	if (ok) {
		v2 = command(8, 0x1aa);
		if (!v2 && info.error != FJ_SD_NO_RESPONSE)
			ok = false;
		if (v2 && (info.status & 0xfff) != 0x1aa)
			ok = fail(FJ_SD_VOLTAGE);
		if (ok)
			info.error = FJ_SD_OK; /* Silent CMD8 is the legal v1 path. */
	}
	if (ok) {
		for (tries = 0; tries < 1000; ++tries) {
			if (!app_command(41, 0x00ff8000u | (v2 ? 0x40000000u : 0))) {
				ok = false;
				break;
			}
			if (info.status & 0x80000000u) {
				info.high_capacity = v2 && (info.status & 0x40000000u);
				break;
			}
		}
		if (tries == 1000)
			ok = fail(FJ_SD_INIT_TIMEOUT);
	}
	if (ok)
		ok = command(2, 0) && command(3, 0);
	if (ok) {
		info.rca = info.status >> 16;
		u32 rca = (u32)info.rca << 16;

		ok = info.rca ? command(9, rca) && command(7, rca) : fail(FJ_SD_STATUS);
	}
	if (ok)
		ok = app_command(6, 2) && command(16, 512);
	info.init_us = (u32)(fj_hw_now() - start);
	init_deadline = 0;
	if (!ok) {
		/* Nested: shutdown acquires then releases one depth, leaving ours. */
		fruitjam_sd_shutdown();
		fruitjam_sd_lease_release();
		return false;
	}
	info.ready = true;
	info.error = FJ_SD_OK;
	clk_data_rate = true;
	info.cmd_pio_on = true;		/* the PIO command machine from the first command at data rate */
#ifdef __KERNEL__
	fj_sd_dma_irq_claim();
#endif
	ask_speed();
	fruitjam_sd_lease_release();
	return true;
}

/*
 * Autopush shifts right: the first nibble occupies bits 3:0 of each word. A capture is 130 whole words - the 1,024
 * data nibbles and the 16 CRC nibbles - and a last word the receiver pushes with the end bit alone in bits 31:28.
 */
static unsigned int nibble(const u32 *cap, unsigned int n) { return (cap[n / 8] >> (4 * (n % 8))) & 15; }
static unsigned int end_nibble(const u32 *cap) { return cap[CAPTURE_WORDS - 1] >> 28; }
/*
 * The four lanes' CRC16, bitsliced, for the write path's encode and the read path's decode alike: CRC bit k of lane l
 * at bit 4k+l of a 64-bit state S (hi, lo), a nibble n advancing all four lanes at once -
 *	f = (S >> 60) ^ n;  S = (S << 4) ^ f ^ (f << 20) ^ (f << 48)		(x^16 + x^12 + x^5 + 1)
 * - 1,024 times a sector; a nibble at a time it was most of what a sector cost the CPU.
 *
 * A word at a time: hold S with its sixteen nibbles in reverse order, R nibble j = S nibble 15-j. The feedback
 * nibble is then R's lowest, the state shifts right, and the taps land at nibbles 15, 10 and 3. For the eight
 * nibbles of a capture word v (the first at bits 3:0), f_k is R's nibble k ^ n_k and, from the fifth on, the
 * feedback of four nibbles before - the tap at nibble 3 reaches the bottom four shifts later; the taps at 10 and 15
 * take 11 and 16, past the word. So with d the low word of R ^ v the word of feedback nibbles is d ^ (d << 16), and
 * each f_k ends at nibbles 8 + k, 3 + k and k - 4:
 *	R = (R >> 32) ^ (F << 32) ^ (F << 12) ^ (F >> 16)
 * Eight operations a word for eighty. And the order suits the wire: after a sector's data R's low and high words are
 * the sixteen CRC nibbles as they are sent, bit 15 of every lane first - capture words 128 and 129. The host tests
 * check it against a bit-serial CRC of each lane.
 */
static __always_inline void crc4_word(u32 *lo, u32 *hi, u32 v)
{
	u32 d = *lo ^ v;
	u32 f = d ^ (d << 16);

	*lo = *hi ^ (f << 12) ^ (f >> 16);
	*hi = f ^ (f >> 20);
}
/* A byte's two nibbles swapped, four bytes at a time: capture order (a byte's high half first) to memory's. */
static inline u32 nibswap(u32 v) { return ((v & 0x0f0f0f0fu) << 4) | ((v >> 4) & 0x0f0f0f0fu); }
/* A word's eight nibbles in reverse order: R's halves back to S's. */
static inline u32 nibble_reverse(u32 v) { return __builtin_bswap32(nibswap(v)); }
static u16 crc4_lane_of(u32 hi, u32 lo, unsigned int lane);

/*
 * The read frame decoded a capture word at a time. The capture's 128 data words are packed in place - each word's
 * eight nibbles are its four bytes, each byte's two nibbles swapped (a byte's first nibble is its high half), so word
 * n becomes output word n - while the four lanes' CRC advances a word at a time (crc4_word); then the 512 bytes go
 * to their destination in one copy. The destination is the one fj_hw_out_prepare() gives: in the kernel, a sector
 * in PSRAM is written through the XIP cache's uncached alias with its lines discarded, since stores into a fresh
 * page through the cache each fill a line first. A store through the alias joins the open burst only if it comes
 * soon after the last, so one copy of back-to-back stores, not a store an iteration of the packing loop. The CRC is
 * right when the state is the next two capture words (128 and 129, untouched); the sixteen received CRC nibbles are
 * gathered per lane for the record, and on a mismatch the state goes back to crc4_lane_of()'s order to name the lane.
 */
static int decode(u32 *cap, u8 out[512])
{
	u8 *dst;
	u32 lo = 0, hi = 0;
	unsigned int n, lane;

	memset(info.crc, 0, sizeof(info.crc));
	for (n = 0; n < 128; ++n) {
		u32 v = cap[n];

		crc4_word(&lo, &hi, v);
		cap[n] = nibswap(v);                      /* little-endian: the first byte is bits 7:0 */
	}
	dst = fj_hw_out_prepare(out);
	memcpy(dst, cap, 512);
	fj_hw_out_done();
	for (n = 1024; n < 1040; ++n) {
		unsigned int value = nibble(cap, n);

		for (lane = 0; lane < 4; ++lane)
			info.crc[lane] = (u16)(info.crc[lane] << 1) | ((value >> lane) & 1u);
	}
	if (lo == cap[128] && hi == cap[129])
		return -1;
	for (lane = 0; lane < 4; ++lane)
		if (crc4_lane_of(nibble_reverse(lo), nibble_reverse(hi), lane) != info.crc[lane])
			return (int)lane;
	return 0;                                   /* two words differ, so a lane does: not reached */
}

#ifdef __KERNEL__
/*
 * The captures are memory the DMA writes and the CPU then reads. dmac_inv_range is not exported, so the
 * invalidate is dma_unmap_area(DMA_FROM_DEVICE).
 */
static void fj_sd_dma_sync_for_device(u32 *cap, unsigned int words)
{
	dmac_flush_range(cap, (void *)(cap + words));
}

static void fj_sd_dma_sync_for_cpu(u32 *cap, unsigned int words)
{
#ifdef MULTI_CACHE
	cpu_cache.dma_unmap_area(cap, words * sizeof(u32), DMA_FROM_DEVICE);
#else
	dmac_flush_range(cap, (void *)(cap + words));
#endif
}
#else
static void fj_sd_dma_sync_for_device(u32 *cap, unsigned int words) { (void)cap; (void)words; }
static void fj_sd_dma_sync_for_cpu(u32 *cap, unsigned int words) { (void)cap; (void)words; }
#endif

/*
 * CMD6's 64-byte status, checked a bit at a time: it is read once a bring-up. Lane l carries bit l of every nibble:
 * 128 data bits, then its CRC16 (CCITT, 0x1021) most significant bit first. The lane whose CRC fails, or -1.
 */
static int status_bad_lane(const u32 *cap)
{
	unsigned int lane, n;

	for (lane = 0; lane < 4; ++lane) {
		u16 crc = 0, sent = 0;

		for (n = 0; n < 128; ++n) {
			unsigned int fb = ((crc >> 15) ^ (nibble(cap, n) >> lane)) & 1;

			crc = (u16)(crc << 1) ^ (fb ? 0x1021 : 0);
		}
		for (n = 128; n < 144; ++n)
			sent = (u16)(sent << 1 | ((nibble(cap, n) >> lane) & 1));
		if (crc != sent)
			return (int)lane;
	}
	return -1;
}

/* Byte k of the status, its high nibble first on the wire. */
static u8 status_byte(const u32 *cap, unsigned int k) { return (u8)(nibble(cap, 2 * k) << 4 | nibble(cap, 2 * k + 1)); }

/* Whether the last switch_status reached the card: its command answered, so the card may have switched. */
static bool switch_sent;

/*
 * CMD6 and its 64-byte status (the mode 0 query, and a trial's switch): the status rides the data lines like a block,
 * so the receiver takes it with X = 144 into the capture's first 19 words. FJ_SD_OK, or what failed.
 */
static enum fruitjam_sd_error switch_status(u32 arg)
{
	enum fruitjam_sd_error error = FJ_SD_OK;
	u64 end;

	switch_sent = command(6, arg);
	if (!switch_sent)
		return info.error;
	fj_hw_prepare_status(&hw);
	if (!abort_dma())
		return info.error;
	fj_sd_dma_sync_for_device(capture, FRUITJAM_SD_RX_STATUS_WORDS);
	fj_hw_dma_start(&hw, capture, FRUITJAM_SD_RX_STATUS_WORDS);
	fj_hw_start(&hw);
	end = fj_hw_now() + READ_US;
	while (fj_hw_dma_busy(&hw)) {
		if (fj_hw_now() >= end) {
			error = FJ_SD_DMA_TIMEOUT;
			break;
		}
	}
	fj_hw_stop(&hw);
	fj_sd_dma_sync_for_cpu(capture, FRUITJAM_SD_RX_STATUS_WORDS);
	if (!error && fj_hw_dma_moved(&hw, capture) != FRUITJAM_SD_RX_STATUS_WORDS)
		error = FJ_SD_DMA_PARTIAL;
	if (!abort_dma() && !error)
		error = FJ_SD_DMA_ERROR;
	if (!error && status_bad_lane(capture) >= 0)
		error = FJ_SD_CRC16;
	if (!error && capture[FRUITJAM_SD_RX_STATUS_WORDS - 1] >> 28 != 15)	/* the end bit, pushed alone in 31:28 */
		error = FJ_SD_FRAME;
	return error;
}

/*
 * Asked once the card is in transfer state, before anything reads it. A card that does not list class 10 is not
 * asked; one that answers wrongly is recorded and left as it was: only fruitjam_sd_hs_train() switches.
 */
static void ask_speed(void)
{
	unsigned int ccc = (unsigned int)info.csd[4] << 4 | info.csd[5] >> 4;
	enum fruitjam_sd_error before = info.error;

	info.speed_asked = info.speed_hs = false;
	info.speed_group1 = 0;
	info.speed_max_ma = 0;
	info.speed_error = FJ_SD_OK;
	if (!(ccc & (1u << 10)))
		return;
	info.speed_asked = true;
	info.speed_error = switch_status(FJ_SD_CMD6_ASK_HS);
	if (info.speed_error == FJ_SD_OK) {
		info.speed_max_ma = (u16)(status_byte(capture, 0) << 8 | status_byte(capture, 1));
		info.speed_hs = (status_byte(capture, 13) >> 1) & 1;
		info.speed_group1 = status_byte(capture, 16) & 15;
	}
	info.error = before;
}

size_t fruitjam_sd_read(u64 lba, u8 out[512])
{
	fruitjam_sd_lease_acquire();
	u64 start = fj_hw_now();

	info.last_lba = lba;
	info.moved_words = info.remaining_words = 0;
	info.timed_out = info.dma_error = info.abort_timed_out = false;
	info.response_sent = info.response_valid = info.status_ok = false;
	info.crc_bad_lane = -2;
	memset(info.crc, 0, sizeof(info.crc));
	info.error = FJ_SD_OK;
	bool ok = info.ready && out;

	if (!ok)
		fail(FJ_SD_ARGUMENT);
	if (ok && (lba >= info.sectors || lba > ((u64)0xffffffffu) ||
		   (!info.high_capacity && lba > (0xffffffffu / 512u))))
		ok = fail(FJ_SD_RANGE);
	if (ok) {
		ok = command(17, (u32)(info.high_capacity ? lba : lba * 512));
		if (!ok)
			read_recover();
	}
	if (ok) {
		fj_hw_prepare(&hw); /* Disabled SM, empty FIFO, restart at wait-idle. */
		ok = abort_dma();
		if (ok) {
			fj_sd_dma_sync_for_device(capture, CAPTURE_WORDS);
			fj_hw_dma_start(&hw, capture, CAPTURE_WORDS);
			fj_hw_start(&hw);
			u64 end = fj_hw_now() + READ_US;

			while (fj_hw_dma_busy(&hw)) {
				if (fj_hw_now() >= end) {
					info.timed_out = true;
					++info.timeouts;
					fail(FJ_SD_DMA_TIMEOUT);
					break;
				}
			}
			fj_hw_stop(&hw);
			fj_sd_dma_sync_for_cpu(capture, CAPTURE_WORDS);
			info.moved_words = fj_hw_dma_moved(&hw, capture);
			info.remaining_words = fj_hw_dma_remaining(&hw);
			info.dma_error = fj_hw_dma_error(&hw);
			ok = abort_dma();
			if (ok && info.timed_out)
				ok = false;
			if (ok && info.dma_error)
				ok = fail(FJ_SD_DMA_ERROR);
			if (ok && (info.moved_words != CAPTURE_WORDS || info.remaining_words))
				ok = fail(FJ_SD_DMA_PARTIAL);
			if (ok) {
				info.crc_bad_lane = decode(capture, out);
				if (info.crc_bad_lane >= 0) {
#ifdef __KERNEL__
					sd_err("CRC16 lane=%d crc=%04x capt0=%08x out0=%02x%02x%02x%02x\n",
					       info.crc_bad_lane, info.crc[info.crc_bad_lane],
					       capture[0], out[0], out[1], out[2], out[3]);
#endif
					ok = fail(FJ_SD_CRC16);
				} else if (end_nibble(capture) != 15) {
#ifdef __KERNEL__
					sd_err("frame: data end=%u n1039=%u moved=%u rem=%u capt128=%08x capt129=%08x capt130=%08x out508=%02x%02x%02x%02x\n",
					       end_nibble(capture), nibble(capture, 1039),
					       info.moved_words, info.remaining_words,
					       capture[128], capture[129], capture[130],
					       out[508], out[509], out[510], out[511]);
#endif
					ok = fail(FJ_SD_FRAME);
				}
			}
		}
	}
	if (ok)
		++info.good_reads;
	else
		++info.bad_reads;
	info.read_us = (u32)(fj_hw_now() - start);
	fruitjam_sd_lease_release();
	return ok ? 512 : 0;
}

/*
 * CMD18: n sectors from lba as one stream, sector i decoded into outs[i]. The card sends block after block until
 * CMD12. The receiver waits for each block's start bit and pushes the block as 131 words; the DMA takes a block into
 * one capture while the CPU decodes the one before from the other, and when the DMA has nowhere to put a word the
 * receiver stalls with the clock held, so the card waits for the host, never the host for a card that will not
 * wait. One command and one access latency for the run where CMD17 paid both a sector. A run through the card's last
 * sector goes a sector at a time: CMD12 can find the card already reading the block past its end, which it reports
 * as OUT_OF_RANGE.
 */
static bool stop_stream(void)
{
	u64 busy_end;
	bool ok = command(12, 0), released = false;
#ifdef __KERNEL__
	unsigned int spins = 0;
#endif

	/* An R1b response: the card may hold DAT0 low while it stops; on a read that is short. */
	busy_end = fj_hw_now() + READ_US;
	do {
		low();
		high();
		if (fj_hw_dat0_get()) {
			released = true;
			break;
		}
#ifdef __KERNEL__
		if ((++spins & 0x3fu) == 0)
			usleep_range(20, 50);
#endif
	} while (fj_hw_now() < busy_end);
	low();
	if (ok && !released)
		ok = fail(FJ_SD_BUSY);
	return ok;
}

/* Arm one stream capture. The chain channel copies the control block onto DMA 0; the CPU does not. */
static void sd_chain_arm(u32 *dest)
{
#ifdef __KERNEL__
	if (fj_sd_dma_irq_ok) {
		reinit_completion(&fj_sd_block_done);
		fj_hw_dma_stream_ack();
	}
#endif
	fj_hw_dma_chain_fire(&hw, dest, CAPTURE_WORDS);
	info.chain_arms++;
}

static bool sd_block_wait(u64 deadline)
{
#ifdef __KERNEL__
	u64 now;
	unsigned int us;

	if (!fj_sd_dma_irq_ok) {
		while (fj_hw_dma_busy(&hw)) {
			if (fj_hw_now() >= deadline)
				return false;
		}
		return true;
	}
	now = fj_hw_now();
	if (now >= deadline)
		return !fj_hw_dma_busy(&hw);
	us = (unsigned int)(deadline - now);
	if (!wait_for_completion_timeout(&fj_sd_block_done, usecs_to_jiffies(us ? us : 1)))
		return !fj_hw_dma_busy(&hw);
	return true;
#else
	return fj_hw_dma_wait(&hw, deadline);
#endif
}

size_t fruitjam_sd_read_v(u64 lba, u8 *const outs[], unsigned int n)
{
	u32 *buf[CAPTURE_BUFFERS] = { capture, capture + CAPTURE_WORDS };
	u64 start_t, end_lba;
	unsigned int i;
	bool ok, streaming;

	if (!n)
		return 0;
	if (n == 1 || !outs)
		return fruitjam_sd_read(lba, outs ? outs[0] : NULL);

	fruitjam_sd_lease_acquire();
	start_t = fj_hw_now();
	info.last_lba = lba;
	info.moved_words = info.remaining_words = 0;
	info.timed_out = info.dma_error = info.abort_timed_out = false;
	info.response_sent = info.response_valid = info.status_ok = false;
	info.crc_bad_lane = -2;
	memset(info.crc, 0, sizeof(info.crc));
	info.error = FJ_SD_OK;

	ok = info.ready;
	if (!ok)
		fail(FJ_SD_ARGUMENT);
	for (i = 0; ok && i < n; ++i)
		if (!outs[i])
			ok = fail(FJ_SD_ARGUMENT);
	end_lba = lba + (u64)n - 1u;
	if (ok && (end_lba >= info.sectors || end_lba < lba ||
		   lba > ((u64)0xffffffffu) ||
		   (!info.high_capacity && end_lba > (0xffffffffu / 512u))))
		ok = fail(FJ_SD_RANGE);
	if (ok && n > FRUITJAM_SD_STREAM_MAX)
		ok = fail(FJ_SD_ARGUMENT);
	if (ok && end_lba + 1u == info.sectors) {
		for (i = 0; ok && i < n; ++i)
			ok = fruitjam_sd_read(lba + i, outs[i]) == 512;
		fruitjam_sd_lease_release();
		return ok ? (size_t)n * 512u : 0;
	}

	if (ok) {
		ok = command(18, (u32)(info.high_capacity ? lba : lba * 512));
		if (!ok && !info.response_sent)
			read_recover();		/* a response read at all leaves streaming set: CMD12 below */
	}
	streaming = info.response_sent && info.last_command == 18;
	if (ok) {
#ifdef __KERNEL__
		if (!fj_sd_dma_irq_ok)
			fj_sd_dma_irq_claim();
#endif
		fj_hw_prepare(&hw);	/* disabled SM, empty FIFO, X the block's nibbles, restart at wait-idle */
		ok = abort_dma();
	}
	if (ok) {
		fj_sd_dma_sync_for_device(buf[0], CAPTURE_BUFFERS * CAPTURE_WORDS);
		sd_chain_arm(buf[0]);
		fj_hw_start(&hw);
		for (i = 0; i < n; ++i) {
			u32 *cap = buf[i & 1u];

			if (!sd_block_wait(fj_hw_now() + READ_US)) {
				info.timed_out = true;
				++info.timeouts;
				ok = fail(FJ_SD_DMA_TIMEOUT);
			}
			if (!ok)
				break;
			info.moved_words = fj_hw_dma_moved(&hw, cap);
			info.remaining_words = fj_hw_dma_remaining(&hw);
			info.dma_error = fj_hw_dma_error(&hw);
			if (info.dma_error)
				ok = fail(FJ_SD_DMA_ERROR);
			else if (info.moved_words != CAPTURE_WORDS || info.remaining_words)
				ok = fail(FJ_SD_DMA_PARTIAL);
			if (!ok)
				break;
			/*
			 * The next block's words go to the other capture while this one is decoded. The chain
			 * channel copies that descriptor onto DMA 0; this loop does not write DMA 0's registers.
			 */
			if (i + 1u < n) {
				fj_sd_dma_sync_for_device(buf[(i + 1u) & 1u], CAPTURE_WORDS);
				sd_chain_arm(buf[(i + 1u) & 1u]);
			}
			fj_sd_dma_sync_for_cpu(cap, CAPTURE_WORDS);
			info.crc_bad_lane = decode(cap, outs[i]);
			if (info.crc_bad_lane >= 0) {
#ifdef __KERNEL__
				sd_err("CRC16 stream sector=%u of %u lane=%d crc=%04x\n",
				       i, n, info.crc_bad_lane, info.crc[info.crc_bad_lane]);
#endif
				ok = fail(FJ_SD_CRC16);
			} else if (end_nibble(cap) != 15) {
#ifdef __KERNEL__
				sd_err("frame: stream end sector=%u of %u last=%08x\n",
				       i, n, cap[CAPTURE_WORDS - 1]);
#endif
				ok = fail(FJ_SD_FRAME);
			}
			if (!ok)
				break;
#ifdef __KERNEL__
			/*
			 * A preemption point between blocks, as between a CMD25 write's: the receiver holds the clock
			 * once the next block has filled the FIFO, and the card waits for it.
			 */
			if (i + 1u < n)
				cond_resched();
#endif
		}
		fj_hw_stop(&hw);
		if (!abort_dma())
			ok = false;
	}
	/* An abort that timed out has taken the engine out of service (info.ready): no more wire. */
	if (streaming && info.ready && !stop_stream())
		ok = false;
	if (ok) {
		info.good_reads += n;
		++info.multi_reads;
	} else {
		++info.bad_reads;
	}
	info.read_us = (u32)(fj_hw_now() - start_t);
	fruitjam_sd_lease_release();
	return ok ? (size_t)n * 512u : 0;
}

static u16 crc4_lane_of(u32 hi, u32 lo, unsigned int lane)
{
	u16 c = 0;
	unsigned int k;

	for (k = 0; k < 8; k++)
		c |= (u16)(((lo >> (4 * k + lane)) & 1u) << k);
	for (k = 0; k < 8; k++)
		c |= (u16)(((hi >> (4 * k + lane)) & 1u) << (8 + k));
	return c;
}

/*
 * A write frame as the words the transmitter shifts, low nibble first: the start nibble, the 1,024 data nibbles (a
 * byte's high half first), the sixteen CRC nibbles (bit 15 of every lane first; DAT lane i carries lane i) and the
 * end nibble - 1,042 in 131 words. Built a word at a time from the bytes: the data words are the capture's order
 * (nibswap), their CRC is crc4_word, and the start nibble puts each one four bits up, its top nibble carried into
 * the next.
 */
static void encode_frame(const u8 in[512], u32 frame[CAPTURE_WORDS], u16 crc_out[4])
{
	u32 lo = 0, hi = 0, carry = 0;		/* carry: the start nibble, then each word's top nibble */
	unsigned int n, lane;

	for (n = 0; n < 128; ++n) {
		u32 u, v;

		memcpy(&u, in + 4 * n, sizeof(u));	/* four bytes, the first at bits 7:0 */
		v = nibswap(u);
		frame[n] = (v << 4) | carry;
		carry = v >> 28;
		crc4_word(&lo, &hi, v);
	}
	frame[128] = (lo << 4) | carry;
	frame[129] = (hi << 4) | (lo >> 28);
	frame[130] = (hi >> 28) | (0xfu << 4);	/* the last CRC nibble and the end nibble */
	for (lane = 0; lane < 4; ++lane)
		crc_out[lane] = crc4_lane_of(nibble_reverse(lo), nibble_reverse(hi), lane);
}

/* Frame nibble i, for the bit-banged path. */
static unsigned int frame_nibble(const u32 *frame, unsigned int i) { return (frame[i / 8] >> (4 * (i % 8))) & 15u; }

/* Abort a card left waiting for a data block after a failed CMD24. */
static void write_abort(void)
{
	u64 end = fj_hw_now() + READ_US;

	fj_hw_dat_output(false);
	do {
		low();
		high();
		if (fj_hw_dat0_get()) {
			low();
			return;
		}
	} while (fj_hw_now() < end);
	low();
	(void)command(12, 0);
}

/*
 * A frame to the card: the PIO transmitter overlaid on state machine 1, fed by the DMA; one silent retry, counted
 * with its diag so a residual failure stays visible; then the bit-banged SIO path. The frame is in one of the
 * lease's captures.
 */
static void shift_frame(const u32 *frame)
{
	unsigned int i;
#ifdef __KERNEL__
	bool used_pio = false;

	if (hw.sm >= 0) {
#ifdef CONFIG_ARM
		__cpuc_flush_dcache_area((void *)frame, CAPTURE_WORDS * sizeof(u32));
#endif
		used_pio = fj_hw_tx_shift_frame(&hw, frame, 131, 1042);
		if (!used_pio) {
			++info.pio_tx_retries;
			info.pio_tx_retry_diag = fj_sd_pio_tx_diag;
			used_pio = fj_hw_tx_shift_frame(&hw, frame, 131, 1042);
		}
		if (used_pio) {
			++info.pio_tx_ok;
		} else {
			++info.pio_tx_fallback;
			info.pio_tx_diag = fj_sd_pio_tx_diag;
			pr_warn("PIO TX miss diag=0x%x; SIO fallback\n", fj_sd_pio_tx_diag);
		}
	}
	if (used_pio)
		return;
#endif
	fj_hw_dat_put(0xf);
	fj_hw_dat_output(true);
	for (i = 0; i < 1042; ++i) {
		low();
		fj_hw_dat_put((u8)frame_nibble(frame, i));
		high();
	}
	low();
	fj_hw_dat_output(false);
}

/* The card's answer to a frame: its start bit within 64 clocks, the CRC status token 010, the other lanes idle. */
static bool read_token(void)
{
	unsigned int i, lead, token = 0;
	bool others_idle = true;
	u8 samp[5];

	for (lead = 0; lead < 64; ++lead) {
		low();
		high();
		if (!fj_hw_dat0_get())
			break;
	}
	if (lead == 64)
		return fail(FJ_SD_NO_RESPONSE);
	for (i = 0; i < 5; ++i) {
		if (i) {
			low();
			high();
		}
		samp[i] = fj_hw_dat_get();
		if (i == 0)
			continue;
		if (i < 4)
			token = (token << 1) | (samp[i] & 1u);
		if ((samp[i] & 0xeu) != 0xeu)
			others_idle = false;
	}
	low();
	if (token != 2u) {
#ifdef __KERNEL__
		pr_err("write CRC status token=%u others=%d\n", token, others_idle);
#endif
		return fail(token == 5u ? FJ_SD_CRC16 : FJ_SD_FRAME);
	}
	return others_idle || fail(FJ_SD_FRAME);
}

/*
 * The card programs: DAT0 held low until it is done. The clock runs a poll at a time, and sleeps every 64 polls, so
 * the CPU is not held while the card programs. Whether it let go within the bound.
 */
static bool wait_release(void)
{
	u64 end = fj_hw_now() + (READ_US * 50u);
	bool released = false;
#ifdef __KERNEL__
	unsigned int spins = 0;
#endif

	do {
		low();
		high();
		if (fj_hw_dat0_get()) {
			released = true;
			break;
		}
#ifdef __KERNEL__
		if ((++spins & 0x3fu) == 0)
			usleep_range(20, 50);
#endif
	} while (fj_hw_now() < end);
	low();
	return released;
}

/* ---- high speed, trained on the board ---- */

static const u8 hs_periods[FRUITJAM_SD_HS_RUNGS] = { 13, 10, 8, 7 };	/* SYS cycles a bit: 24.9 to 46.3 MHz */

/*
 * A sector's checksum against its default-speed read: FNV-1a, the multiply making it order-sensitive. A rotate-and-xor
 * sum is linear - every word's rotation repeats after 32 words - so a sector of four 128-byte runs that cancel sums
 * to zero, and would hide a stale reference.
 */
static u32 sector_sum(const u8 *b)
{
	u32 sum = 2166136261u;
	unsigned int i;

	for (i = 0; i < 512; ++i)
		sum = (sum ^ b[i]) * 16777619u;
	return sum;
}

/*
 * Every data line toggles across at least a quarter of the sector's 1,024 nibbles: a line that never changes cannot
 * fail in the card's changing window, and a sweep over it would measure the eye too wide.
 */
static bool sector_rich(const u8 *b)
{
	unsigned int toggles[4] = { 0, 0, 0, 0 }, n, lane, prev = b[0] >> 4;

	for (n = 1; n < 1024; ++n) {
		unsigned int v = n & 1 ? b[n / 2] & 15 : b[n / 2] >> 4;

		for (lane = 0; lane < 4; ++lane)
			toggles[lane] += ((v ^ prev) >> lane) & 1;
		prev = v;
	}
	for (lane = 0; lane < 4; ++lane)
		if (toggles[lane] < 256)
			return false;
	return true;
}

#define FJ_SD_HS_SCAN_FIRST 2048u	/* past the partition table's neighbourhood */
#define FJ_SD_HS_SCAN_STRIDE 2048u	/* 1 MiB */
#define FJ_SD_HS_SCAN_TRIES 1024u	/* the card's first GiB */

static void hs_outs(u8 *scratch, u8 **outs)
{
	unsigned int k;

	for (k = 0; k < FRUITJAM_SD_HS_SECTORS; ++k)
		outs[k] = scratch + 512u * k;
}

/* Eight consecutive rich sectors at default speed, their sums kept: the trial's test data. */
static bool hs_find_sectors(u8 *scratch, u32 *sum)
{
	u8 *outs[FRUITJAM_SD_HS_SECTORS];
	unsigned int t, k;

	hs_outs(scratch, outs);
	for (t = 0; t < FJ_SD_HS_SCAN_TRIES; ++t) {
		u64 base = FJ_SD_HS_SCAN_FIRST + (u64)t * FJ_SD_HS_SCAN_STRIDE;

		if (base + FRUITJAM_SD_HS_SECTORS > info.sectors)
			break;
		if (fruitjam_sd_read(base, scratch) != 512 || !sector_rich(scratch))
			continue;
		if (fruitjam_sd_read_v(base, outs, FRUITJAM_SD_HS_SECTORS) != FRUITJAM_SD_HS_SECTORS * 512u)
			continue;
		for (k = 0; k < FRUITJAM_SD_HS_SECTORS && sector_rich(outs[k]); ++k)
			sum[k] = sector_sum(outs[k]);
		if (k == FRUITJAM_SD_HS_SECTORS) {
			hs.base = base;
			return true;
		}
	}
	return false;
}

/* The sectors read exact through the receiver now loaded: one CMD17 each, every block's CRC16 checked. */
static bool hs_exact(u8 *scratch, const u32 *sum)
{
	unsigned int k;

	for (k = 0; k < FRUITJAM_SD_HS_SECTORS; ++k)
		if (fruitjam_sd_read(hs.base + k, scratch) != 512 || sector_sum(scratch) != sum[k])
			return false;
	return true;
}

/*
 * The same as one CMD18 stream: the receiver stalls when the decode falls behind, so the push after the sample is
 * exercised under back-pressure.
 */
static bool hs_stream_exact(u8 *scratch, const u32 *sum)
{
	u8 *outs[FRUITJAM_SD_HS_SECTORS];
	unsigned int k;

	hs_outs(scratch, outs);
	if (fruitjam_sd_read_v(hs.base, outs, FRUITJAM_SD_HS_SECTORS) != FRUITJAM_SD_HS_SECTORS * 512u)
		return false;
	for (k = 0; k < FRUITJAM_SD_HS_SECTORS; ++k)
		if (sector_sum(outs[k]) != sum[k])
			return false;
	return true;
}

/* The receiver at rung r's kept point. */
static void hs_receiver(unsigned int r)
{
	(void)fj_hw_rx_timing(&hw, hs_periods[r], hs_periods[r] / 2, hs.best[r]);
	fj_hw_rx_apply(&hw);
}

/*
 * The transmitter at the kept rung, kept only if a sector written there reads back exact. `lba` is one no
 * filesystem owns (the bring-up's: the sector below the first partition); its contents are not kept.
 */
static void hs_tx(u8 *scratch, u64 lba)
{
	u8 *want = scratch, *got = scratch + 512;
	unsigned int i;

	hs.tx_fast = false;
	hs.tx_error = FJ_SD_OK;
	if (!lba || !fj_hw_tx_timing(&hw, (hs.kept + 1) / 2, hs.kept / 2))
		return;
	for (i = 0; i < 512; ++i)
		want[i] = (u8)((i * 37u + 0x5au) ^ (i >> 3));	/* every line toggling */
	memset(got, 0, 512);
	hs.tx_fast = fruitjam_sd_write(lba, want) == 512 && fruitjam_sd_read(lba, got) == 512 && !memcmp(want, got, 512);
	if (!hs.tx_fast) {
		hs.tx_error = info.error;
		fj_hw_tx_default(&hw);
	}
}

/*
 * High speed, trained on the board. CMD6 in mode 1 switches group 1 to function 1, and the card then drives its data
 * within 14 ns of the rising edge, so the receiver moves to divider 1, and each rung of the ladder - 13, 10, 8 and 7
 * cycles a bit - sweeps the sample point over the sectors, each read by CMD17 against its default-speed sum. The
 * middle of a rung's longest run of points that read every sector exact is kept and read again as a CMD18 stream;
 * the ladder stops at a rung whose run is shorter than three. The card answers the switch in the old timing and the
 * switch back in the new, so the switch back is read through the lowest kept rung; then the shipped receiver reads
 * the sectors again. With keep the card stays instead at the highest rung whose kept point read the stream exact,
 * once the sectors read exact there again: the default moves only on that evidence. The engine's lease is held
 * throughout, so every other reader waits.
 */
bool fruitjam_sd_hs_train(u8 *scratch, bool keep, u64 write_lba)
{
	u32 *sum = hs.sum;
	enum fruitjam_sd_error before;
	unsigned int r, s, back = 0, top = 0;
	u64 start;

	fruitjam_sd_lease_acquire();
	start = fj_hw_now();
	before = info.error;
	if (hs.kept) {
		/* already fast: a trial starts from default speed */
		fruitjam_sd_lease_release();
		return true;
	}
	memset(&hs, 0, sizeof(hs));
	switch_sent = false;
	if (!info.ready || !info.speed_hs || !scratch)
		hs.error = FJ_SD_ARGUMENT;
	else if (!hs_find_sectors(scratch, sum))
		hs.error = FJ_SD_RANGE;
	if (hs.error)
		goto out;
	training = true;
	hs.error = switch_status(FJ_SD_CMD6_SET_HS);
	if (!hs.error && (status_byte(capture, 16) & 15) != 1)
		hs.error = FJ_SD_STATUS;
	hs.switched = !hs.error;
	if (!switch_sent)
		goto out;
	for (r = 0; hs.switched && r < FRUITJAM_SD_HS_RUNGS; ++r) {
		unsigned int period = hs_periods[r], run = 0, length = 0, best = 0;

		hs.period[r] = (u8)period;
		hs.rungs = r + 1;
		for (s = 1; s + 2 <= period; ++s) {
			bool held = fj_hw_rx_timing(&hw, period, period / 2, s);

			if (held) {
				fj_hw_rx_apply(&hw);
				held = hs_exact(scratch, sum);
			}
			if (held)
				hs.pass[r] |= (u16)(1u << s);
			run = held ? run + 1 : 0;
			if (run > length) {
				length = run;
				best = s - run / 2;
			}
		}
		hs.run[r] = (u8)length;
		if (length < 3)
			break;
		hs.best[r] = (u8)best;
		if (!back)
			back = r + 1;
		hs_receiver(r);
		hs.stream[r] = hs_stream_exact(scratch, sum);
		if (hs.stream[r])
			top = r + 1;
	}
	if (keep && top) {
		hs_receiver(top - 1);
		if (hs_exact(scratch, sum)) {
			hs.kept = hs_periods[top - 1];
			hs_tx(scratch, write_lba);
			goto out;
		}
	}
	/* The switch back, its status in the new timing: read through the lowest kept rung, or a guess at it. */
	if (back) {
		hs_receiver(back - 1);
	} else {
		(void)fj_hw_rx_timing(&hw, 13, 6, 6);
		fj_hw_rx_apply(&hw);
	}
	hs.back_error = switch_status(FJ_SD_CMD6_SET_DEFAULT);
	fj_hw_rx_default(&hw);
	fj_hw_rx_apply(&hw);
	hs.restored = hs_exact(scratch, sum);
	if (!hs.restored) {
		/* once more, blind: the switch back is the command's, whatever its status read */
		(void)switch_status(FJ_SD_CMD6_SET_DEFAULT);
		fj_hw_rx_default(&hw);
		fj_hw_rx_apply(&hw);
		hs.restored = hs_exact(scratch, sum);
	}
	if (!hs.restored && back) {
		/* still fast: keep the card readable through the trained receiver */
		hs_receiver(back - 1);
		hs.left_fast = hs_exact(scratch, sum);
		if (!hs.left_fast) {
			fj_hw_rx_default(&hw);
			fj_hw_rx_apply(&hw);
		}
	}
out:
	training = false;
#ifdef __KERNEL__
	if (switch_sent && !hs.restored && !hs.kept)
		pr_err("high-speed trial: the card did not read back at default speed (left_fast=%d)\n", hs.left_fast);
#endif
	hs.us = (u32)(fj_hw_now() - start);
	info.error = before;
	fruitjam_sd_lease_release();
	return !switch_sent || hs.restored || hs.kept;
}

void fruitjam_sd_hs_get(struct fruitjam_sd_hs *out)
{
	*out = hs;
}

size_t fruitjam_sd_write(u64 lba, const u8 in[512])
{
	fruitjam_sd_lease_acquire();
	u64 start = fj_hw_now();
	u16 crc[4];
	unsigned int i;
	bool ok;

	info.last_lba = lba;
	info.moved_words = info.remaining_words = 0;
	info.timed_out = info.dma_error = info.abort_timed_out = false;
	info.response_sent = info.response_valid = info.status_ok = false;
	info.crc_bad_lane = -2;
	memset(info.crc, 0, sizeof(info.crc));
	info.error = FJ_SD_OK;

	ok = info.ready && in;
	if (!ok)
		fail(FJ_SD_ARGUMENT);
	if (ok && (lba >= info.sectors || lba > ((u64)0xffffffffu) ||
		   (!info.high_capacity && lba > (0xffffffffu / 512u))))
		ok = fail(FJ_SD_RANGE);

	if (ok) {
		encode_frame(in, capture, crc);		/* capture[] is the lease's: the frame waits there */
		for (i = 0; i < 4; ++i)
			info.crc[i] = crc[i];
	}

	if (ok)
		ok = command(24, (u32)(info.high_capacity ? lba : lba * 512));

	if (ok) {
		if (((info.status >> 9) & 0xfu) != 4u) {
			write_abort();
			ok = fail(FJ_SD_STATUS);
		}
	}

	if (ok) {
		bool released;

		idle_clocks(2);
		shift_frame(capture);
		ok = read_token();
		released = wait_release();
		if (ok && !released)
			ok = fail(FJ_SD_BUSY);
		if (ok) {
			ok = command(13, (u32)info.rca << 16);
			if (ok && (info.status & 0xfdf90008u))
				ok = fail(FJ_SD_STATUS);
		}
	} else if (info.response_sent && info.last_command == 24) {
		write_abort();
	}

	if (ok)
		++info.good_writes;
	else
		++info.bad_writes;
	info.write_us = (u32)(fj_hw_now() - start);
	fruitjam_sd_lease_release();
	return ok ? 512 : 0;
}

/*
 * CMD25, as a CMD18 stream is read: block i+1 is encoded into the other capture while the card programs block i, so
 * the encode comes out of the card's busy time, not after it. Block 0 is encoded before the command, as a single
 * write's is.
 */
size_t fruitjam_sd_write_n(u64 lba, const u8 *in, unsigned int n)
{
	u32 *buf[CAPTURE_BUFFERS] = { capture, capture + CAPTURE_WORDS };
	u64 start_t;
	unsigned int i;
	bool ok;
	u64 end_lba;
	u16 crc[4];

	if (!n)
		return 0;
	if (n == 1)
		return fruitjam_sd_write(lba, in);

	fruitjam_sd_lease_acquire();
	start_t = fj_hw_now();

	info.last_lba = lba;
	info.moved_words = info.remaining_words = 0;
	info.timed_out = info.dma_error = info.abort_timed_out = false;
	info.response_sent = info.response_valid = info.status_ok = false;
	info.crc_bad_lane = -2;
	memset(info.crc, 0, sizeof(info.crc));
	info.error = FJ_SD_OK;

	ok = info.ready && in;
	if (!ok)
		fail(FJ_SD_ARGUMENT);
	end_lba = lba + (u64)n - 1u;
	if (ok && (end_lba >= info.sectors || end_lba < lba ||
		   lba > ((u64)0xffffffffu) ||
		   (!info.high_capacity && end_lba > (0xffffffffu / 512u))))
		ok = fail(FJ_SD_RANGE);
	if (ok && n > 16u)
		ok = fail(FJ_SD_ARGUMENT);

	if (ok) {
		encode_frame(in, buf[0], crc);
		memcpy(info.crc, crc, sizeof(info.crc));
		ok = command(25, (u32)(info.high_capacity ? lba : lba * 512));
	}

	if (ok) {
		if (((info.status >> 9) & 0xfu) != 4u) {
			write_abort();
			ok = fail(FJ_SD_STATUS);
		}
	}

	for (i = 0; ok && i < n; ++i) {
		idle_clocks(2);
		shift_frame(buf[i & 1u]);
		ok = read_token();
		if (!ok)
			break;
		if (i + 1 < n) {			/* the next block, while the card programs this one */
			encode_frame(in + (size_t)(i + 1) * 512u, buf[(i + 1) & 1u], crc);
			memcpy(info.crc, crc, sizeof(info.crc));
		}
		ok = wait_release() || fail(FJ_SD_BUSY);
		if (!ok)
			break;
		++info.good_writes;
#ifdef __KERNEL__
		/*
		 * A preemption point between the blocks of a multi-block write: the card waits for the next block's
		 * start bit for as long as the host takes, and the busy wait after a block already sleeps. Without it a
		 * 16-sector run is about 12 ms that nothing of the same or lower priority can interrupt: an interrupt
		 * returning into kernel code does not reschedule on this core.
		 */
		if (i + 1 < n)
			cond_resched();
#endif
	}

	if (ok)
		++info.multi_writes;

	if (info.response_sent && info.last_command == 25) {
		bool released;

		if (!command(12, 0) && ok)
			ok = fail(FJ_SD_STATUS);
		released = wait_release();
		if (ok && !released)
			ok = fail(FJ_SD_BUSY);
	}

	if (ok) {
		ok = command(13, (u32)info.rca << 16);
		if (ok && (info.status & 0xfdf90008u))
			ok = fail(FJ_SD_STATUS);
	} else if (info.response_sent && info.last_command == 25) {
		write_abort();
	}

	if (!ok)
		++info.bad_writes;
	info.write_us = (u32)(fj_hw_now() - start_t);
	fruitjam_sd_lease_release();
	return ok ? (size_t)n * 512u : 0;
}

void fruitjam_sd_get_info(struct fruitjam_sd_info *out)
{
	fruitjam_sd_lease_acquire();
	if (!out) {
		fruitjam_sd_lease_release();
		return;
	}
	fj_hw_info(&hw, &info);
	*out = info;
	fruitjam_sd_lease_release();
}
