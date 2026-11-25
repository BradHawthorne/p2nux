// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The Fruit Jam display console and tty: printk (console=ttyFJ0) and a shell
 * on /dev/ttyFJ0, drawn with the kernel's VGA 8x16 font into the HSTX GREY4
 * plane. Not VT, not fbcon (those cost about 270 KiB here); the text layer is
 * fruitjam_hstx_text.c and scrolling remaps the scanout table (fj_hstx_set_scroll)
 * instead of moving pixels. Keyboard input arrives through
 * fj_hstx_con_input() once the USB host delivers keys. The text is also kept
 * as cells, so a display owner (/dev/fjdisplay) can take the plane and the
 * console can repaint itself when the owner goes or the kernel panics.
 */
#define pr_fmt(fmt) "fruitjam-hstx: " fmt

#include <linux/console.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/tty.h>
#include <linux/tty_driver.h>
#include <linux/tty_flip.h>
#include <linux/tty_port.h>

#include "fruitjam_hstx_drv.h"
#include "fruitjam_hstx_text.h"

static struct fj_text text;
static DEFINE_SPINLOCK(text_lock);
static struct tty_driver *fjcon_driver;
static struct tty_port fjcon_port;
static bool con_ready;

bool fj_hstx_con_ready(void)
{
	return con_ready;
}
EXPORT_SYMBOL_GPL(fj_hstx_con_ready);

static void fjcon_scroll(void *ctx, unsigned int top)
{
	fj_hstx_set_scroll(top);
}

bool fj_hstx_con_claim(void)
{
	unsigned long flags;
	bool ok;

	spin_lock_irqsave(&text_lock, flags);
	ok = fj_text_hide(&text);
	spin_unlock_irqrestore(&text_lock, flags);
	return ok;
}

void fj_hstx_con_release(void)
{
	unsigned long flags;
	unsigned int k;

	spin_lock_irqsave(&text_lock, flags);
	fj_text_show(&text);
	spin_unlock_irqrestore(&text_lock, flags);
	/* One ring row per locked stretch (160 glyphs); output in between draws directly. */
	for (k = 0; k < text.rows; k++) {
		spin_lock_irqsave(&text_lock, flags);
		fj_text_repaint_ring_row(&text, k);
		spin_unlock_irqrestore(&text_lock, flags);
	}
	spin_lock_irqsave(&text_lock, flags);
	fj_hstx_set_scroll(text.top);
	spin_unlock_irqrestore(&text_lock, flags);
}

void fj_hstx_con_panic_restore(void)
{
	unsigned int k;

	fj_text_show(&text);
	for (k = 0; k < text.rows; k++)
		fj_text_repaint_ring_row(&text, k);
	fj_hstx_set_scroll_panic(text.top);
}

/*
 * Rendering holds text_lock with interrupts off (printk may arrive from any
 * context), so a write is rendered in chunks: interrupts come back between
 * them. The longest locked stretch is measured for the dev knob.
 */
static unsigned int emit_chunk = FJ_HSTX_CON_CHUNK;
static u32 emit_max_ns, emit_calls;

static void fjcon_emit(const char *s, size_t n)
{
	while (n) {
		size_t c = (emit_chunk && n > emit_chunk) ? emit_chunk : n;
		unsigned long flags;
		u64 t0, dt;

		spin_lock_irqsave(&text_lock, flags);
		t0 = ktime_get_mono_fast_ns();
		fj_text_write(&text, s, c);
		dt = ktime_get_mono_fast_ns() - t0;
		if (dt > emit_max_ns)
			emit_max_ns = dt > 0xffffffffull ? 0xffffffffu : (u32)dt;
		emit_calls++;
		spin_unlock_irqrestore(&text_lock, flags);
		s += c;
		n -= c;
	}
}

void fj_hstx_con_emit_stats(unsigned int *chunk, u32 *max_ns, u32 *calls)
{
	*chunk = emit_chunk;
	*max_ns = emit_max_ns;
	*calls = emit_calls;
}
EXPORT_SYMBOL_GPL(fj_hstx_con_emit_stats);

void fj_hstx_con_emit_config(unsigned int chunk)
{
	emit_chunk = chunk;
	emit_max_ns = 0;
	emit_calls = 0;
}
EXPORT_SYMBOL_GPL(fj_hstx_con_emit_config);

