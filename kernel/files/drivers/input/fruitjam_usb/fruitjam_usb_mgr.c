// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The host manager: one low real-time kernel thread brings the hub up,
 * attaches every occupied port (a boot keyboard or mouse, as an input
 * device), polls each on its requested interval, reads one port's status a
 * tick, re-enumerates a port whose connection changed, and starts over when
 * the hub stops answering for about a second.
 *
 * It sleeps on an exact hrtimer until its next deadline. Every endpoint keeps
 * a nominal schedule held in phase with the hardware frames
 * (fruitjam_usb_sched.h): a late service skips the slots it missed rather
 * than bursting, endpoints with the same interval share one wake, and a
 * status read rides a wake the polls already took.
 */
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/build_bug.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/string.h>

#include "fruitjam_usb_enum.h"
#include "fruitjam_usb_host.h"
#include "fruitjam_usb_hub.h"
#include "fruitjam_usb_hw.h"
#include "fruitjam_usb_input.h"
#include "fruitjam_usb_kbd.h"
#include "fruitjam_usb_kbd_state.h"
#include "fruitjam_usb_sched.h"

#define MGR_NS_PER_MS		1000000ll
#define MGR_STATUS_MS		63u	/* one port a tick: every port about four times a second */
#define MGR_STATUS_NS		((s64)MGR_STATUS_MS * MGR_NS_PER_MS)
#define MGR_STATUS_ROOM_MS	2u	/* a status read rides a poll's wake when the next poll is this far */
#define MGR_STATUS_LATE_MS	MGR_STATUS_MS	/* or once it is this late, the next poll near or not */
#define MGR_PLACE_GUARD_MS	3u	/* endpoints of different intervals are placed this far apart */
#define MGR_FAILS_TO_DETACH	50u

struct mgr_port {
	struct fj_usb_kbd dev;
	struct fj_kbd_state kbd;	/* keyboards only */
	struct input_dev *input;
	bool attached;
	s64 due;			/* the next nominal poll */
	unsigned int fails;		/* consecutive replies that were neither data nor NAK */
	u32 misses;			/* slots skipped because a service was late */
	struct fj_frame_track track;	/* where this port's polls reach the frame gate */
	s64 launched_at;		/* its last launch */
};

static struct fj_usb_hub hub;
static struct mgr_port ports[FJ_USB_HUB_MAX_PORTS + 1];
static bool hub_up;
static struct task_struct *mgr_task;
static struct {
	u32 hub_tries, attaches, detaches, kbd_reports, repeats, mouse_reports;
	u32 status_polls, status_fails, status_deferred, status_forced;
} st;

static s64 now_ns(void)
{
	return ktime_get_ns();
}

static bool is_keyboard(const struct mgr_port *p)
{
	return p->dev.protocol == FJ_USB_PROTO_KEYBOARD;
}

/* The typematic the input device asks for (EVIOCSREP may have changed it); a period of 0 repeats nothing. */
static void typematic_from_input(struct mgr_port *p)
{
	if (!p->input)
		return;
	p->kbd.delay_ns = (s64)max(p->input->rep[REP_DELAY], 0) * MGR_NS_PER_MS;
	p->kbd.period_ns = (s64)max(p->input->rep[REP_PERIOD], 0) * MGR_NS_PER_MS;
}

static void kbd_valid(struct mgr_port *p, const u8 report[8], s64 now)
{
	u8 presses[6], before[8];

	memcpy(before, p->kbd.snap, sizeof(before));
	typematic_from_input(p);
	fj_kbd_report(&p->kbd, report, now, presses);
	st.kbd_reports++;
	if (report[2] != FJ_KBD_ROLLOVER)
		fj_usb_input_keys(p->input, before, report);
}

static void kbd_repeat(struct mgr_port *p, s64 now)
{
	u8 key = fj_kbd_repeat_due(&p->kbd, now);

	if (key) {
		st.repeats++;
		fj_usb_input_repeat(p->input, key);
	}
}

