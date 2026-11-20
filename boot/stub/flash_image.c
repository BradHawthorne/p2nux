// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * Load real Linux Image: flash XIP 0x10100000 → PSRAM 0x11008000 (boot_map.h).
 * Does not jump — instrument only until mach/earlycon exist.
 */
#include "flash_image.h"
#include "boot_map.h"
#include "psram.h"

#include <stdio.h>
#include "cdc_log.h"
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"

bool p2nux_flash_image_load(uint32_t *out_bytes, uint32_t *out_word0, uint32_t *out_entry) {
    const uint32_t *src = (const uint32_t *)(uintptr_t)P2NUX_FLASH_IMAGE_ADDR;
    uint32_t w0 = src[0];
    uint32_t w1 = src[1];
    bool in_place = (w0 & P2NUX_IMAGE_IN_PLACE) != 0u;

    /* Empty flash is typically 0xffffffff — treat as missing. */
    if (w0 == 0xffffffffu && w1 == 0xffffffffu) {
        p2log("flash_image=MISSING slot=0x%08lx (all FF)\r\n",
               (unsigned long)P2NUX_FLASH_IMAGE_ADDR);
        if (out_bytes) *out_bytes = 0;
        if (out_word0) *out_word0 = w0;
        return false;
    }

    /*
     * Uncompressed ARM Image has no simple magic; we require the host script
     * to write a 4-byte little-endian length prefix before the Image, OR we
     * copy a fixed known size from captures. For this spike: length prefix.
     * Layout at flash slot: [u32 nbytes][Image bytes...]
     */
    uint32_t nbytes = w0 & ~P2NUX_IMAGE_IN_PLACE;
    if (nbytes < P2NUX_IMAGE_MIN || nbytes > P2NUX_IMAGE_MAX || (nbytes % 4u) != 0u) {
        p2log("flash_image=BAD_LEN len=0x%08lx word1=0x%08lx\r\n",
               (unsigned long)w0, (unsigned long)w1);
        if (out_bytes) *out_bytes = nbytes;
        if (out_word0) *out_word0 = w0;
        return false;
    }

    /*
     * An XIP kernel is linked at the slot's payload and runs where it is stored. Nothing is copied or
     * read back: its text is fetched through the XIP cache from the flash, as the hash over the slot reads it.
     */
    if (in_place) {
        p2log("flash_image=in_place len=%lu entry=0x%08lx\r\n",
              (unsigned long)nbytes, (unsigned long)P2NUX_IMAGE_XIP_ENTRY);
        if (out_bytes) *out_bytes = nbytes;
        if (out_word0) *out_word0 = w1;
        if (out_entry) *out_entry = P2NUX_IMAGE_XIP_ENTRY;
        return true;
    }

    const uint8_t *payload = (const uint8_t *)(src + 1);
    uint8_t *dst = (uint8_t *)(uintptr_t)P2NUX_KERNEL_PSRAM;
    p2log("flash_image=copy len=%lu flash=0x%08lx -> psram=0x%08lx\r\n",
           (unsigned long)nbytes,
           (unsigned long)P2NUX_FLASH_IMAGE_ADDR,
           (unsigned long)P2NUX_KERNEL_PSRAM);
    p2log_flush();

    psram_blit_words(dst, payload, nbytes);
    xip_cache_clean_all();
    __dsb();
    __isb();

    /* Verify via uncached window */
    const volatile uint32_t *unc =
        (const volatile uint32_t *)(uintptr_t)(0x15000000u + (P2NUX_KERNEL_PSRAM - P2NUX_PHYS_OFFSET));
    uint32_t got0 = unc[0];
    uint32_t exp0 = ((const uint32_t *)payload)[0];
    bool ok = (got0 == exp0);
    const uint32_t *expected = (const uint32_t *)payload;
    for (uint32_t i = 0; ok && i < nbytes / 4u; ++i) {
        uint32_t got = unc[i];
        if (got != expected[i]) {
            p2log("flash_image=FAIL word=%lu got=0x%08lx expected=0x%08lx\r\n",
                  (unsigned long)i, (unsigned long)got, (unsigned long)expected[i]);
            ok = false;
        }
    }
    if (ok)
        p2log("flash_image=verified words=%lu\r\n", (unsigned long)(nbytes / 4u));
    p2log("flash_image=%s psram_word0=0x%08lx expect=0x%08lx\r\n",
           ok ? "ok" : "FAIL",
           (unsigned long)got0,
           (unsigned long)exp0);

    if (out_bytes) *out_bytes = nbytes;
    if (out_word0) *out_word0 = got0;
    if (out_entry) *out_entry = P2NUX_KERNEL_PSRAM;
    return ok;
}

