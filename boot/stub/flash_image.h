/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Copy Image from flash XIP slot to PSRAM kernel address (boot_map.h), or - its length word's P2NUX_IMAGE_IN_PLACE
 * set - leave it where it is; *out_entry is where the kernel starts either way. */
bool p2nux_flash_image_load(uint32_t *out_bytes, uint32_t *out_word0, uint32_t *out_entry);
/* The userland slot to the top of PSRAM; true with *out_bytes 0 when the slot is erased */
bool p2nux_flash_initrd_load(uint32_t image_bytes, uint32_t *out_addr, uint32_t *out_bytes);