static void detach_port(unsigned int n)
{
	struct mgr_port *p = &ports[n];

	if (!p->attached)
		return;
	p->attached = false;
	fj_usb_input_destroy(p->input);	/* the input core releases whatever was held */
	p->input = NULL;
	fj_kbd_reset(&p->kbd);
	st.detaches++;
	pr_info("port %u detached (was address %u, protocol %u)\n", n, p->dev.addr, p->dev.protocol);
}

static s64 port_interval(const struct mgr_port *p)
{
	return (s64)(p->dev.interval_ms ? p->dev.interval_ms : 10u) * MGR_NS_PER_MS;
}

/* The slot of another endpoint with the same interval, so one wake polls both; else a slot clear of the others. */
static s64 place_port(unsigned int n)
{
	s64 due[FJ_USB_HUB_MAX_PORTS], every[FJ_USB_HUB_MAX_PORTS], at;
	unsigned int i, k = 0;

	for (i = 1; i <= FJ_USB_HUB_MAX_PORTS; i++) {
		if (i == n || !ports[i].attached)
			continue;
		due[k] = ports[i].due;
		every[k++] = port_interval(&ports[i]);
	}
	at = fj_sched_join(now_ns(), port_interval(&ports[n]), due, every, k);
	if (at >= 0)
		return at;
	return fj_sched_place(now_ns(), port_interval(&ports[n]), due, every, k,
			      (s64)MGR_PLACE_GUARD_MS * MGR_NS_PER_MS);
}

static void attach_port(unsigned int n)
{
	struct mgr_port *p = &ports[n];
	int r;

	if (fj_usb_hub_port_reset(&hub, n))
		return;
	r = fj_usb_kbd_attach(&p->dev, (u8)(1 + n), (u8)n, (hub.status[n] & FJ_USB_PS_LOW_SPEED) != 0);
	if (r) {
		pr_info("port %u: enumeration failed at step %d\n", n, -r);
		return;
	}
	fj_kbd_reset(&p->kbd);
	p->input = fj_usb_input_create(&p->dev, n);
	p->attached = true;
	p->fails = 0;
	p->due = place_port(n);
	p->track.valid = false;
	p->launched_at = 0;
	st.attaches++;
	pr_info("port %u: %s at address %u, ep %02x, %u-byte reports every %u ms, idle %u ms, config %s (%d B)\n", n,
		is_keyboard(p) ? "keyboard" : p->dev.protocol == FJ_USB_PROTO_MOUSE ? "mouse" : "boot device",
		p->dev.addr, p->dev.ep, p->dev.ep_size, p->dev.interval_ms, p->dev.idle_ms,
		p->dev.config_read ? "read" : "assumed", p->dev.config_len);
}

static bool bring_up_hub(void)
{
	unsigned int n;

	if (fj_usb_host_init())
		return false;
	msleep(st.hub_tries++ ? 200 : 600);	/* the hub's power-up after VBUS; the first one is cold */
	fj_usb_host_bus_reset();
	if (fj_usb_hub_attach(&hub, 1)) {
		pr_info("hub enumeration failed at step %d\n", hub.step);
		return false;
	}
	for (n = 1; n <= hub.info.ports; n++) {
		ports[n].attached = false;
		if (hub.status[n] & FJ_USB_PS_CONNECTION)
			attach_port(n);
	}
	return true;
}

/* One port's status per tick, so a status read never holds up the endpoints for long. */
static void check_one_port(void)
{
	static unsigned int next_port = 1, silent;
	unsigned int n;
	u8 s[8];

	if (!hub.info.ports)
		return;
	n = next_port;
	next_port = next_port % hub.info.ports + 1;
	if (fj_usb_hub_port_status(&hub, n)) {
		st.status_fails++;
		if (++silent >= 4u * hub.info.ports) {	/* about a second of silence: start over */
			silent = 0;
			pr_info("the hub stopped answering; re-enumerating\n");
			for (n = 1; n <= hub.info.ports; n++)
				detach_port(n);
			hub_up = false;
		}
		return;
	}
	silent = 0;
	st.status_polls++;
	if (!(hub.change[n] & FJ_USB_PC_CONNECTION))
		return;
	fj_usb_hub_req_port_feature(s, false, FJ_USB_C_PORT_CONNECTION, (u8)n);
	fj_usb_host_control_nodata(hub.addr, s, false);
	detach_port(n);
	if (hub.status[n] & FJ_USB_PS_CONNECTION) {
		msleep(100);	/* connect debounce */
		attach_port(n);
	}
}

