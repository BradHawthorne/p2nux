// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * Bootwrapper-shaped jump: r0=0, r1=-1, r2=DTB, pc=Image|1.
 *
 * Kernel handoff: dump VTOR/MSP/PRIMASK/FAULTMASK on UART0 + CDC *before*
 * quiesce/branch so silence after jump is debuggable.
 */
#include "jump_kernel.h"
#include "boot_map.h"
#include "boot_seed.h"
#include "image_hash.h"
#include "psram.h"
#include "fruitjam_minimal_dtb.h"

#include <stdio.h>
#include "cdc_log.h"
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/uart.h"
#include "hardware/xip_cache.h"
#include "hardware/structs/clocks.h"
#include "hardware/structs/ticks.h"
#include "irqs_quiesce.h"

#define P2NUX_EARLY_UART uart0

/*
 * Write "rng-seed" into the embedded DTB's NOP'd slot, only when the TRNG collections and the SHA-256
 * condensation succeed; otherwise the DTB goes to Linux with no seed property. The log names the outcome,
 * never the bytes.
 */
static void seed_into_dtb(uint8_t *dtb) {
    uint8_t seed[P2NUX_BOOT_SEED_BYTES];
    struct p2nux_boot_seed_report r;
    const char *status;
    bool ok;
#if defined(P2NUX_BOOT_SEED_FAIL_TEST)
    memset(&r, 0, sizeof(r));
    r.fail = "forced";
    ok = false;
    status = "none";
#elif defined(P2NUX_BOOT_SEED_DTB_FAIL_TEST)
    /* Public bytes c0..df, never a real seed: the handoff failure path must not print them. */
    memset(&r, 0, sizeof(r));
    r.fail = "synthetic";
    for (unsigned i = 0; i < sizeof(seed); ++i)
        seed[i] = (uint8_t)(0xc0u + i);
    ok = true;
    status = "test";
#else
    ok = p2nux_boot_seed(seed, &r);
    status = ok ? "ok" : "none";
#endif
    if (ok) {
        const uint32_t head[3] = {__builtin_bswap32(3u), __builtin_bswap32(P2NUX_BOOT_SEED_BYTES),
                                  __builtin_bswap32(fruitjam_minimal_dtb_seed_nameoff)};
        memcpy(dtb + fruitjam_minimal_dtb_seed_prop, head, sizeof(head));
        memcpy(dtb + fruitjam_minimal_dtb_seed_prop + sizeof(head), seed, sizeof(seed));
    }
    {
        volatile uint8_t *v = seed;
        for (unsigned i = 0; i < sizeof(seed); ++i)
            v[i] = 0;
    }
    p2log("seed=%s why=%s collections=%lu retries=%lu isr_errors=0x%lx sha_selftest=%d us=%lu\r\n",
          status, r.fail ? r.fail : "-", (unsigned long)r.collections, (unsigned long)r.retries,
          (unsigned long)r.isr_errors, r.sha_selftest, (unsigned long)r.us);
}

/*
 * The Image slot measured at every boot - its length word and the Image, the bytes of Image.flash - by
 * the SHA-256 block, and the digest written over the zeros of /chosen's "p2nux,image-sha256" for the kernel to
 * report. A slot the hash cannot cover (a length outside the loader's bounds, a stuck block) leaves the zeros: the
 * kernel then says it booted unmeasured. The log names the digest, which is public: it is the pin's.
 */
static void measure_into_dtb(uint8_t *dtb) {
    uint8_t digest[32];
    uint32_t nbytes;
    uint64_t t0 = time_us_64();
    bool ok = p2nux_image_sha256((const uint32_t *)(uintptr_t)P2NUX_FLASH_IMAGE_ADDR, &nbytes, digest);
    char hex[65];

    if (ok)
        memcpy(dtb + fruitjam_minimal_dtb_image_sha256, digest, sizeof(digest));
    for (unsigned i = 0; i < sizeof(digest); i++)
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    p2log("image=%s len=%lu us=%lu\r\n", ok ? hex : "unmeasured", (unsigned long)nbytes,
          (unsigned long)(time_us_64() - t0));
}

