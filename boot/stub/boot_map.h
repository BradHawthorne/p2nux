/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdint.h>

/* The Fruit Jam / RP2350B load map (the PSRAM window) */
#define P2NUX_PHYS_OFFSET      0x11000000u
/* The size the stub measured by address aliasing, left where Linux can report it (W0b-0).
 * 0x11000100 is the stub's existing FJOK beacon; this sits immediately after it, both below the
 * DTB at 0x11004000 and therefore outside anything Linux places. */
/* the TRNG's sample count for the seed's collections: the kernel driver's RP2350_TRNG_SAMPLE_CNT (K7 lap 2) */
#define P2NUX_TRNG_SAMPLE_CNT  1024u
#define P2NUX_PSRAM_BYTES_ADDR 0x11000104

#define P2NUX_DTB_PSRAM        0x11004000u
#define P2NUX_KERNEL_PSRAM     0x11008000u
#define P2NUX_FLASH_IMAGE_ADDR 0x10100000u /* XIP: u32 len + Image */
/* The slot's length word must be a whole number of words in these bounds: the loader (flash_image.c) copies
 * only such an Image, and the fault record's hash (image_hash.c) covers only such a slot. The upper bound is the
 * lesser of the two places the Image must fit: the slot, which runs to the end of the 16 MiB flash (the XIP window
 * ends at 0x11000000, where PSRAM's begins), and the PSRAM window from the kernel's address, which main.c has
 * measured whole before the copy (main.c asserts both sizes against the SDK's). */
#define P2NUX_FLASH_END        0x11000000u
#define P2NUX_PSRAM_WINDOW     (8u * 1024u * 1024u)
/* The userland has a slot of its own after the Image's, a length word and a cpio, so the Image's slot ends
 * where it begins: 8 MiB for the Image, 7 MiB for the userland, to the end of the flash. */
#define P2NUX_FLASH_INITRD_ADDR 0x10900000u
#define P2NUX_SLOT_ROOM        (P2NUX_FLASH_INITRD_ADDR - P2NUX_FLASH_IMAGE_ADDR - 4u)
#define P2NUX_PSRAM_ROOM       (P2NUX_PHYS_OFFSET + P2NUX_PSRAM_WINDOW - P2NUX_KERNEL_PSRAM)
#define P2NUX_IMAGE_MIN        64u
#define P2NUX_IMAGE_MAX        (P2NUX_SLOT_ROOM < P2NUX_PSRAM_ROOM ? P2NUX_SLOT_ROOM : P2NUX_PSRAM_ROOM)
/* The length word's top bit says the Image is read in place - an XIP kernel linked at the slot's
 * payload (CONFIG_XIP_PHYS_ADDR 0x10100004) - so nothing is copied and the stub jumps into the slot. A length
 * never reaches it (the slot is 8 MiB); the bit is part of the slot's bytes, so Image.flash's hash covers it. */
#define P2NUX_IMAGE_IN_PLACE   0x80000000u
#define P2NUX_IMAGE_XIP_ENTRY  (P2NUX_FLASH_IMAGE_ADDR + 4u)
/* The userland's slot: a newc cpio is at least its trailer, 124 bytes, padded to words; at most the slot. It is copied
 * to the top of PSRAM, page-aligned, and must leave the kernel room above its Image: P2NUX_KERNEL_GAP is the room left
 * for the kernel's data, bss and early memory, which Linux lays down after the Image before it reserves the initrd. */
#define P2NUX_INITRD_ROOM      (P2NUX_FLASH_END - P2NUX_FLASH_INITRD_ADDR - 4u)
#define P2NUX_INITRD_MIN       124u
#define P2NUX_INITRD_MAX       P2NUX_INITRD_ROOM
#define P2NUX_KERNEL_GAP       (1024u * 1024u)
/* What a kernel fault leaves in SRAM for the dev stub's report: the recorder's stack record and pstore's
 * ramoops console zone, where the kernel mirrors its console. The kernel declares the same in
 * asm/rp2350_fault_record.h and its device tree's ramoops node; tools/fruitjam-resource-map.py checks the pairs and
 * keeps every other SRAM user off both. The stub's own SRAM is the bottom 16 KiB and the scratch banks. */
#define P2NUX_FAULT_STACK_ADDR  0x2007ba00u
#define P2NUX_FAULT_STACK_BYTES 512u
#define P2NUX_FAULT_STACK_MAGIC 0xf17a57acu
#define P2NUX_RAMOOPS_ADDR      0x2007bc00u
#define P2NUX_RAMOOPS_BYTES     0x400u
