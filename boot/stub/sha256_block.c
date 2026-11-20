// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The RP2350's SHA-256 block (sha256_block.h), owned from its register definitions; no SDK hash library. Until
 * the boot was measured, the boot seed and the fault report's Image hash each had a copy of this, the second in debug builds
 * only; the measured boot runs in every build, so the two are one.
 */
#include "sha256_block.h"

#include "hardware/resets.h"
#include "hardware/structs/sha256.h"
#include "hardware/timer.h"

#define CSR_START       (1u << 0)
#define CSR_WDATA_RDY   (1u << 1)
#define CSR_SUM_VLD     (1u << 2)
#define CSR_BSWAP       (1u << 12)

static uint64_t until;

static bool wait_for(uint32_t flag) {
    while (!(sha256_hw->csr & flag))
        if (time_us_64() > until)
            return false;
    return true;
}

void p2nux_sha_start(uint32_t timeout_us) {
    reset_unreset_block_num_wait_blocking(RESET_SHA256);
    until = time_us_64() + timeout_us;
    sha256_hw->csr = CSR_BSWAP | CSR_START;
}

bool p2nux_sha_put(uint32_t word) {
    if (!wait_for(CSR_WDATA_RDY))
        return false;
    sha256_hw->wdata = word;
    return true;
}

bool p2nux_sha_sum(uint32_t sum[8]) {
    bool ok = wait_for(CSR_SUM_VLD);

    for (unsigned i = 0; ok && i < 8; i++)
        sum[i] = sha256_hw->sum[i];
    reset_block_num(RESET_SHA256);
    return ok;
}
