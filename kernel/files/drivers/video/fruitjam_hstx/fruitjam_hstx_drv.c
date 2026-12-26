// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Fruit Jam HSTX GREY4 scanout driver: DVI out of the HSTX at clk_hstx =
 * clk_sys = 324 MHz, a 4 bpp plane in SRAM, three DMA channels and no CPU
 * in the frame loop; see fruitjam_hstx.h.
 *
 * The command channel (4) writes each four-word table entry {ctrl, fifo,
 * count, source} onto the pixel channel's (3) AL3 block through a 16-byte
 * write ring; the pixel channel, paced by the HSTX FIFO, plays it and
 * chains back. The last row's entry chains to the restart channel (5),
 * which writes the table address into the command channel's read trigger,
 * so the frame repeats in hardware. That last row's completion is the frame
 * interrupt; it counts, latches the sniffer CRC, and applies a pending scroll
 * so the rewrite lands in the vertical blank. (The superseded shape, a null trigger with
 * the reload in the interrupt handler, starved the FIFO at Linux latency.)
 */
#define pr_fmt(fmt) "fruitjam-hstx: " fmt

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/interrupt.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/crc32.h>
#include <linux/debugfs.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/seq_file.h>
#include <linux/swab.h>
#include <linux/time64.h>

#include "fruitjam_hstx.h"
#include "fruitjam_hstx_hw.h"
#include "fruitjam_hstx_drv.h"

static DEFINE_SPINLOCK(hstx_lock);
static const struct fj_hstx_mode *current_mode;
static int hstx_irq = -1;
static struct fj_hstx_stats stats;
static u32 *const lists = (u32 *)FJ_HSTX_LISTS_ADDR;	/* vblank_off, vblank_on, vactive */
static u32 *const restart = (u32 *)FJ_HSTX_RESTART_ADDR;	/* the table address, read by the restart channel */
static u32 *const latch = (u32 *)FJ_HSTX_LATCH_ADDR;		/* the last frame's CRC, written by the latch channel */
static u32 *const seed = (u32 *)FJ_HSTX_SEED_ADDR;		/* all ones, read by the seed channel */
static u32 *const table = (u32 *)FJ_HSTX_TABLE_ADDR;
static u8 *const plane = (u8 *)FJ_HSTX_PLANE_ADDR;
static const struct fj_hstx_alt *alt;	/* a scanout in place of the table (fj_hstx_set_alt), or NULL */
static unsigned int live_top;		/* the scroll the glass shows */
static void fj_hstx_alt_fallback(void);

/*
 * The pixel channel's control words as the table carries them: paced by the
 * HSTX FIFO, chained to the command channel, quiet. Rows are sniffed and the
 * lists are not, so the sniffer's CRC is of the plane alone. The last row
 * chains to the latch channel instead, which copies the CRC into its latch
 * and chains to the seed channel, which reseeds the sniffer, raises the frame
 * interrupt and chains to the restart channel: the frame's CRC is taken and
 * the next one begun at the frame's end, whatever the interrupt's latency -
 * the interrupt did both, and had only the vertical blank (667 us at 720p)
 * while printk can hold interrupts off for 8.7 ms (measured). The
 * loop closes without the CPU.
 */
/* FJ_HSTX_PX_CTRL, _LINE, _ROW and _LAST: fruitjam_hstx_regs.h. */

const struct fj_hstx_mode *fj_hstx_mode(void)
{
	return current_mode;
}
EXPORT_SYMBOL_GPL(fj_hstx_mode);

u8 *fj_hstx_plane(void)
{
	return plane;
}
EXPORT_SYMBOL_GPL(fj_hstx_plane);

void fj_hstx_get_stats(struct fj_hstx_stats *out)
{
	unsigned long flags;

	spin_lock_irqsave(&hstx_lock, flags);
	*out = stats;
	spin_unlock_irqrestore(&hstx_lock, flags);
}
EXPORT_SYMBOL_GPL(fj_hstx_get_stats);

/* One tick is a sixtieth of a CLOCK_MONOTONIC second. Cold path only. */
static u32 fj_hstx_monotonic_ticks(void)
{
	return (u32)div_u64(ktime_get_ns() * 60, NSEC_PER_SEC);
}

/* While the scanout runs, the frame interrupt is the tick. While it is stopped, the
 * monotonic clock is, and the count does not step backwards to get there. */
