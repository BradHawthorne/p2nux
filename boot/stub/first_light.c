// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The stub's step 2 test image, first light: startup, clocks, timer, LEDs and the USB log, and nothing of the boot.
 * It logs what it measured, then waits for commands on its port. It goes to BOOTSEL by itself on a fault, or when no
 * host opens its port within 30 s of the boot, so a bad build never strands the board; the watchdog, fed by the main
 * loop, restarts it if it stops.
 *
 * LEDs: blue, waiting for a host; green, a host opened the port; red, a fault, on the way to BOOTSEL; white, going
 * to BOOTSEL by request or by the 30 s. The LEDs hold their last colour through BOOTSEL.
 *
 * Commands, one a line: "gap MS" re-enumerates with every SETUP answered MS ms late (the host's ceiling between
 * polls); "sof" counts 4,000 of the host's frames against the timer (the crystal's error, in ppm); "clocks" measures
 * the clocks again; "stats"; "setups", the gap trial's SETUPs; "bootsel"; "boot"; "fault" (an undefined
 * instruction).
 */
#include <stdarg.h>
#include <stdbool.h>

#include "chip_id.h"
#include "clocks.h"
#include "fmt.h"
#include "leds.h"
#include "rom.h"
#include "rp2350.h"
#include "start.h"
#include "usbd.h"

#define HOST_WAIT_US		30000000u
#define REOPEN_WAIT_US		150000000u	/* some 25 SETUPs at the longest gap, before a host opens the port */
#define WATCHDOG_US		8000000u
#define GAP_MAX_MS		5000u		/* inside the watchdog's 8 s */
#define FAULT_MAGIC		0xfa170000u	/* scratch 0's top half, the exception number below it */
#define BRINGUP_MAGIC		0xb0070001u	/* scratch 3, from the first instruction until the port is up */
#define BRINGUP_FAILED		0xb0f00000u	/* scratch 0's top half: the last bring-up stopped; its stage below */
#define BRINGUP_WATCHDOG	0xffu		/* stopped outside a bounded wait: the watchdog restarted it */
#define SCRATCH(n)		(WATCHDOG_BASE + WATCHDOG_SCRATCH0 + (n) * WATCHDOG_SCRATCH_STRIDE)
/* the kernel's watchdog mask (rp2350_restart's, docs/boot.md): everything the PSM restarts, but bits 2-3 */
#define PSM_WDSEL_STUB		0x01fffff3u

static char log_buf[6144];
static uint32_t log_len, log_lost;
static bool leds_up;
static char line[32];
static uint32_t line_len;
static volatile bool line_ready;
static uint32_t since;		/* the port last open, or the last (re)connection */
static bool gap_trial;		/* re-enumerated with a gap: back to none if no host opens the port */

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *format, ...)
{
	uint32_t room = sizeof(log_buf) - log_len;
	va_list ap;
	int n;

	va_start(ap, format);
	n = fmt_v(log_buf + log_len, room, format, ap);
	va_end(ap);
	if (n < 0 || (uint32_t)n >= room) {
		log_lost++;		/* the line does not fit: it is dropped whole */
		return;
	}
	log_len += (uint32_t)n;
	usbd_tx(log_buf, log_len);
}

static void watchdog_feed(void)
{
	writel(WATCHDOG_US, WATCHDOG_BASE + WATCHDOG_LOAD);
}

/*
 * From the first instruction, before the clocks are known: the watchdog's tick counts clk_ref, whatever the ROM left
 * it on, in 12s, and the longest load. If the bring-up stops, the watchdog restarts the board, and the marker sends
 * that boot straight to BOOTSEL, where the board can be reached; clocks_init() sets the tick properly.
 */
static void watchdog_early(void)
{
	if (readl(SCRATCH(3)) == BRINGUP_MAGIC) {
		writel(0, SCRATCH(3));
		writel(BRINGUP_FAILED | BRINGUP_WATCHDOG, SCRATCH(0));
		rom_reboot(ROM_REBOOT_TYPE_BOOTSEL, 0);
	}
	writel(BRINGUP_MAGIC, SCRATCH(3));
	writel(CLOCKS_XOSC_KHZ / 1000u, TICKS_BASE + TICKS_WATCHDOG_CYCLES);
	writel(TICKS_WATCHDOG_CTRL_ENABLE, TICKS_BASE + TICKS_WATCHDOG_CTRL);
	writel(PSM_WDSEL_STUB, PSM_BASE + PSM_WDSEL);
	writel(0xffffff, WATCHDOG_BASE + WATCHDOG_LOAD);
	reg_set(WATCHDOG_BASE + WATCHDOG_CTRL, WATCHDOG_CTRL_ENABLE);
}

/* polled waits keep the device and the watchdog served */
static void wait_us(uint32_t us)
{
	uint32_t t0 = time_us();

	while (time_us() - t0 < us) {
		usbd_poll();
		watchdog_feed();
	}
}