/*
 * The userland's slot (P2NUX_FLASH_INITRD_ADDR: a length word and a cpio), loaded as the Image is - the
 * length checked, the words copied into PSRAM and every one read back through the uncached window - to the top of
 * PSRAM, page-aligned, where Linux reserves it before its first allocation. An erased slot (all ones) is no initrd,
 * not a failure: *out_bytes is 0 and the kernel boots with none. A slot that is neither is refused: a bad length, or
 * a cpio that would come within P2NUX_KERNEL_GAP of the Image's end.
 */
bool p2nux_flash_initrd_load(uint32_t image_bytes, uint32_t *out_addr, uint32_t *out_bytes) {
    const uint32_t *src = (const uint32_t *)(uintptr_t)P2NUX_FLASH_INITRD_ADDR;
    uint32_t nbytes = src[0];

    *out_addr = 0;
    *out_bytes = 0;
    if (nbytes == 0xffffffffu && src[1] == 0xffffffffu) {
        p2log("flash_initrd=none slot=0x%08lx (all FF)\r\n", (unsigned long)P2NUX_FLASH_INITRD_ADDR);
        return true;
    }
    if (nbytes < P2NUX_INITRD_MIN || nbytes > P2NUX_INITRD_MAX || (nbytes % 4u) != 0u) {
        p2log("flash_initrd=BAD_LEN len=0x%08lx\r\n", (unsigned long)nbytes);
        return false;
    }
    /*
     * A romfs image is the root, read in place through the kernel's MTD map of the slot - nothing is
     * copied and no initrd is named; the slot is measured as before (jump_kernel.c), and *out_addr 0 says so.
     */
    if (!memcmp((const void *)(src + 1), "-rom1fs-", 8)) {
        p2log("flash_initrd=root romfs len=%lu in place\r\n", (unsigned long)nbytes);
        *out_bytes = nbytes;
        return true;
    }
    uint32_t top = P2NUX_PHYS_OFFSET + P2NUX_PSRAM_WINDOW;
    uint32_t dst_addr = (top - nbytes) & ~0xfffu;
    if (dst_addr < P2NUX_KERNEL_PSRAM + image_bytes + P2NUX_KERNEL_GAP) {
        p2log("flash_initrd=TOO_BIG len=%lu image=%lu\r\n", (unsigned long)nbytes, (unsigned long)image_bytes);
        return false;
    }
    const uint32_t *payload = src + 1;
    p2log("flash_initrd=copy len=%lu flash=0x%08lx -> psram=0x%08lx\r\n", (unsigned long)nbytes,
          (unsigned long)P2NUX_FLASH_INITRD_ADDR, (unsigned long)dst_addr);
    p2log_flush();
    psram_blit_words((uint8_t *)(uintptr_t)dst_addr, (const uint8_t *)payload, nbytes);
    xip_cache_clean_all();
    __dsb();
    __isb();
    const volatile uint32_t *unc =
        (const volatile uint32_t *)(uintptr_t)(0x15000000u + (dst_addr - P2NUX_PHYS_OFFSET));
    for (uint32_t i = 0; i < nbytes / 4u; ++i) {
        if (unc[i] != payload[i]) {
            p2log("flash_initrd=FAIL word=%lu got=0x%08lx expected=0x%08lx\r\n", (unsigned long)i,
                  (unsigned long)unc[i], (unsigned long)payload[i]);
            return false;
        }
    }
    p2log("flash_initrd=verified words=%lu\r\n", (unsigned long)(nbytes / 4u));
    *out_addr = dst_addr;
    *out_bytes = nbytes;
    return true;
}