u32 fj_hstx_tick(void)
{
	unsigned long flags;
	u32 frames, tick;
	bool running;

	spin_lock_irqsave(&hstx_lock, flags);
	frames = stats.frames;
	running = current_mode != NULL;
	spin_unlock_irqrestore(&hstx_lock, flags);
	if (running)
		return frames;
	tick = fj_hstx_monotonic_ticks();
	return frames > tick ? frames : tick;
}
EXPORT_SYMBOL_GPL(fj_hstx_tick);

static unsigned int scroll_top;
static bool scroll_pending;

static u32 fj_hstx_dwt(void)
{
	return readl((void __iomem *)0xe0001004ul);
}

/* The row-source walk, stamped. The caller holds hstx_lock. */
static void fj_hstx_scroll_apply(unsigned int top)
{
	const struct fj_hstx_mode *m = current_mode;
	u32 t0, cycles;

	if (!m)
		return;
	t0 = fj_hstx_dwt();
	fj_hstx_scroll_table(m, table, (u32)FJ_HSTX_PLANE_ADDR, top);
	cycles = fj_hstx_dwt() - t0;
	stats.scroll_cycles = cycles;
	if (cycles > stats.scroll_max)
		stats.scroll_max = cycles;
	stats.scrolls++;
}

static void set_scroll_locked(unsigned int top)
{
	if (!current_mode)
		return;
	scroll_top = top;
	scroll_pending = true;
}

void fj_hstx_set_scroll(unsigned int top)
{
	unsigned long flags;

	spin_lock_irqsave(&hstx_lock, flags);
	set_scroll_locked(top);
	spin_unlock_irqrestore(&hstx_lock, flags);
}
EXPORT_SYMBOL_GPL(fj_hstx_set_scroll);

/* A panic: whoever was interrupted may hold the lock; take it if it is free and write anyway. */
void fj_hstx_set_scroll_panic(unsigned int top)
{
	unsigned long flags;
	bool locked = spin_trylock_irqsave(&hstx_lock, flags);

	if (current_mode && !alt)
		fj_hstx_scroll_apply(top);
	live_top = top;			/* an alt scanout takes it at its next frame */
	scroll_pending = false;
	if (locked)
		spin_unlock_irqrestore(&hstx_lock, flags);
}

static u32 cyc_last;		/* the cycle counter at the last frame interrupt */
static bool cyc_valid;		/* false until the first frame interrupt after a start */

static irqreturn_t fj_hstx_isr(int irq, void *data)
{
	void __iomem *dma = fj_hstx_dma();
	u32 stat, now;

	if (!(readl(dma + FJ_DMA_INTS0) & BIT(FJ_HSTX_CH_SEED)))
		return IRQ_NONE;
	writel(BIT(FJ_HSTX_CH_SEED), dma + FJ_DMA_INTS0);
	/* The frame's CRC is latched and the sniffer reseeded; the restart channel is re-arming the table. */
	stats.frames++;
	now = fj_hstx_dwt();
	if (cyc_valid) {
		u32 d = now - cyc_last;

		stats.cyc_sum += d;
		stats.cyc_frames++;
		if (!stats.cyc_min || d < stats.cyc_min)
			stats.cyc_min = d;
		if (d > stats.cyc_max)
			stats.cyc_max = d;
	}
	cyc_last = now;
	cyc_valid = true;
	stat = readl(fj_hstx_fifo() + FJ_HSTX_FIFO_STAT);
	if (stat & FJ_HSTX_FIFO_EMPTY)
		stats.fifo_empty_at_irq++;
	if (stat & FJ_HSTX_FIFO_WOF) {
		stats.fifo_overflow++;
		writel(FJ_HSTX_FIFO_WOF, fj_hstx_fifo() + FJ_HSTX_FIFO_STAT);
	}
	stats.crc = READ_ONCE(*latch);	/* a whole frame's until the next frame's end, however late this runs */
	/* A scroll posted by the console lands here, once a frame, in the blank that follows this interrupt. */
	spin_lock(&hstx_lock);
	if (scroll_pending) {
		scroll_pending = false;
		live_top = scroll_top;
		if (!alt)
			fj_hstx_scroll_apply(live_top);
	}
	if (alt && !alt->frame(live_top, alt->data))
		fj_hstx_alt_fallback();
	spin_unlock(&hstx_lock);
	return IRQ_HANDLED;
}

