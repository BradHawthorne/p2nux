/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The Fruit Jam's 8 MiB PSRAM (an APS6404L on the QMI's chip select 1, GPIO 47): its bring-up, its measured size,
 * and a word copy into it. The register words are psram_qmi.h's.
 *
 * Three rules for whoever uses it:
 *   - call psram_init() after the system clock is final: its divisor and delays are computed from the clock at
 *     the call and never revisited, so a later change of clock moves the PSRAM's clock with it;
 *   - check or verify PSRAM through PSRAM_NOCACHE_BASE: through the cached window the cache can answer a read
 *     with no part fitted;
 *   - write it by words or larger: the XIP cache is write-back and write-allocate, so each byte store to a line
 *     not in the cache costs a line fill and a write-back.
 */
#ifndef PSRAM_H
#define PSRAM_H

#include <stdint.h>
#include "pico/stdlib.h"

#define PSRAM_CS_PIN        47u
#define PSRAM_BASE          0x11000000u
#define PSRAM_NOCACHE_BASE  (PSRAM_BASE + 0x04000000u)   /* the same memory, past the XIP cache */
#define PSRAM_WINDOW_BYTES  (8u << 20)                   /* what chip select 1 addresses */

/*
 * Bring up PSRAM on chip select 1. Returns 0, or 1 or 2 when the QMI never went idle (before or after the
 * command that enters quad mode): then nothing in the PSRAM window may be touched. RAM-resident, since it
 * reconfigures the QMI that flash is read through.
 */
int psram_init(uint cs_pin);

/* The part's size in bytes, measured through the uncached window; 0 if nothing holds a value. After psram_init(). */
uint32_t psram_measure_bytes(void);

/* Copy `bytes` (a multiple of 4; both pointers word-aligned) into PSRAM by word stores. */
void psram_blit_words(void *dst, const void *src, uint32_t bytes);

#endif /* PSRAM_H */
