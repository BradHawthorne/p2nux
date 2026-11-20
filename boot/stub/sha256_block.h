/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/*
 * The RP2350's SHA-256 block, one driver for the stub's two hashes: the boot seed's condensation (boot_seed.c) and
 * the Image slot's measurement (image_hash.c). A message is whole words, each hashed in memory order through the
 * block's byte swap; the caller pads it. p2nux_sha_start takes the block out of reset and starts a message, with a
 * deadline for the whole of it; p2nux_sha_put feeds one word; p2nux_sha_sum reads the digest's eight words and puts
 * the block back into reset, which clears SUM - so a secret digest (the seed's) never outlives its reading. False
 * when the deadline passes.
 */
void p2nux_sha_start(uint32_t timeout_us);
bool p2nux_sha_put(uint32_t word);
bool p2nux_sha_sum(uint32_t sum[8]);