/* The Fruit Jam's bounds for the waits below, as the SD driver bounds its own (fruitjam_sd_hw.h): a reset is done
 * within a few cycles, and a DMA abort within the transfer in flight, so 1 ms is far beyond either. */
#define FJ_HSTX_RESET_US	1000u
#define FJ_HSTX_ABORT_US	1000u

static u64 fj_hstx_now_us(void)
{
	return ktime_to_us(ktime_get());
}

static void fj_hstx_dma_abort(unsigned int ch)
{
	void __iomem *dma = fj_hstx_dma();
	u64 end = fj_hstx_now_us() + FJ_HSTX_ABORT_US;

	writel(BIT(ch), dma + FJ_DMA_CHAN_ABORT);
	while (readl(dma + FJ_DMA_CHAN_ABORT) & BIT(ch))
		if (fj_hstx_now_us() >= end) {
			pr_warn_once("DMA channel %u did not abort within %u us\n", ch, FJ_HSTX_ABORT_US);
			return;
		}
}

static void fj_hstx_hw_stop(void)
{
	void __iomem *dma = fj_hstx_dma(), *px = fj_hstx_ch(FJ_HSTX_CH_PIXEL), *cmd = fj_hstx_ch(FJ_HSTX_CH_CMD);
	void __iomem *rs = fj_hstx_ch(FJ_HSTX_CH_RESTART);
	void __iomem *la = fj_hstx_ch(FJ_HSTX_CH_LATCH), *sd = fj_hstx_ch(FJ_HSTX_CH_SEED);
	void __iomem *resets = (void __iomem *)FJ_HSTX_RESETS_BASE;
	unsigned int spins;
	u64 end;
	u32 ctrl;

	writel(readl(dma + FJ_DMA_INTE0) & ~BIT(FJ_HSTX_CH_SEED), dma + FJ_DMA_INTE0);
	/* As erratum RP2350-E5 asks, every channel of the chain disabled before any is aborted */
	writel(readl(px + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN, px + FJ_DMA_AL1_CTRL);
	writel(readl(cmd + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN, cmd + FJ_DMA_AL1_CTRL);
	writel(readl(rs + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN, rs + FJ_DMA_AL1_CTRL);
	writel(readl(la + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN, la + FJ_DMA_AL1_CTRL);
	writel(readl(sd + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_EN, sd + FJ_DMA_AL1_CTRL);
	/* An abort must not wait on a DREQ the FIFO will never raise again. */
	ctrl = readl(px + FJ_DMA_AL1_CTRL) & ~FJ_DMA_CTRL_TREQ(0x3f);
	writel(ctrl | FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_FORCE), px + FJ_DMA_AL1_CTRL);
	fj_hstx_dma_abort(FJ_HSTX_CH_PIXEL);
	fj_hstx_dma_abort(FJ_HSTX_CH_CMD);
	fj_hstx_dma_abort(FJ_HSTX_CH_RESTART);
	fj_hstx_dma_abort(FJ_HSTX_CH_LATCH);
	fj_hstx_dma_abort(FJ_HSTX_CH_SEED);
	writel(BIT(FJ_HSTX_CH_PIXEL) | BIT(FJ_HSTX_CH_CMD) | BIT(FJ_HSTX_CH_RESTART) | BIT(FJ_HSTX_CH_LATCH) |
	       BIT(FJ_HSTX_CH_SEED), dma + FJ_DMA_INTS0);
	for (spins = 10000; spins && !(readl(fj_hstx_fifo() + FJ_HSTX_FIFO_STAT) & FJ_HSTX_FIFO_EMPTY); spins--)
		;
	writel(0, fj_hstx_ctrl() + FJ_HSTX_REG_CSR);
	writel(readl(resets + FJ_RESETS_RESET) | FJ_RESETS_HSTX, resets + FJ_RESETS_RESET);
	writel(readl(resets + FJ_RESETS_RESET) & ~FJ_RESETS_HSTX, resets + FJ_RESETS_RESET);
	end = fj_hstx_now_us() + FJ_HSTX_RESET_US;
	while (!(readl(resets + FJ_RESETS_DONE) & FJ_RESETS_HSTX))
		if (fj_hstx_now_us() >= end) {
			pr_warn_once("HSTX did not leave reset within %u us\n", FJ_HSTX_RESET_US);
			break;
		}
}

static void fj_hstx_hw_start(const struct fj_hstx_mode *m, const struct fj_hstx_alt *a, u32 ptrs)
{
	void __iomem *ctrl = fj_hstx_ctrl(), *dma = fj_hstx_dma();
	void __iomem *px = fj_hstx_ch(FJ_HSTX_CH_PIXEL), *cmd = fj_hstx_ch(FJ_HSTX_CH_CMD);
	void __iomem *rs = fj_hstx_ch(FJ_HSTX_CH_RESTART);
	void __iomem *la = fj_hstx_ch(FJ_HSTX_CH_LATCH), *sd = fj_hstx_ch(FJ_HSTX_CH_SEED);
	void __iomem *clocks = (void __iomem *)FJ_HSTX_CLOCKS_BASE;
	void __iomem *resets = (void __iomem *)FJ_HSTX_RESETS_BASE;
	static const u8 lane_p[3] = { 15, 17, 19 }, lane_n[3] = { 14, 16, 18 };
	unsigned int lane, pin, spins;
	u64 end;

	writel(readl(resets + FJ_RESETS_RESET) & ~FJ_RESETS_HSTX, resets + FJ_RESETS_RESET);
	end = fj_hstx_now_us() + FJ_HSTX_RESET_US;
	while (!(readl(resets + FJ_RESETS_DONE) & FJ_RESETS_HSTX))
		if (fj_hstx_now_us() >= end) {
			pr_warn_once("HSTX did not leave reset within %u us\n", FJ_HSTX_RESET_US);
			break;
		}
	/*
	 * clk_hstx = PLL_SYS / 1 = 324 MHz; the expander divides by 5 to the
	 * 64.8 MHz pixel clock. Wait for the clock to actually stop and start
	 * (ENABLED follows ENABLE by a few cycles of both clocks): the expander
	 * registers written before it runs were sometimes not taken, which
	 * left ENC_SHIFT at zero and every glyph invisible while uniform fills
	 * still looked right (D2, 2026-09-17).
	 */
	writel(readl(clocks + FJ_CLK_HSTX_CTRL) & ~FJ_CLK_HSTX_ENABLE, clocks + FJ_CLK_HSTX_CTRL);
	for (spins = 100000; spins && (readl(clocks + FJ_CLK_HSTX_CTRL) & FJ_CLK_HSTX_ENABLED); spins--)
		;
	writel(1u << 16, clocks + FJ_CLK_HSTX_DIV);
	writel(FJ_CLK_HSTX_AUX_PLL_SYS, clocks + FJ_CLK_HSTX_CTRL);
	writel(FJ_CLK_HSTX_AUX_PLL_SYS | FJ_CLK_HSTX_ENABLE, clocks + FJ_CLK_HSTX_CTRL);
	for (spins = 100000; spins && !(readl(clocks + FJ_CLK_HSTX_CTRL) & FJ_CLK_HSTX_ENABLED); spins--)
		;

	writel(0, ctrl + FJ_HSTX_REG_CSR);
	writel(a ? a->expand_tmds : FJ_HSTX_EXPAND_TMDS, ctrl + FJ_HSTX_REG_EXPAND_TMDS);
	writel(a ? a->expand_shift : FJ_HSTX_EXPAND_SHIFT, ctrl + FJ_HSTX_REG_EXPAND_SHIFT);
	if (readl(ctrl + FJ_HSTX_REG_EXPAND_SHIFT) != (a ? a->expand_shift : FJ_HSTX_EXPAND_SHIFT) ||
	    readl(ctrl + FJ_HSTX_REG_EXPAND_TMDS) != (a ? a->expand_tmds : FJ_HSTX_EXPAND_TMDS))
		pr_warn("expander registers did not take (%08x %08x)\n",
			readl(ctrl + FJ_HSTX_REG_EXPAND_SHIFT), readl(ctrl + FJ_HSTX_REG_EXPAND_TMDS));
	writel(FJ_HSTX_CSR, ctrl + FJ_HSTX_REG_CSR);
	/* Crossbar: clock on GPIO13/12, lanes 0..2 on 15/14, 17/16, 19/18; N is the inverted P. */
	writel(FJ_HSTX_BIT_CLK, ctrl + FJ_HSTX_REG_BIT(13 - 12));
	writel(FJ_HSTX_BIT_CLK | FJ_HSTX_BIT_INV, ctrl + FJ_HSTX_REG_BIT(12 - 12));
	for (lane = 0; lane < 3; lane++) {
		u32 sel = FJ_HSTX_BIT_SEL_P(lane * 10) | FJ_HSTX_BIT_SEL_N(lane * 10 + 1);

		writel(sel, ctrl + FJ_HSTX_REG_BIT(lane_p[lane] - 12));
		writel(sel | FJ_HSTX_BIT_INV, ctrl + FJ_HSTX_REG_BIT(lane_n[lane] - 12));
	}
	for (pin = FJ_HSTX_GPIO_FIRST; pin <= FJ_HSTX_GPIO_LAST; pin++)
		fj_hstx_pad_init(pin);

	/* Pixel channel: every table entry rewrites its AL3 block; it starts disabled. */
	fj_hstx_dma_abort(FJ_HSTX_CH_PIXEL);
	fj_hstx_dma_abort(FJ_HSTX_CH_CMD);
	fj_hstx_dma_abort(FJ_HSTX_CH_RESTART);
	writel(0, px + FJ_DMA_READ_ADDR);
	writel(FJ_HSTX_FIFO_BASE + FJ_HSTX_FIFO_DATA, px + FJ_DMA_WRITE_ADDR);
	writel(0, px + FJ_DMA_TRANS_COUNT);
	writel(FJ_HSTX_PX_CTRL_LINE & ~FJ_DMA_CTRL_EN, px + FJ_DMA_AL1_CTRL);
	/* Command channel: four words per trigger onto the pixel channel's AL3 block, a 16-byte write ring. */
	writel((u32)(uintptr_t)table, cmd + FJ_DMA_READ_ADDR);
	writel(FJ_DMA_CH(FJ_HSTX_CH_PIXEL) + FJ_DMA_AL3_CTRL, cmd + FJ_DMA_WRITE_ADDR);
	writel(FJ_HSTX_ENTRY_WORDS, cmd + FJ_DMA_TRANS_COUNT);
	writel(FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_INCR_READ | FJ_DMA_CTRL_INCR_WRITE |
	       FJ_DMA_CTRL_RING_WRITE | FJ_DMA_CTRL_RING_SIZE(4) | FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_FORCE) |
	       FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_CMD) | FJ_DMA_CTRL_IRQ_QUIET | FJ_DMA_CTRL_EN, cmd + FJ_DMA_AL1_CTRL);
	/*
	 * Restart channel: one word, the table address, into the command
	 * channel's read-trigger. Nothing in it increments, so this one
	 * configuration arms it for every frame. Under an alt scanout it is the
	 * pointer channel instead: one list address a trigger from the alt's
	 * 256 pointers, its reads wrapping on their 1 KiB, so it too needs no
	 * re-arming.
	 */
	*restart = (u32)(uintptr_t)table;
	writel(a ? ptrs : (u32)(uintptr_t)restart, rs + FJ_DMA_READ_ADDR);
	writel(FJ_DMA_CH(FJ_HSTX_CH_CMD) + FJ_DMA_AL3_READ_ADDR_TRIG, rs + FJ_DMA_WRITE_ADDR);
	writel(1, rs + FJ_DMA_TRANS_COUNT);
	writel(FJ_DMA_CTRL_SIZE_32 | (a ? FJ_DMA_CTRL_INCR_READ | FJ_DMA_CTRL_RING_SIZE(10) : 0) |
	       FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_FORCE) | FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_RESTART) | FJ_DMA_CTRL_IRQ_QUIET |
	       FJ_DMA_CTRL_EN, rs + FJ_DMA_AL1_CTRL);
	/*
	 * The frame's end (K7 lap 7): the latch channel copies the sniffer's CRC into its word and chains to the seed
	 * channel, which writes the seed back, raises the frame interrupt and chains to restart. One word each, nothing
	 * incremented: one configuration arms them for every frame, as it does the restart channel.
	 */
	*seed = 0xffffffffu;
	*latch = 0;
	writel(FJ_HSTX_DMA_BASE + FJ_DMA_SNIFF_DATA, la + FJ_DMA_READ_ADDR);
	writel((u32)(uintptr_t)latch, la + FJ_DMA_WRITE_ADDR);
	writel(1, la + FJ_DMA_TRANS_COUNT);
	writel(FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_FORCE) | FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_SEED) |
	       FJ_DMA_CTRL_IRQ_QUIET | FJ_DMA_CTRL_EN, la + FJ_DMA_AL1_CTRL);
	writel((u32)(uintptr_t)seed, sd + FJ_DMA_READ_ADDR);
	writel(FJ_HSTX_DMA_BASE + FJ_DMA_SNIFF_DATA, sd + FJ_DMA_WRITE_ADDR);
	writel(1, sd + FJ_DMA_TRANS_COUNT);
	writel(FJ_DMA_CTRL_SIZE_32 | FJ_DMA_CTRL_TREQ(FJ_HSTX_DREQ_FORCE) | FJ_DMA_CTRL_CHAIN_TO(FJ_HSTX_CH_RESTART) |
	       FJ_DMA_CTRL_EN, sd + FJ_DMA_AL1_CTRL);
	/* Plain CRC32 of the rows, seeded all-ones each frame, as measured on the board. */
	writel(FJ_DMA_SNIFF_EN | FJ_DMA_SNIFF_DMACH(FJ_HSTX_CH_PIXEL), dma + FJ_DMA_SNIFF_CTRL);
	writel(0xffffffffu, dma + FJ_DMA_SNIFF_DATA);
	writel(FJ_BUS_DMA_R | FJ_BUS_DMA_W, (void __iomem *)(FJ_HSTX_BUSCTRL_BASE + FJ_BUS_PRIORITY));

	writel(BIT(FJ_HSTX_CH_SEED), dma + FJ_DMA_INTS0);
	writel(readl(dma + FJ_DMA_INTE0) | BIT(FJ_HSTX_CH_SEED), dma + FJ_DMA_INTE0);
	if (a)
		writel(ptrs, rs + FJ_DMA_AL3_READ_ADDR_TRIG);			/* first frame */
	else
		writel((u32)(uintptr_t)table, cmd + FJ_DMA_AL3_READ_ADDR_TRIG);	/* first frame */
}