/* Every endpoint shares the frames, so a phase error is everyone's: all schedules move together. */
static void shift_schedules(s64 ns)
{
	unsigned int n;

	for (n = 1; n <= FJ_USB_HUB_MAX_PORTS; n++)
		ports[n].due += ns;
}

static void service_port(unsigned int n, struct mgr_port *p)
{
	struct fj_frame_track *tracks[FJ_USB_HUB_MAX_PORTS];
	s64 interval = port_interval(p), start = now_ns(), due = p->due, c;
	const struct fj_usb_last *l;
	unsigned int i, k = 0;
	u8 report[8];
	int r;

	r = fj_usb_kbd_poll_once(&p->dev, report);
	l = fj_usb_host_last();
	p->launched_at = l->launch_ns;
	p->due = fj_sched_advance(p->due, interval, now_ns(), &p->misses);

	/* The frame controller: where the polls reach the frame gate moves every schedule together. */
	fj_frame_track(&p->track, l->gate_pc, start - due);
	for (i = 1; i <= FJ_USB_HUB_MAX_PORTS; i++) {
		if (!ports[i].attached)
			continue;
		if (!fj_frame_track_fresh(ports[i].launched_at, l->launch_ns, port_interval(&ports[i])))
			ports[i].track.valid = false;	/* not launching: its average is not where it polls */
		tracks[k++] = &ports[i].track;
	}
	c = fj_frame_group_correction(tracks, k);
	if (c)
		shift_schedules(c);

	if (r > 0) {
		p->fails = 0;
		if (p->dev.protocol == FJ_USB_PROTO_MOUSE) {
			st.mouse_reports++;
			fj_usb_input_mouse(p->input, report, r);
		} else if (is_keyboard(p)) {
			kbd_valid(p, report, l->launch_ns);
		}
		memcpy(p->dev.last_report, report, 8);	/* the report the duplicate filter compares against */
	} else if (r == 0 || r == FJ_USB_NAK || (r == FJ_USB_SILENT && !l->acked)) {
		p->fails = 0;	/* a quiet poll: nothing was lost */
	} else {
		/* Corrupt, or silent after the handshake went out: a report may be gone. */
		if (is_keyboard(p))
			fj_kbd_corrupt(&p->kbd);
		if (++p->fails >= MGR_FAILS_TO_DETACH)
			detach_port(n);
	}
}

static s64 earlier(s64 a, s64 b)
{
	return (b >= 0 && b < a) ? b : a;
}

/* The earliest slot among attached ports, or -1 when none is attached. */
static s64 next_poll(void)
{
	s64 first = -1;
	unsigned int n;

	for (n = 1; n <= hub.info.ports && n <= FJ_USB_HUB_MAX_PORTS; n++)
		if (ports[n].attached && (first < 0 || ports[n].due < first))
			first = ports[n].due;
	return first;
}

/*
 * The hub's status, one port a tick, read after the polls of a wake when the next poll is at least
 * MGR_STATUS_ROOM_MS away (a read takes under one). An endpoint polled every 1 or 2 ms never leaves that
 * room, so past MGR_STATUS_LATE_MS the read goes ahead and the next poll waits for it.
 */
static void status_in_this_wake(s64 *next_status)
{
	switch (fj_status_when(now_ns(), *next_status, next_poll(), (s64)MGR_STATUS_ROOM_MS * MGR_NS_PER_MS,
			       (s64)MGR_STATUS_LATE_MS * MGR_NS_PER_MS)) {
	case FJ_STATUS_NOT_DUE:
		return;
	case FJ_STATUS_DEFER:
		st.status_deferred++;
		return;
	case FJ_STATUS_FORCED:
		st.status_forced++;
		break;
	case FJ_STATUS_READ:
		break;
	}
	check_one_port();
	*next_status = fj_sched_advance(*next_status, MGR_STATUS_NS, now_ns(), NULL);
}