/* The printk console. */
static void fjcon_con_write(struct console *co, const char *s, unsigned int n)
{
	fjcon_emit(s, n);
}

static struct tty_driver *fjcon_con_device(struct console *co, int *index)
{
	*index = 0;
	return fjcon_driver;
}

static struct console fjcon_console = {
	.name = "ttyFJ",
	.write = fjcon_con_write,
	.device = fjcon_con_device,
	.flags = CON_PRINTBUFFER,
	.index = -1,
};

/* The tty. */
static int fjcon_open(struct tty_struct *tty, struct file *filp)
{
	return tty_port_open(&fjcon_port, tty, filp);
}

static void fjcon_close(struct tty_struct *tty, struct file *filp)
{
	tty_port_close(&fjcon_port, tty, filp);
}

static ssize_t fjcon_write(struct tty_struct *tty, const u8 *buf, size_t n)
{
	fjcon_emit(buf, n);
	return n;
}

static unsigned int fjcon_write_room(struct tty_struct *tty)
{
	return 4096;
}

static const struct tty_operations fjcon_ops = {
	.open = fjcon_open,
	.close = fjcon_close,
	.write = fjcon_write,
	.write_room = fjcon_write_room,
};

static const struct tty_port_operations fjcon_port_ops = {
};

/* Dev knob support: the text cursor and scroll origin. */
void fj_hstx_con_state(unsigned int *top, unsigned int *x, unsigned int *y)
{
	*top = text.top;
	*x = text.x;
	*y = text.y;
}
EXPORT_SYMBOL_GPL(fj_hstx_con_state);

/* Keys from the USB host's keyboard become tty input. */
void fj_hstx_con_input(const u8 *keys, size_t n)
{
	tty_insert_flip_string(&fjcon_port, keys, n);
	tty_flip_buffer_push(&fjcon_port);
}
EXPORT_SYMBOL_GPL(fj_hstx_con_input);

static int __init fjcon_init(void)
{
	const struct font_desc *f = find_font("VGA8x16");
	const struct fj_hstx_mode *m = &fj_hstx_720p_rb;
	u16 *cells;
	int ret;

	if (!f)
		return -ENOENT;
	ret = fj_hstx_start(m);
	if (ret)
		return ret;
	/*
	 * White on level 1, not on 0. Level 1 is black on a TV-range sink (16 of
	 * 255), but the bench capture box would not lock on a frame that is
	 * mostly zeros: white text on 0 locked 1 in 4 restarts and a zero plane
	 * never, while any non-zero background locked 4 in 4 (measured on the bench).
	 */
	/* 160 x 45 cells, 14,400 B; without them the console still works but cannot be claimed. */
	cells = kmalloc_array((m->v_active / f->height) * (m->h_active / 8u), sizeof(*cells), GFP_KERNEL);
	fj_text_init(&text, fj_hstx_plane(), fj_hstx_pitch(m), m->h_active, m->v_active,
		     f->data, f->height, 15, 1, cells, fjcon_scroll, NULL);
	fj_text_clear(&text);

	fjcon_driver = tty_alloc_driver(1, TTY_DRIVER_REAL_RAW);
	if (IS_ERR(fjcon_driver)) {
		fj_hstx_stop();
		return PTR_ERR(fjcon_driver);
	}
	fjcon_driver->driver_name = "fjcon";
	fjcon_driver->name = "ttyFJ";
	fjcon_driver->type = TTY_DRIVER_TYPE_SYSTEM;
	fjcon_driver->init_termios = tty_std_termios;
	tty_set_operations(fjcon_driver, &fjcon_ops);
	tty_port_init(&fjcon_port);
	fjcon_port.ops = &fjcon_port_ops;
	tty_port_link_device(&fjcon_port, fjcon_driver, 0);
	ret = tty_register_driver(fjcon_driver);
	if (ret) {
		tty_driver_kref_put(fjcon_driver);
		fj_hstx_stop();
		return ret;
	}
	register_console(&fjcon_console);
	con_ready = true;
	pr_info("console ttyFJ0, %ux%u cells of %s\n", text.cols, text.rows, f->name);
	return 0;
}
late_initcall(fjcon_init);