static void fj_hstx_env(const struct fj_hstx_mode *m, struct fj_hstx_table_env *env)
{
	struct fj_hstx_lists *l = (struct fj_hstx_lists *)lists;

	env->plane = FJ_HSTX_PLANE_ADDR;
	env->pitch = fj_hstx_pitch(m);
	env->vblank_off = (u32)(uintptr_t)l->vblank_off;
	env->vblank_on = (u32)(uintptr_t)l->vblank_on;
	env->vactive = (u32)(uintptr_t)l->vactive;
	env->fifo = FJ_HSTX_FIFO_BASE + FJ_HSTX_FIFO_DATA;
	env->ctrl_line = FJ_HSTX_PX_CTRL_LINE;
	env->ctrl_row = FJ_HSTX_PX_CTRL_ROW;
	env->ctrl_last = FJ_HSTX_PX_CTRL_LAST;
}

/* The alt scanout told to stop writing the table's SRAM and forgotten. The caller holds hstx_lock. */
static void fj_hstx_alt_drop(void)
{
	if (alt) {
		alt->stop(alt->data);
		alt = NULL;
	}
}

/* Back to GREY4 from an alt scanout: the table rebuilt, at the scroll the glass shows. The caller holds hstx_lock. */
static void fj_hstx_alt_fallback(void)
{
	const struct fj_hstx_mode *m = current_mode;
	struct fj_hstx_table_env env;

	fj_hstx_alt_drop();
	fj_hstx_hw_stop();
	fj_hstx_env(m, &env);
	stats.table_words = fj_hstx_build_table(m, &env, table, FJ_HSTX_TABLE_MAX);
	fj_hstx_scroll_table(m, table, (u32)FJ_HSTX_PLANE_ADDR, live_top);
	fj_hstx_hw_start(m, NULL, 0);
}

