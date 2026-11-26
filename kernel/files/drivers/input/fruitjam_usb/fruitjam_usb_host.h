/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam PIO-USB host engine: one transaction at a time on the CH334F's
 * full-speed upstream link. Distilled from an earlier PIO-USB host for this
 * chip.
 */
#ifndef FJ_USB_HOST_H
#define FJ_USB_HOST_H

#include <linux/types.h>
#include "fruitjam_usb_wire.h"

enum fj_usb_status {
	FJ_USB_OK = 0,
	FJ_USB_SILENT = -1,	/* no reply packet */
	FJ_USB_NAK = -2,
	FJ_USB_STALL = -3,
	FJ_USB_BAD = -4,	/* reply present but undecodable or CRC bad */
	FJ_USB_NOTREADY = -5,
};

/* The last transaction: its capture, its reply and where its launch's time went. */
struct fj_usb_last {
	u32 captured_words;	/* D+'s runs written before the capture ended */
	u32 quiet_words;	/* D-'s runs */
	u32 decode_cycles;	/* the capture's decode, runs to the packet: DWT cycles */
	u32 packets;		/* packets recovered from the capture */
	u32 wait_us;		/* rx wait, microseconds */
	u32 tx_entries;		/* line states in the stream we sent */
	s64 launch_ns;		/* ktime_get_ns() when the stream was handed to DMA */
	bool acked;		/* the handshake state machine sent its ACK (an IN transaction) */
	u8 gate_pc;		/* frame state machine PC at the launch's first gate check; 12: frames off */
	u8 gate_waits;		/* sleeps before the frame had room for the launch */
	/* where the launch's time went, microseconds: the previous stream leaving, packing, the gate, arming to the trigger */
	u32 settle_us, pack_us, gate_us, arm_us;
	bool timed_out;
	u8 reply[FJ_USB_PACKET_MAX];
	int reply_len;		/* bytes in reply (PID first) or FJ_USB_E* */
};

int fj_usb_host_init(void);

/* Send one SOF now (frame number advances); nothing while the hardware frames the bus. */
void fj_usb_host_frame_now(void);
/* Bus reset: SE0 for 50 ms, then 100 ms of one SOF per ms. */
void fj_usb_host_bus_reset(void);

/*
 * Transactions. `ls` addresses a low-speed device behind the hub: every packet
 * we send carries a PRE and runs at x8, and the reply is decoded at x8.
 * `ep0` is the device's bMaxPacketSize0 (a short packet ends a control read).
 */
/* SETUP + DATA0 in one stream; true if the device ACKed. */
bool fj_usb_host_setup2(u8 addr, const u8 setup8[8], bool ls);
/* IN token; DATA payload (without PID/CRC) copied to out. Returns bytes or fj_usb_status. */
int fj_usb_host_in2(u8 addr, u8 ep, u8 *out, size_t out_max, bool ls);
/* Control read: SETUP, IN with NAK/silence retries and a SOF between tries, OUT status. */
int fj_usb_host_control_read2(u8 addr, const u8 setup8[8], u8 *out, size_t out_max, bool ls, unsigned int ep0);
/* Control write with no data: SETUP, then the zero-length status IN. 0 or fj_usb_status. */
int fj_usb_host_control_nodata(u8 addr, const u8 setup8[8], bool ls);
/*
 * Frames in hardware (PIO2 SM0 + DMA 7/8): a 1 ms SOF with no CPU in the
 * loop, never stretched; transactions start only where the frame has room.
 * The host functions sleep (a mutex), so they are for process context.
 */
void fj_usb_host_frames(bool on);

const struct fj_usb_last *fj_usb_host_last(void);

#endif /* FJ_USB_HOST_H */