/*
 * The staged DTB failed to verify in PSRAM, and it may hold the seed: wipe the local copy, name only the
 * word index, and hold without jumping (the host recovers with picotool reboot -f -u). Whether the PSRAM
 * copy is gone is unknown, so nothing claims it.
 */
static void dtb_fail_hold(uint32_t *tmp, uint32_t words, uint32_t index) {
    volatile uint32_t *v = tmp;
    bool wiped = true;
    for (uint32_t i = 0; i < words; ++i)
        v[i] = 0;
    for (uint32_t i = 0; i < words; ++i)
        wiped = wiped && tmp[i] == 0;
    p2log("jump=FAIL dtb_word=%lu local_copy_wiped=%d\r\n", (unsigned long)index, wiped);
    p2log("jump=HOLD handoff blocked\r\n");
    p2log_flush();
    for (;;) {
        p2log_poll_reconnect_replay();
        sleep_ms(10);
    }
}

static void jump_line(const char *s) {
    p2log("%s", s);
    uart_puts(P2NUX_EARLY_UART, s);
}

static void jump_dump_core(uint32_t kernel) {
    uint32_t vtor = *(volatile uint32_t *)0xE000ED08u;
    uint32_t msp, psp, primask, faultmask, basepri;
    char buf[160];

    __asm volatile("mrs %0, msp" : "=r"(msp));
    __asm volatile("mrs %0, psp" : "=r"(psp));
    __asm volatile("mrs %0, primask" : "=r"(primask));
    __asm volatile("mrs %0, faultmask" : "=r"(faultmask));
    __asm volatile("mrs %0, basepri" : "=r"(basepri));

    snprintf(buf, sizeof(buf),
             "handoff VTOR=0x%08lx MSP=0x%08lx PSP=0x%08lx\r\n",
             (unsigned long)vtor, (unsigned long)msp, (unsigned long)psp);
    jump_line(buf);
    snprintf(buf, sizeof(buf),
             "handoff PRIMASK=%lu FAULTMASK=%lu BASEPRI=%lu\r\n",
             (unsigned long)primask, (unsigned long)faultmask,
             (unsigned long)basepri);
    jump_line(buf);
    snprintf(buf, sizeof(buf),
             "handoff Image=0x%08lx DTB=0x%08lx PHYS=0x%08lx\r\n",
             (unsigned long)kernel,
             (unsigned long)P2NUX_DTB_PSRAM,
             (unsigned long)P2NUX_PHYS_OFFSET);
    jump_line(buf);
#ifdef P2NUX_FAULT_CAPTURE
    {
        uint32_t control;
        __asm volatile("mrs %0, control" : "=r"(control));
        snprintf(buf, sizeof(buf), "handoff CONTROL=0x%08lx FPCCR=0x%08lx\r\n",
                 (unsigned long)control,
                 (unsigned long)*(const volatile uint32_t *)0xe000ef34u);
        jump_line(buf);
    }
#endif
    snprintf(buf, sizeof(buf),
             "handoff REF selected=0x%lx div=0x%lx PROC0 ctrl=%lu cycles=%lu TIMER0 ctrl=%lu cycles=%lu\r\n",
             (unsigned long)clocks_hw->clk[clk_ref].selected,
             (unsigned long)clocks_hw->clk[clk_ref].div,
             (unsigned long)ticks_hw->ticks[TICK_PROC0].ctrl,
             (unsigned long)ticks_hw->ticks[TICK_PROC0].cycles,
             (unsigned long)ticks_hw->ticks[TICK_TIMER0].ctrl,
             (unsigned long)ticks_hw->ticks[TICK_TIMER0].cycles);
    jump_line(buf);
}


/* Clear FP context before Linux handoff (Fruit Jam M33).
 * Measured: kernel saw exc_ret=0xffffffed (FType clear = FP-extended frame)
 * while entry-header builds basic 8-word frames → argv/SP skew.
 * Always log CONTROL + FPCCR before/after so CDC capture keeps both lines
 * even if COM departs right after Image handoff. */