int fj_hstx_set_alt(const struct fj_hstx_alt *a)
{
	const struct fj_hstx_mode *m;
	struct fj_hstx_table_env env;
	unsigned long flags;
	int err = 0;
	u32 ptrs;

	spin_lock_irqsave(&hstx_lock, flags);
	m = current_mode;
	if (!m) {
		err = -ENODEV;
	} else if (!a) {
		if (alt)
			fj_hstx_alt_fallback();
	} else {
		fj_hstx_alt_drop();
		fj_hstx_hw_stop();
		fj_hstx_env(m, &env);
		ptrs = a->build(m, &env, table, (u32)(FJ_HSTX_TABLE_END - FJ_HSTX_TABLE_ADDR), a->data);
		if (ptrs & 1023u)
			ptrs = 0;	/* the read ring wraps on a 1 KiB boundary */
		if (ptrs) {
			alt = a;
			fj_hstx_hw_start(m, a, ptrs);
		} else {
			err = -EINVAL;	/* nothing of it runs: the table back, over whatever it wrote */
			fj_hstx_build_table(m, &env, table, FJ_HSTX_TABLE_MAX);
			fj_hstx_scroll_table(m, table, (u32)FJ_HSTX_PLANE_ADDR, live_top);
			fj_hstx_hw_start(m, NULL, 0);
		}
	}
	spin_unlock_irqrestore(&hstx_lock, flags);
	return err;
}
EXPORT_SYMBOL_GPL(fj_hstx_set_alt);

