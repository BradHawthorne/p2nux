// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Optional debug-only consumer; normal stub does not compile this file. */
#include "fault_capture.h"
#include <string.h>
#include "boot_map.h"
#include "cdc_log.h"
#include "image_hash.h"
#include "hardware/structs/watchdog.h"

static struct p2nux_fault_record saved;

uint32_t *p2nux_fault_stack = (uint32_t *)(uintptr_t)P2NUX_FAULT_STACK_ADDR;
const uint8_t *p2nux_fault_console = (const uint8_t *)(uintptr_t)P2NUX_RAMOOPS_ADDR;

#define STACK_HEADER_WORDS 8u
#define STACK_WORDS (P2NUX_FAULT_STACK_BYTES / 4u - STACK_HEADER_WORDS)
#define RAMOOPS_SIG 0x43474244u /* "DBGC": a console zone's (fs/pstore/ram_core.c, PERSISTENT_RAM_SIG xor 0) */
#define RAMOOPS_HEADER 12u      /* sig, start, size; then the text */

/* The faulting stack's words, when the record is whole and is this fault's; consumed once reported. */
static void report_stack(void) {
    uint32_t *r = p2nux_fault_stack;
    if (r[0] != P2NUX_FAULT_STACK_MAGIC) {
        p2log("fault stack=none\r\n");
        return;
    }
    uint32_t n = r[2], sum = 0;
    if (r[3] != saved.marker || n < 8u || n > STACK_WORDS) {
        p2log("fault stack=unpaired marker=%08lx words=%lu\r\n", (unsigned long)r[3], (unsigned long)n);
        r[0] = 0;
        return;
    }
    for (uint32_t i = 0; i < n; ++i)
        sum += r[STACK_HEADER_WORDS + i];
    if (sum != r[4]) {
        p2log("fault stack=damaged sum=%08lx recorded=%08lx\r\n", (unsigned long)sum, (unsigned long)r[4]);
        r[0] = 0;
        return;
    }
    p2log("fault stack sp=%08lx words=%lu\r\n", (unsigned long)r[1], (unsigned long)n);
    for (uint32_t i = 0; i < n; i += 8u) {
        p2log("fault stack %08lx:", (unsigned long)(r[1] + 4u * i));
        for (uint32_t j = i; j < n && j < i + 8u; ++j)
            p2log(" %08lx", (unsigned long)r[STACK_HEADER_WORDS + j]);
        p2log("\r\n");
    }
    r[0] = 0;
}

/* The console's last lines, in the order pstore wrote them: data[start..size) then data[0..start) (its own
 * persistent_ram_save_old), a line at a time; what is not printable shows as a dot. */
static void report_console(void) {
    const uint8_t *z = p2nux_fault_console;
    uint32_t sig, start, size;
    memcpy(&sig, z, 4);
    memcpy(&start, z + 4, 4);
    memcpy(&size, z + 8, 4);
    if (sig != RAMOOPS_SIG || size > P2NUX_RAMOOPS_BYTES - RAMOOPS_HEADER || start > size) {
        p2log("fault log=none\r\n");
        return;
    }
    p2log("fault log bytes=%lu\r\n", (unsigned long)size);
    char line[100];
    unsigned len = 0;
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t at = start + i < size ? start + i : start + i - size;
        char c = (char)z[RAMOOPS_HEADER + at];
        if (c == '\n' || len == sizeof(line) - 1u) {
            line[len] = 0;
            p2log("fault log | %s\r\n", line);
            len = 0;
            if (c == '\n')
                continue;
        }
        line[len++] = c >= 32 && c < 127 ? c : '.';
    }
    if (len) {
        line[len] = 0;
        p2log("fault log | %s\r\n", line);
    }
}

bool p2nux_fault_decode(const uint32_t words[8], uint32_t reason,
                         struct p2nux_fault_record *record) {
    if (!(reason & 3u) || (words[4] & P2NUX_FAULT_MAGIC_MASK) != P2NUX_FAULT_MAGIC)
        return false;
    *record = (struct p2nux_fault_record){
        words[0], words[1], words[2], words[3], words[4], words[5], words[6], words[7]
    };
    return true;
}

bool p2nux_fault_capture(void) {
    uint32_t words[8];
    for (unsigned i = 0; i < 8; ++i)
        words[i] = watchdog_hw->scratch[i];
    if (!p2nux_fault_decode(words, watchdog_hw->reason, &saved))
        return false;
    /* The private copy is complete; prevent a later reset reporting it twice. */
    watchdog_hw->scratch[4] = 0;
    return true;
}

void p2nux_fault_report(void) {
    p2log("fault=CAPTURED ipsr=%lu frame=%s flags=%04lx\r\n",
          (unsigned long)(saved.marker & 0x1ffu),
          saved.marker & P2NUX_FAULT_FRAME_VALID ? "valid" : "unavailable",
          (unsigned long)(saved.marker & 0xfe00u));
    p2log("fault pc=%08lx lr=%08lx sp=%08lx xpsr=%08lx\r\n",
          (unsigned long)saved.pc, (unsigned long)saved.lr,
          (unsigned long)saved.sp, (unsigned long)saved.xpsr);
    /* The kernel's recorder keeps the touched address in HFSR's word for a MemManage (4) or BusFault (5)
     * whose CFSR says it is valid (MMARVALID 0x80, BFARVALID 0x8000); HFSR itself otherwise. */
    unsigned ipsr = saved.marker & 0x1ffu;
    bool far = (ipsr == 4u && (saved.cfsr & 0x80u)) || (ipsr == 5u && (saved.cfsr & 0x8000u));
    p2log("fault exc_return=%08lx cfsr=%08lx %s=%08lx marker=%08lx\r\n",
          (unsigned long)saved.exc_return, (unsigned long)saved.cfsr, far ? "far" : "hfsr",
          (unsigned long)saved.hfsr, (unsigned long)saved.marker);
    report_stack();
    report_console();
    /* The build that faulted: the Image slot's hash is the pin's image_flash_sha256 (flash is not written
     * between the fault and this report). */
    uint8_t digest[32];
    uint32_t nbytes;
    if (p2nux_image_sha256((const uint32_t *)(uintptr_t)P2NUX_FLASH_IMAGE_ADDR, &nbytes, digest)) {
        char hex[65];
        for (unsigned i = 0; i < 32; ++i) {
            hex[2 * i] = "0123456789abcdef"[digest[i] >> 4];
            hex[2 * i + 1] = "0123456789abcdef"[digest[i] & 15u];
        }
        hex[64] = 0;
        p2log("fault image=%s len=%lu\r\n", hex, (unsigned long)nbytes);
    } else {
        p2log("fault image=unavailable len=%lu\r\n", (unsigned long)nbytes);
    }
    p2log("fault=HOLD kernel handoff blocked; debug record consumed\r\n");
    p2log_flush();
}
