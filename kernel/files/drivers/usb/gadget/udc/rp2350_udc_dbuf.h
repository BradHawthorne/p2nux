/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2026 Bradley Hawthorne
 *
 * The RP2350 USB device's double-buffer arithmetic, pure so the host can test it
 * (tools/tests/test_udc_dbuf.py).
 *
 * A buffer control word is two 16-bit halves: buffer 0 low, buffer 1 high. The controller writes each half's status
 * back with a 16-bit store, so software treats the word as two 16-bit registers (RP2350 datasheet 12.7.3.7.1, its
 * Note): a pair is armed by one 32-bit store only from idle; a re-arm is a 16-bit store of udc_dbuf_half().
 */
#ifndef RP2350_UDC_DBUF_H
#define RP2350_UDC_DBUF_H

#ifdef __KERNEL__
#include <linux/types.h>
typedef u16 udc_dbuf_u16;
typedef u32 udc_dbuf_u32;
#else
#include <stdint.h>
typedef uint16_t udc_dbuf_u16;
typedef uint32_t udc_dbuf_u32;
#endif

/* The device's DPRAM: each bulk endpoint a 128-byte pair (buffer 1 at +64), the interrupt endpoint's one buffer. */
#define UDC_DBUF_IN_OFF		0x180u
#define UDC_DBUF_INT_OFF	0x200u
#define UDC_DBUF_OUT_OFF	0x240u
#define UDC_DBUF_HALF_BYTES	64u
#define UDC_DBUF_END		(UDC_DBUF_OUT_OFF + 2u * UDC_DBUF_HALF_BYTES)

/* One half's bits (the lower half's layout; buffer 1's is the same shifted by 16). */
#define UDC_DBUF_FULL		0x8000u
#define UDC_DBUF_LAST		0x4000u
#define UDC_DBUF_DATA1		0x2000u
#define UDC_DBUF_SEL_RESET	0x1000u		/* the lower half's only: the selector back to buffer 0 */
#define UDC_DBUF_AVAIL		0x0400u
#define UDC_DBUF_LEN_MASK	0x03ffu

/* One half: len (<= 64) | AVAILABLE | LAST, DATA1 when pid, FULL when full (an IN buffer the CPU has filled). */
static inline udc_dbuf_u16 udc_dbuf_half(unsigned int len, unsigned int pid, unsigned int full)
{
	unsigned int h = (len & UDC_DBUF_LEN_MASK) | UDC_DBUF_AVAIL | UDC_DBUF_LAST;

	if (pid)
		h |= UDC_DBUF_DATA1;
	if (full)
		h |= UDC_DBUF_FULL;
	return (udc_dbuf_u16)h;
}

/*
 * The whole word: buffer 0's half low with pid0, buffer 1's high with the other PID; halves 1 arms buffer 0 only.
 * fresh (an arm from idle) resets the selector so the controller starts at buffer 0. An IN half is FULL.
 */
static inline udc_dbuf_u32 udc_dbuf_ctrl(unsigned int len0, unsigned int len1, unsigned int pid0,
					 unsigned int is_in, unsigned int halves, unsigned int fresh)
{
	udc_dbuf_u32 w = udc_dbuf_half(len0, pid0, is_in);

	if (fresh)
		w |= UDC_DBUF_SEL_RESET;
	if (halves > 1)
		w |= (udc_dbuf_u32)udc_dbuf_half(len1, !pid0, is_in) << 16;
	return w;
}

/* The half to handle for an endpoint's BUFF_STATUS bit: that bit of BUFF_CPU_SHOULD_HANDLE (0x5c). */
static inline unsigned int udc_dbuf_which(udc_dbuf_u32 should_handle, unsigned int bit)
{
	return (should_handle >> bit) & 1u;
}

/* A half's received length. */
static inline unsigned int udc_dbuf_len(udc_dbuf_u32 ctrl, unsigned int which)
{
	return (ctrl >> (which ? 16 : 0)) & UDC_DBUF_LEN_MASK;
}

/*
 * The re-arm switch (dev): /proc/fjudc's "rearm=" line. half16 re-arms each half alone by a 16-bit store (the
 * design); word32 arms both halves only from idle, by one 32-bit store with the selector's reset (TinyUSB's
 * shape). Both are hypotheses until the bench measures their floors and ceilings.
 */
#define UDC_REARM_HALF16	0
#define UDC_REARM_WORD32	1

static inline const char *udc_rearm_name(int mode)
{
	return mode == UDC_REARM_WORD32 ? "word32" : "half16";
}

/* "rearm=half16" or "rearm=word32", one trailing newline allowed: the mode, else -1. */
static inline int udc_rearm_parse(const char *s, unsigned long n)
{
	static const char key[] = "rearm=";
	unsigned long i;
	int mode;

	if (n && s[n - 1] == '\n')
		n--;
	if (n != sizeof(key) - 1 + 6)
		return -1;
	for (i = 0; i < sizeof(key) - 1; i++)
		if (s[i] != key[i])
			return -1;
	s += sizeof(key) - 1;
	for (mode = UDC_REARM_HALF16; mode <= UDC_REARM_WORD32; mode++) {
		const char *name = udc_rearm_name(mode);

		for (i = 0; i < 6 && s[i] == name[i]; i++)
			;
		if (i == 6)
			return mode;
	}
	return -1;
}

#endif /* RP2350_UDC_DBUF_H */