int fj_hstx_start(const struct fj_hstx_mode *m)
{
	struct fj_hstx_table_env env;
	unsigned long flags;
	unsigned int words;

	if (hstx_irq < 0)
		return -ENODEV;
	if (!fj_hstx_mode_ok(m) || fj_hstx_plane_bytes(m) > FJ_HSTX_PLANE_MAX)
		return -EINVAL;
	if (FJ_HSTX_TABLE_ADDR + 4ul * FJ_HSTX_TABLE_WORDS(m) > FJ_HSTX_TABLE_END)
		return -ENOSPC;
	fj_hstx_stop();
	fj_hstx_build_lists(m, (struct fj_hstx_lists *)lists);
	fj_hstx_env(m, &env);
	words = fj_hstx_build_table(m, &env, table, FJ_HSTX_TABLE_MAX);
	if (!words)
		return -EINVAL;
	spin_lock_irqsave(&hstx_lock, flags);
	/* A start used to zero the frame count, so TickCount stepped backwards on the
	 * next read after a restart. Keep it,
	 * and seed it from the monotonic tick when that is ahead. The FIFO counters
	 * still belong to this run. */
	{
		u32 frames = stats.frames;
		u32 tick = fj_hstx_monotonic_ticks();

		memset(&stats, 0, sizeof(stats));
		cyc_valid = false;
		stats.frames = frames > tick ? frames : tick;
		stats.table_words = words;
	}
	scroll_pending = false;
	live_top = 0;
	current_mode = m;
	fj_hstx_hw_start(m, NULL, 0);
	spin_unlock_irqrestore(&hstx_lock, flags);
	pr_info("%s %ux%u (%ux%u raster, %u.%03u Hz), plane %u B at %08lx, table %u words\n",
		m->name, m->h_active, m->v_active, fj_hstx_h_total(m), fj_hstx_v_total(m),
		fj_hstx_refresh_millihz(m) / 1000, fj_hstx_refresh_millihz(m) % 1000,
		fj_hstx_plane_bytes(m), FJ_HSTX_PLANE_ADDR, words);
	return 0;
}
EXPORT_SYMBOL_GPL(fj_hstx_start);