static int mgr_thread(void *data)
{
	s64 next_status = 0;

	while (!kthread_should_stop()) {
		s64 wake;
		unsigned int n;

		if (!hub_up) {
			hub_up = bring_up_hub();
			if (!hub_up)
				msleep_interruptible(1000);
			next_status = now_ns() + MGR_STATUS_NS;
			continue;
		}
		for (n = 1; n <= hub.info.ports && hub_up; n++) {
			struct mgr_port *p = &ports[n];

			if (!p->attached)
				continue;
			if (now_ns() >= p->due)
				service_port(n, p);
			if (p->attached && is_keyboard(p))
				kbd_repeat(p, now_ns());
		}
		if (hub_up)
			status_in_this_wake(&next_status);
		/* a status read wakes the manager only when no endpoint is polled; else it rides a poll's wake */
		wake = next_poll() >= 0 ? S64_MAX : next_status;
		for (n = 1; n <= hub.info.ports; n++) {
			if (!ports[n].attached)
				continue;
			wake = earlier(wake, ports[n].due);
			wake = earlier(wake, fj_kbd_next_event(&ports[n].kbd));
		}
		if (wake > now_ns()) {
			ktime_t kt = ns_to_ktime(wake);

			/*
			 * No slack: a wake's polls are back to back and the next wake is a slot away, so
			 * there is nothing to coalesce, and a slack puts an early tail on the launches.
			 */
			set_current_state(TASK_INTERRUPTIBLE);
			if (!kthread_should_stop())
				schedule_hrtimeout_range(&kt, 0, HRTIMER_MODE_ABS);
			__set_current_state(TASK_RUNNING);
		}
	}
	return 0;
}

/* debugfs fruitjam_usb/stats: the manager's counters, then one line a hub port. */
static int fj_usb_stats_show(struct seq_file *m, void *v)
{
	unsigned int n;

	seq_printf(m, "hub_up %u hub_tries %u attaches %u detaches %u kbd_reports %u repeats %u mouse_reports %u\n",
		   hub_up, st.hub_tries, st.attaches, st.detaches, st.kbd_reports, st.repeats, st.mouse_reports);
	seq_printf(m, "status_polls %u status_fails %u status_deferred %u status_forced %u\n",
		   st.status_polls, st.status_fails, st.status_deferred, st.status_forced);
	for (n = 1; n <= hub.info.ports && n <= FJ_USB_HUB_MAX_PORTS; n++) {
		const struct mgr_port *p = &ports[n];

		seq_printf(m, "port %u attached %u addr %u protocol %u polls %u reports %u dups %u naks %u silences %u errors %u misses %u untrusted %u presses %u releases %u\n",
			   n, p->attached, p->dev.addr, p->dev.protocol, p->dev.polls, p->dev.reports, p->dev.dups,
			   p->dev.naks, p->dev.silences, p->dev.errors, p->misses, p->kbd.untrusted, p->kbd.presses,
			   p->kbd.releases);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(fj_usb_stats);

static int __init fj_usb_mgr_init(void)
{
	/* the scheduling model's launch window is the engine's */
	BUILD_BUG_ON(FJ_FRAME_PC_SLOT0 != FJ_USB_FRAME_PC_SLOT0 || FJ_FRAME_PC_LATEST != FJ_USB_FRAME_PC_LATEST);
	mgr_task = kthread_run(mgr_thread, NULL, "fjusb");
	if (IS_ERR(mgr_task)) {
		int err = PTR_ERR(mgr_task);

		mgr_task = NULL;
		return err;
	}
	/*
	 * A low real-time thread: a busy normal task otherwise delays its wakes by
	 * milliseconds and slots are missed. The kernel's real-time throttling still
	 * leaves normal tasks their share if the bus turns pathological.
	 */
	sched_set_fifo_low(mgr_task);
	debugfs_create_file("stats", 0444, debugfs_create_dir("fruitjam_usb", NULL), NULL, &fj_usb_stats_fops);
	pr_info("manager started: hub, keyboards and mice, hot-plug\n");
	return 0;
}
late_initcall(fj_usb_mgr_init);
