// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Owned from the RP2350 register definitions (TRNG, SHA256, RESETS); no SDK random or hash library.
 *
 * TRNG: the ARM TrustZone ring-oscillator generator with its tests on (Von Neumann balancer, CRNGT,
 * autocorrelation) and its reset sampling rate. A collection counts only when RNG_ISR reports EHR_VALID
 * and no error; VN or CRNGT errors restart the collection a bounded number of times; an autocorrelation
 * error stops the generator until reset and fails the seed. A collection equal to the previous one fails.
 *
 * SHA-256: the 96 collected bytes go in as 24 words (the block's byte swap makes each word hash in
 * memory order) with standard padding to two blocks. The same function first hashes the public bytes
 * 00..5f and must give the known digest, so the self-test covers block chaining, padding and serialization.
 * Both blocks go back into reset afterwards, which clears EHR_DATA and SUM.
 */
#include "boot_seed.h"
#include "boot_map.h"

#include <string.h>
#include "hardware/resets.h"
#include "hardware/structs/trng.h"
#include "hardware/timer.h"
#include "sha256_block.h"

#define ISR_EHR_VALID   (1u << 0)
#define ISR_AUTOCORR    (1u << 1)
#define ISR_CRNGT       (1u << 2)
#define ISR_VN          (1u << 3)
#define ISR_ERRORS      (ISR_AUTOCORR | ISR_CRNGT | ISR_VN)

#define COLLECTIONS     4u
#define RETRIES_MAX     8u
#define COLLECT_US      2000000u
#define SHA_US          100000u

static void wipe(void *p, size_t n) {
    volatile uint8_t *v = p;
    while (n--)
        *v++ = 0;
}

/* Hash whole 16-word blocks, already padded (sha256_block.c: the digest read clears SUM). */
static bool sha_blocks(const uint32_t *words, unsigned n, uint32_t sum[8]) {
    bool ok = true;

    p2nux_sha_start(SHA_US);
    for (unsigned i = 0; ok && i < n; i++)
        ok = p2nux_sha_put(words[i]);
    return p2nux_sha_sum(sum) && ok;
}

/* 96 bytes as 24 words (each hashed in memory order), padded to two blocks: the seed's exact path. */
static bool sha_condense(const uint32_t msg[24], uint8_t out[32]) {
    uint32_t block[32] = {0}, sum[8];
    bool ok;
    memcpy(block, msg, 24 * sizeof(uint32_t));
    block[24] = 0x00000080u; /* 0x80, then zeros */
    block[31] = 0x00030000u; /* the bit length, 768, big-endian in the last eight bytes */
    ok = sha_blocks(block, 32, sum);
    for (unsigned i = 0; ok && i < 8; i++) {
        out[4 * i] = (uint8_t)(sum[i] >> 24);
        out[4 * i + 1] = (uint8_t)(sum[i] >> 16);
        out[4 * i + 2] = (uint8_t)(sum[i] >> 8);
        out[4 * i + 3] = (uint8_t)sum[i];
    }
    wipe(block, sizeof(block));
    wipe(sum, sizeof(sum));
    return ok;
}

/* The public bytes 00 01 .. 5f through sha_condense: SHA-256 08359b10..5a87dc (hashlib and OpenSSL). */
static bool sha_selftest(void) {
    static const uint8_t want[32] = {
        0x08, 0x35, 0x9b, 0x10, 0x8f, 0xa5, 0x67, 0xf5, 0xdc, 0xf3, 0x19, 0xfa, 0x34, 0x34, 0xda, 0x6a,
        0xbb, 0xc1, 0xd5, 0x95, 0xf4, 0x26, 0x37, 0x26, 0x66, 0x44, 0x7f, 0x09, 0xcc, 0x5a, 0x87, 0xdc};
    uint32_t msg[24] = {0};
    uint8_t digest[32];
    for (unsigned i = 0; i < 96; i++)
        msg[i / 4] |= (uint32_t)i << (8 * (i % 4));
    return sha_condense(msg, digest) && !memcmp(digest, want, sizeof(digest));
}

/* One 192-bit collection with the generator's tests passing. */
static bool trng_collect(uint32_t out[6], struct p2nux_boot_seed_report *r) {
    uint64_t until = time_us_64() + COLLECT_US;
    for (;;) {
        uint32_t isr = trng_hw->rng_isr;
        if (isr & ISR_ERRORS) {
            r->isr_errors |= isr & ISR_ERRORS;
            if ((isr & ISR_AUTOCORR) || ++r->retries > RETRIES_MAX)
                return false;
            trng_hw->rng_icr = isr;
            trng_hw->rst_bits_counter = 1;
            continue;
        }
        if (isr & ISR_EHR_VALID) {
            for (unsigned i = 0; i < 6; i++)
                out[i] = trng_hw->ehr_data[i];
            trng_hw->rng_icr = ISR_EHR_VALID;
            return true;
        }
        if (time_us_64() > until)
            return false;
    }
}

bool p2nux_boot_seed(uint8_t seed[P2NUX_BOOT_SEED_BYTES], struct p2nux_boot_seed_report *r) {
    uint32_t words[24] = {0}, prev[6] = {0};
    uint64_t t0 = time_us_64();
    bool ok = false;

    memset(r, 0, sizeof(*r));
    memset(seed, 0, P2NUX_BOOT_SEED_BYTES);
    reset_unreset_block_num_wait_blocking(RESET_SHA256);
    reset_unreset_block_num_wait_blocking(RESET_TRNG);

    r->sha_selftest = sha_selftest();
    if (!r->sha_selftest) {
        r->fail = "sha_selftest";
        goto out;
    }

    trng_hw->rnd_source_enable = 0;
    trng_hw->rng_imr = 0xf;           /* polled, no interrupt */
    trng_hw->trng_debug_control = 0;  /* every test on */
    trng_hw->sample_cnt1 = P2NUX_TRNG_SAMPLE_CNT;  /* not the reset 0xffff: 2.5 ms a collection (K7 lap 2) */
    trng_hw->rng_icr = 0xffffffffu;
    trng_hw->rst_bits_counter = 1;
    trng_hw->rnd_source_enable = 1;
    for (unsigned c = 0; c < COLLECTIONS; c++) {
        uint32_t *collection = words + 6 * c;
        if (!trng_collect(collection, r)) {
            r->fail = "trng";
            goto out;
        }
        if (c && !memcmp(collection, prev, sizeof(prev))) {
            r->fail = "trng_repeat";
            goto out;
        }
        memcpy(prev, collection, sizeof(prev));
        r->collections++;
    }
    trng_hw->rnd_source_enable = 0;

    if (!sha_condense(words, seed)) {
        r->fail = "sha";
        goto out;
    }
    ok = true;
out:
    if (!ok)
        wipe(seed, P2NUX_BOOT_SEED_BYTES);
    wipe(words, sizeof(words));
    wipe(prev, sizeof(prev));
    reset_block_num(RESET_TRNG);
    reset_block_num(RESET_SHA256);
    r->us = (uint32_t)(time_us_64() - t0);
    return ok;
}