void fj_hstx_stop(void)
{
	unsigned long flags;

	spin_lock_irqsave(&hstx_lock, flags);
	if (current_mode) {
		fj_hstx_alt_drop();	/* before anything rewrites the table's SRAM */
		fj_hstx_hw_stop();
		current_mode = NULL;
	}
	spin_unlock_irqrestore(&hstx_lock, flags);
}
EXPORT_SYMBOL_GPL(fj_hstx_stop);

/* Dev knob support: raw register readback, a re-trigger, and a CPU push into the FIFO. */
void fj_hstx_debug_regs(u32 *out, unsigned int n)
{
	void __iomem *dma = fj_hstx_dma(), *px = fj_hstx_ch(FJ_HSTX_CH_PIXEL), *cmd = fj_hstx_ch(FJ_HSTX_CH_CMD);
	void __iomem *clocks = (void __iomem *)FJ_HSTX_CLOCKS_BASE;
	u32 v[18] = {
		readl(fj_hstx_ctrl() + FJ_HSTX_REG_CSR), readl(clocks + FJ_CLK_HSTX_CTRL), readl(clocks + FJ_CLK_HSTX_DIV),
		readl(fj_hstx_fifo() + FJ_HSTX_FIFO_STAT),
		readl(px + FJ_DMA_CTRL_TRIG), readl(px + FJ_DMA_READ_ADDR), readl(px + FJ_DMA_TRANS_COUNT),
		readl(cmd + FJ_DMA_CTRL_TRIG), readl(cmd + FJ_DMA_READ_ADDR), readl(cmd + FJ_DMA_TRANS_COUNT),
		readl(dma + FJ_DMA_INTE0), readl(dma + FJ_DMA_INTS0), readl(dma + 0x400u),
		readl((void __iomem *)(FJ_HSTX_RESETS_BASE + FJ_RESETS_DONE)),
		readl((void __iomem *)(FJ_HSTX_IO_BANK0_BASE + 0x04u + 13u * 8u)),
		readl((void __iomem *)(FJ_HSTX_PADS_BANK0_BASE + 0x04u + 13u * 4u)),
		readl(fj_hstx_ctrl() + FJ_HSTX_REG_EXPAND_SHIFT), readl(fj_hstx_ctrl() + FJ_HSTX_REG_EXPAND_TMDS),
	};
	unsigned int i;

	for (i = 0; i < n && i < 18; i++)
		out[i] = v[i];
}
EXPORT_SYMBOL_GPL(fj_hstx_debug_regs);