static __attribute__((noreturn)) void to_bootsel(const char *why)
{
	say("bootsel: %s\n", why);
	wait_us(200000);		/* the line reaches an open port */
	if (leds_up)
		leds_show(32, 32, 32);
	rom_reboot(ROM_REBOOT_TYPE_BOOTSEL, 0);
	for (;;)
		;
}

/* a bounded wait in the bring-up ran out: recorded for the next boot, which runs on the fewest clocks */
void clocks_failed(enum clocks_stage stage)
{
	writel(0, SCRATCH(3));
	writel(BRINGUP_FAILED | stage, SCRATCH(0));
	rom_reboot(ROM_REBOOT_TYPE_BOOTSEL, 0);
	for (;;)
		;
}

void stub_fault(const struct fault_frame *frame, uint32_t exc_return, uint32_t ipsr)
{
	writel(FAULT_MAGIC | (ipsr & 0x1ff), SCRATCH(0));
	writel(frame->pc, SCRATCH(1));
	writel(readl(PPB_BASE + M33_CFSR), SCRATCH(2));
	(void)exc_return;
	if (leds_up)
		leds_show(64, 0, 0);
	rom_reboot(ROM_REBOOT_TYPE_BOOTSEL, 0);
	for (;;)
		;
}

static void report_fault_before(void)
{
	uint32_t s0 = readl(SCRATCH(0));

	if ((s0 & 0xffff0000u) == BRINGUP_FAILED) {
		say("bring-up record: the last boot stopped at stage %u (clocks.h; 255: the watchdog); this boot is safe mode\n",
		    s0 & 0xffff);
		writel(0, SCRATCH(0));
		return;
	}
	if ((s0 & 0xffff0000u) != FAULT_MAGIC) {
		say("fault record: none\n");
		return;
	}
	say("fault record: exception %u at pc 0x%08x, CFSR 0x%08x\n", s0 & 0x1ff, readl(SCRATCH(1)), readl(SCRATCH(2)));
	writel(0, SCRATCH(0));
}

static void report_clocks(void)
{
	say("clocks kHz: sys %u peri %u usb %u ref %u xosc %u rosc %u\n",
	    clocks_measure_khz(CLOCKS_FC0_SRC_CLK_SYS), clocks_measure_khz(CLOCKS_FC0_SRC_CLK_PERI),
	    clocks_measure_khz(CLOCKS_FC0_SRC_CLK_USB), clocks_measure_khz(CLOCKS_FC0_SRC_CLK_REF),
	    clocks_measure_khz(CLOCKS_FC0_SRC_XOSC_CLKSRC), clocks_measure_khz(CLOCKS_FC0_SRC_ROSC_CLKSRC));
}

static void report_stats(void)
{
	const struct usbd_stats *st = usbd_stats();

	say("usb: resets %u setups %u stalls %u configured %u us opened %u us baud %u; log %u bytes, %u lines lost\n",
	    st->resets, st->setups, st->stalls, st->configured_us, st->opened_us, st->baud, log_len, log_lost);
}

/* 4,000 of the host's 1 ms frames against TIMER0's microseconds: the crystal against the host's clock */
static void report_sof(void)
{
	const uint32_t frames = 4000;
	uint32_t f, f0, t0, n = 0;

	f0 = readl(USBCTRL_REGS_BASE + USB_SOF_RD) & USB_SOF_RD_COUNT;
	do {
		usbd_poll();
		f = readl(USBCTRL_REGS_BASE + USB_SOF_RD) & USB_SOF_RD_COUNT;
	} while (f == f0);
	t0 = time_us();
	f0 = f;
	while (n < frames) {
		uint32_t now = readl(USBCTRL_REGS_BASE + USB_SOF_RD) & USB_SOF_RD_COUNT;

		if (now != f) {
			n += (now - f) & USB_SOF_RD_COUNT;
			f = now;
		}
		usbd_poll();
		watchdog_feed();
	}
	n = time_us() - t0;
	say("sof: %u frames in %u us: %d ppm against the host\n", frames, n, ((int)n - (int)(frames * 1000u)) / 4);
}

static bool starts(const char *s, const char *word)
{
	while (*word)
		if (*s++ != *word++)
			return false;
	return *s == 0 || *s == ' ';
}

static uint32_t number(const char *s)
{
	uint32_t v = 0;

	while (*s && *s != ' ')
		s++;
	while (*s == ' ')
		s++;
	while (*s >= '0' && *s <= '9')
		v = v * 10 + (uint32_t)(*s++ - '0');
	return v;
}

void usbd_rx(const uint8_t *buf, uint32_t len)
{
	for (uint32_t i = 0; i < len && !line_ready; i++) {
		char c = (char)buf[i];

		if (c == '\r' || c == '\n') {
			if (line_len) {
				line[line_len] = 0;
				line_ready = true;
			}
		} else if (line_len < sizeof(line) - 1) {
			line[line_len++] = c;
		}
	}
}

