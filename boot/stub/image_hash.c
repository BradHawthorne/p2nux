// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The SHA-256 of the Image slot in flash - its length word and the Image, the bytes of Image.flash - the hash
 * its pin records (kernel/identities/<profile>.json, expect.image_flash_sha256). Every boot measures it into the
 * DTB for the kernel to report (jump_kernel.c), and a fault record names the build that faulted by
 * it. Whole words in memory order through the block's byte swap (sha256_block.c), standard padding, one pass.
 * The slot is checked as the loader checks it (flash_image.c), so the words hashed are the ones the stub
 * copied.
 */
#include "image_hash.h"

#include "sha256_block.h"

#define HASH_US         1000000u   /* 2.1 MB in well under 200 ms; a stuck block must not hold the boot */

/* A slot - a length word and its payload - within [min, max], whole words; the Image's and the
 * userland's are measured the same way. `flags` are the length word's bits that are not the length (the Image's
 * P2NUX_IMAGE_IN_PLACE); they are hashed with the rest of the word. */
bool p2nux_slot_sha256(const uint32_t *slot, uint32_t min, uint32_t max, uint32_t flags, uint32_t *nbytes,
                       uint8_t out[32]) {
    uint32_t sum[8];
    *nbytes = slot[0] & ~flags;
    if (*nbytes < min || *nbytes > max || *nbytes % 4u)
        return false;
    /* The message is whole words: the length word and the Image. Then 0x80, zeros, and the bit length
     * big-endian in the last two words - each word is hashed in memory order, so they go in swapped. */
    uint32_t words = 1u + *nbytes / 4u;
    uint32_t total = (words + 1u + 2u + 15u) & ~15u;
    uint64_t bits = (uint64_t)words * 32u;
    p2nux_sha_start(HASH_US);
    for (uint32_t i = 0; i < total; i++) {
        uint32_t w = i < words ? slot[i]
                   : i == words ? 0x00000080u
                   : i == total - 2u ? __builtin_bswap32((uint32_t)(bits >> 32))
                   : i == total - 1u ? __builtin_bswap32((uint32_t)bits)
                   : 0u;
        if (!p2nux_sha_put(w)) {
            p2nux_sha_sum(sum);
            return false;
        }
    }
    if (!p2nux_sha_sum(sum))
        return false;
    for (unsigned i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(sum[i] >> 24);
        out[4 * i + 1] = (uint8_t)(sum[i] >> 16);
        out[4 * i + 2] = (uint8_t)(sum[i] >> 8);
        out[4 * i + 3] = (uint8_t)sum[i];
    }
    return true;
}

bool p2nux_image_sha256(const uint32_t *slot, uint32_t *nbytes, uint8_t out[32]) {
    return p2nux_slot_sha256(slot, P2NUX_IMAGE_MIN, P2NUX_IMAGE_MAX, P2NUX_IMAGE_IN_PLACE, nbytes, out);
}