void fj_hstx_debug_row_crc(u32 *mem_order, u32 *swapped)
{
	const struct fj_hstx_mode *m = current_mode;
	u32 a = 0xffffffffu, b = 0xffffffffu;
	unsigned int r, w, words;

	*mem_order = *swapped = 0;
	if (!m || alt)		/* an alt scanout's frame holds no row sources */
		return;
	words = fj_hstx_words_per_line(m);
	for (r = 0; r < m->v_active; r++) {
		const u32 *row = (const u32 *)(uintptr_t)table[fj_hstx_row_source_index(m, r)];

		a = crc32_be(a, (const u8 *)row, words * 4);
		for (w = 0; w < words; w++) {
			u32 v = swab32(row[w]);

			b = crc32_be(b, (const u8 *)&v, 4);
		}
	}
	*mem_order = a;
	*swapped = b;
}
EXPORT_SYMBOL_GPL(fj_hstx_debug_row_crc);

/*
 * debugfs fruitjam_hstx/stats: the counters and the monotonic clock, read together under the lock, so two reads
 * give the frame rate exactly: frames between them over the nanoseconds between them.
 */
static int fj_hstx_stats_show(struct seq_file *sf, void *unused)
{
	struct fj_hstx_stats s;
	unsigned long flags;
	u64 ns;

	spin_lock_irqsave(&hstx_lock, flags);
	s = stats;
	ns = ktime_get_ns();
	spin_unlock_irqrestore(&hstx_lock, flags);
	seq_printf(sf, "ns %llu\nframes %u\nfifo_empty_at_irq %u\nfifo_overflow %u\ncrc %08x\n",
		   ns, s.frames, s.fifo_empty_at_irq, s.fifo_overflow, s.crc);
	seq_printf(sf, "scrolls %u\nscroll_max_cycles %u\n", s.scrolls, s.scroll_max);
	seq_printf(sf, "cyc_frames %u\ncyc_sum %llu\ncyc_min %u\ncyc_max %u\n", s.cyc_frames, s.cyc_sum, s.cyc_min,
		   s.cyc_max);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(fj_hstx_stats);

static int fj_hstx_probe(struct platform_device *pdev)
{
	int irq = platform_get_irq(pdev, 0), ret;

	if (irq < 0)
		return irq;
	ret = devm_request_irq(&pdev->dev, irq, fj_hstx_isr, 0, "fjhstx", NULL);
	if (ret)
		return ret;
	hstx_irq = irq;
	debugfs_create_file("stats", 0444, debugfs_create_dir("fruitjam_hstx", NULL), NULL, &fj_hstx_stats_fops);
	pr_info("probed (DMA_IRQ_0 -> irq %d), plane %08lx, idle\n", irq, FJ_HSTX_PLANE_ADDR);
	return 0;
}

static const struct of_device_id fj_hstx_of_match[] = {
	{ .compatible = "raspberrypi,rp2350-hstx" },
	{ }
};
MODULE_DEVICE_TABLE(of, fj_hstx_of_match);

static struct platform_driver fj_hstx_driver = {
	.probe = fj_hstx_probe,
	.driver = { .name = "fruitjam-hstx", .of_match_table = fj_hstx_of_match },
};
module_platform_driver(fj_hstx_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Fruit Jam HSTX GREY4 scanout");
