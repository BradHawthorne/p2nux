/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "boot_map.h"

/* SHA-256 of the Image slot at `slot`: its length word and the Image, the bytes of Image.flash. False when the
 * length word is outside the loader's bounds (*nbytes is what it read) or the SHA-256 block timed out. */
bool p2nux_image_sha256(const uint32_t *slot, uint32_t *nbytes, uint8_t out[32]);
/* The same for any slot within [min, max] - the userland's - its length word and payload whole; `flags`
 * are the length word's bits that are not the length (0 for the userland's). */
bool p2nux_slot_sha256(const uint32_t *slot, uint32_t min, uint32_t max, uint32_t flags, uint32_t *nbytes,
                       uint8_t out[32]);