static void reconnect(uint32_t gap_ms)
{
	wait_us(200000);
	usbd_disconnect();
	wait_us(500000);	/* the host sees the device go */
	usbd_set_setup_gap(gap_ms * 1000u);
	usbd_start(chip_id());
	gap_trial = gap_ms != 0;
}

/* the gap trial's SETUPs: the time since the one before shows where the host gave up and started again */
static void report_setups(void)
{
	uint32_t n, prev = 0;
	const struct usbd_setup_rec *r = usbd_setup_log(&n);

	say("setups: %u since the gap was set\n", n);
	for (uint32_t i = 0; i < n && i < USBD_SETUP_LOG; i++) {
		say("%u ms (+%u): %02x %02x value %04x length %u%s\n", r[i].t_us / 1000u, (r[i].t_us - prev) / 1000u,
		    r[i].type, r[i].request, r[i].value, r[i].length, r[i].superseded ? " superseded" : "");
		prev = r[i].t_us;
	}
}

static void command(void)
{
	say("> %s\n", line);
	if (starts(line, "gap")) {
		uint32_t ms = number(line);

		if (ms > GAP_MAX_MS) {
			say("gap: at most %u ms\n", GAP_MAX_MS);
			return;
		}
		say("gap: %u ms before each SETUP; reconnecting\n", ms);
		reconnect(ms);
		since = time_us();
	} else if (starts(line, "sof")) {
		report_sof();
	} else if (starts(line, "clocks")) {
		report_clocks();
	} else if (starts(line, "stats")) {
		report_stats();
	} else if (starts(line, "setups")) {
		report_setups();
	} else if (starts(line, "bootsel")) {
		to_bootsel("by request");
	} else if (starts(line, "boot")) {
		say("boot: by request\n");
		wait_us(200000);
		rom_reboot(ROM_REBOOT_TYPE_NORMAL, 0);
	} else if (starts(line, "fault")) {
		__asm__ volatile("udf #0");
	} else {
		say("?\n");
	}
}

void stub_main(void)
{
	const uint32_t reason = readl(WATCHDOG_BASE + WATCHDOG_REASON);
	struct xosc_start x;
	struct vreg_step v;
	bool ever_open = false;

	const bool safe = (readl(SCRATCH(0)) & 0xffff0000u) == BRINGUP_FAILED;

	watchdog_early();
	x = (struct xosc_start){ 0 };
	v = (struct vreg_step){ 0 };
	if (safe) {
		clocks_init_safe();
	} else {
		clocks_init(&x, &v);
		leds_start();
		leds_up = true;
		leds_show(0, 0, 32);
	}
	watchdog_feed();
	usbd_start(chip_id());
	writel(0, SCRATCH(3));

	say("p2nux stub, first light (step 2)\n");
	say("boot: watchdog REASON 0x%x, ROM version %u, QMI M0_TIMING 0x%08x\n", reason, rom_version(),
	    readl(XIP_QMI_BASE + QMI_M0_TIMING));
	report_fault_before();
	say("xosc: STATUS 0x%08x at entry, ROSC STATUS 0x%08x; ", x.status_at_entry, x.rosc_at_entry);
	if (!x.measured) {
		say("running, kept; ROSC %u kHz\n", x.rosc_khz);
	} else {
		say("started: stable %u us, true (%u ppm) ", x.stable_us, CLOCKS_XOSC_TRUE_PPM);
		if (x.true_us == CLOCKS_XOSC_NEVER)
			say("never");
		else
			say("from %u us", x.true_us);
		say("; samples of %u us against the ROSC at %u kHz, permille:", x.sample_us, x.rosc_khz);
		for (uint32_t i = 0; i < CLOCKS_XOSC_SAMPLES; i++)
			say(" %u", x.permille[i]);
		say("\n");
	}
	say("vreg: 0x%08x -> 0x%08x, VOUT_OK after %u us\n", v.vreg_before, v.vreg_after, v.ok_us);
	report_clocks();

	since = time_us();
	for (;;) {
		usbd_poll();
		watchdog_feed();
		if (line_ready) {
			command();
			line_len = 0;
			line_ready = false;
		}
		if (usbd_open()) {
			if (!ever_open) {
				ever_open = true;
				if (leds_up)
					leds_show(0, 32, 0);
				say("host: opened %u ms after the boot\n", usbd_stats()->opened_us / 1000u);
			}
			if (gap_trial) {
				gap_trial = false;
				usbd_set_setup_gap(0);	/* the trial is over: the host came back through it */
				say("gap: the host opened the port through the gap; none from now on\n");
			}
			since = time_us();
		} else if (!ever_open && time_us() - since > HOST_WAIT_US) {
			to_bootsel("no host opened the port within 30 s");
		} else if (gap_trial && time_us() - since > REOPEN_WAIT_US) {
			say("host: not back within %u s of the gap; reconnecting with none\n", REOPEN_WAIT_US / 1000000u);
			reconnect(0);
			since = time_us();
		}
	}
}