static void p2nux_clear_fp_before_handoff(void)
{
    uint32_t control_before, control_after, fpccr_before, fpccr_after;
    char buf[160];
    volatile uint32_t *fpccr = (volatile uint32_t *)0xe000ef34u;

    __asm volatile("mrs %0, control" : "=r"(control_before));
    fpccr_before = *fpccr;
    snprintf(buf, sizeof(buf),
             "fp_pre CONTROL=0x%08lx FPCCR=0x%08lx\r\n",
             (unsigned long)control_before, (unsigned long)fpccr_before);
    jump_line(buf);

    /* Clear FPCA (CONTROL bit 2). */
    {
        uint32_t c = control_before & ~(1u << 2);
        __asm volatile("msr control, %0" :: "r"(c) : "memory");
        __asm volatile("isb" ::: "memory");
    }

    /* Clear ASPEN/LSPEN if set (bits 31/30). Careful RMW per ARM. */
    {
        uint32_t v = *fpccr;
        if (v & 0xc0000000u) {
            *fpccr = v & ~0xc0000000u;
            __asm volatile("dsb" ::: "memory");
            __asm volatile("isb" ::: "memory");
        }
    }

    __asm volatile("mrs %0, control" : "=r"(control_after));
    fpccr_after = *fpccr;
    snprintf(buf, sizeof(buf),
             "fp_post CONTROL=0x%08lx FPCCR=0x%08lx\r\n",
             (unsigned long)control_after, (unsigned long)fpccr_after);
    jump_line(buf);
    p2log_flush();
}

/*
 * The userland slot measured as the Image's is, and - only when it holds a cpio - the two inert
 * properties given their values (big-endian cells) and pointed at their Linux names, "linux,initrd-start" and
 * "linux,initrd-end". With no cpio they stay vendor properties and the kernel boots with no initrd.
 */
static void initrd_into_dtb(uint8_t *dtb, uint32_t addr, uint32_t bytes) {
    uint8_t digest[32];
    uint32_t nbytes;
    char hex[65];

    if (!bytes) {
        p2log("initrd=none\r\n");
        return;
    }
    uint64_t t0 = time_us_64();
    bool ok = p2nux_slot_sha256((const uint32_t *)(uintptr_t)P2NUX_FLASH_INITRD_ADDR, P2NUX_INITRD_MIN,
                                P2NUX_INITRD_MAX, 0u, &nbytes, digest);
    if (ok)
        memcpy(dtb + fruitjam_minimal_dtb_initrd_sha256, digest, sizeof(digest));
    if (addr) {     /* a cpio placed in PSRAM is an initrd; a romfs read in place (addr 0) is the root */
        const uint32_t start_prop[] = {__builtin_bswap32(fruitjam_minimal_dtb_initrd_start_nameoff),
                                       __builtin_bswap32(addr)};
        const uint32_t end_prop[] = {__builtin_bswap32(fruitjam_minimal_dtb_initrd_end_nameoff),
                                     __builtin_bswap32(addr + bytes)};
        memcpy(dtb + fruitjam_minimal_dtb_initrd_start_prop + 8u, start_prop, sizeof(start_prop));
        memcpy(dtb + fruitjam_minimal_dtb_initrd_end_prop + 8u, end_prop, sizeof(end_prop));
    }
    for (unsigned i = 0; i < sizeof(digest); i++)
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    p2log("initrd=%s len=%lu at=0x%08lx us=%lu\r\n", ok ? hex : "unmeasured", (unsigned long)bytes,
          (unsigned long)addr, (unsigned long)(time_us_64() - t0));
}

static uint32_t stamps[P2NUX_PHASES];

void p2nux_stamp(enum p2nux_phase phase) {
    stamps[phase] = time_us_32();
}

/* The phases' times over /chosen's zero cells, big-endian as the device tree's cells are. */
static void timeline_into_dtb(uint8_t *dtb) {
    for (unsigned i = 0; i < P2NUX_PHASES; ++i) {
        uint32_t cell = __builtin_bswap32(stamps[i]);
        memcpy(dtb + fruitjam_minimal_dtb_boot_timeline + 4u * i, &cell, sizeof(cell));
    }
}

