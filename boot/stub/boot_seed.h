/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define P2NUX_BOOT_SEED_BYTES 32u

/* What happened, for the log. Never the seed. */
struct p2nux_boot_seed_report {
    uint32_t collections; /* 192-bit TRNG collections that passed */
    uint32_t retries;     /* collections restarted after a Von Neumann or CRNGT error */
    uint32_t isr_errors;  /* RNG_ISR error bits seen, ORed */
    uint32_t us;          /* whole run */
    bool sha_selftest;    /* the seed's two-block SHA-256 path hashed a public 96-byte vector correctly */
    const char *fail;     /* NULL on success */
};

/*
 * Boot entropy for Linux's rng-seed: four health-tested 192-bit TRNG collections (768 bits), condensed by
 * the SHA-256 block into 32 bytes, which Linux credits as 256 bits. Three raw bits per credited bit is a
 * design ratio, not a measured entropy estimate for the TRNG.
 * Returns false, with seed cleared, on any failure: the caller then passes no seed at all.
 */
bool p2nux_boot_seed(uint8_t seed[P2NUX_BOOT_SEED_BYTES], struct p2nux_boot_seed_report *report);