void p2nux_jump_kernel(uint32_t kernel, uint32_t initrd_addr, uint32_t initrd_bytes) {
    uint8_t *dtb = (uint8_t *)(uintptr_t)P2NUX_DTB_PSRAM;
    uint32_t n = fruitjam_minimal_dtb_len;
    uint32_t words = (n + 3u) / 4u;
    uint32_t tmp[1024]; /* 4 KiB: the DTB with the userland's map is past 2 KiB; 16 KiB lie below the kernel */
    if (words > (sizeof(tmp) / 4u)) {
        jump_line("jump=FAIL dtb_too_big\r\n");
        p2log_flush();
        for (;;) tight_loop_contents();
    }
    memset(tmp, 0, words * 4u);
    memcpy(tmp, fruitjam_minimal_dtb, n);
    seed_into_dtb((uint8_t *)tmp);
    p2nux_stamp(P2NUX_PHASE_SEED);
    measure_into_dtb((uint8_t *)tmp);
    initrd_into_dtb((uint8_t *)tmp, initrd_addr, initrd_bytes);
    p2nux_stamp(P2NUX_PHASE_MEASURED);
    p2nux_stamp(P2NUX_PHASE_DTB);
    timeline_into_dtb((uint8_t *)tmp);
    psram_blit_words(dtb, tmp, words * 4u);
#ifdef P2NUX_BOOT_SEED_DTB_FAIL_TEST
    /* Test only: change one byte inside the seed in PSRAM, so verification fails on a seed word. */
    dtb[fruitjam_minimal_dtb_seed_prop + 12u + 9u] ^= 0x01u;
#endif
    xip_cache_clean_all();
    __dsb();
    __isb();
    xip_cache_invalidate_all();
    __dsb();
    __isb();

    /* Check every transferred word through the uncached PSRAM alias. */
    const volatile uint32_t *unc = (const volatile uint32_t *)(uintptr_t)
        (0x15000000u + P2NUX_DTB_PSRAM - P2NUX_PHYS_OFFSET);
    for (uint32_t i = 0; i < words; ++i) {
        if (unc[i] != tmp[i])
            dtb_fail_hold(tmp, words, i);
    }
    p2log("dtb=verified bytes=%lu ptr=0x%08lx magic=0x%08lx\r\n",
          (unsigned long)n, (unsigned long)P2NUX_DTB_PSRAM,
          (unsigned long)unc[0]);
    {
        /* The seed now lives only in the PSRAM copy, which the kernel NOPs once it has read it. */
        volatile uint8_t *v = (volatile uint8_t *)tmp;
        for (uint32_t i = 0; i < words * 4u; ++i)
            v[i] = 0;
    }

    uint32_t entry = kernel | 1u;   /* PSRAM's copy, or the slot itself for a kernel read in place */
    {
        char buf[120];
        snprintf(buf, sizeof(buf),
                 "jumping kernel=0x%08lx dtb=0x%08lx (no return)\r\n",
                 (unsigned long)kernel,
                 (unsigned long)P2NUX_DTB_PSRAM);
        jump_line(buf);
    }
    jump_dump_core(kernel);
    /* FPCA clear + CONTROL/FPCCR log (always; not only fault-capture). */
    p2nux_clear_fp_before_handoff();
    p2log_flush();
    sleep_ms(80);

    /* Kill stub IRQs after handoff lines are out; drop USB pullup. */
    p2nux_irqs_quiesce();
    /* Let the host see disconnect before Linux UDC pulls up CDC. */
    busy_wait_ms(150);

    (void)save_and_disable_interrupts();

    __asm__ volatile(
        "mov r0, #0\n"
        "mov r1, %0\n"
        "mov r2, %1\n"
        "mov r3, %2\n"
        "bx  r3\n"
        :
        : "r"(0xffffffffu), "r"(P2NUX_DTB_PSRAM), "r"(entry)
        : "r0", "r1", "r2", "r3", "memory");
    __builtin_unreachable();
}
