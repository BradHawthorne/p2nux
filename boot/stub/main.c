// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * p2nux M0 stub: the clocks, PSRAM, the Image from flash, the UART, then the jump to Linux - each stage's colour on the
 * NeoPixel, left lit where a stage stops. Nothing waits but what a stage needs.
 */
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "clocks_324.h"
#include "psram.h"
#include "flash_xip.h"
#include "flash_image.h"
#include "jump_kernel.h"
#include "uart_early.h"
#include "boot_map.h"
#include "cdc_log.h"
#include "neo_early.h"
#ifdef P2NUX_FAULT_CAPTURE
#include "fault_capture.h"
#endif
#ifdef P2NUX_WATCHDOG_BOOTSEL
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#endif
#if defined(P2NUX_SD_PROBE) || defined(P2NUX_SD_OWNED_PROBE)
#include "sd_probe.h"
#endif

/* boot_map.h bounds the Image by the flash and the PSRAM window: the sizes it takes are the board's and the probe's */
_Static_assert(P2NUX_FLASH_END - XIP_BASE == PICO_FLASH_SIZE_BYTES, "the slot ends where the board's flash does");
_Static_assert(P2NUX_PSRAM_WINDOW == PSRAM_WINDOW_BYTES, "the Image's PSRAM room is in the window measured whole");

static void sticky_rgb(const char *name, uint8_t r, uint8_t g, uint8_t b) {
    p2nux_neo_show_rgb(r, g, b);
    p2log("neo_sticky=%s rgb=%u,%u,%u\r\n", name, r, g, b);
    p2log_flush();
}

int main(void) {
    p2nux_stamp(P2NUX_PHASE_MAIN);
#ifdef P2NUX_FAULT_CAPTURE
    bool saved_fault = p2nux_fault_capture();
#endif
#ifdef P2NUX_WATCHDOG_BOOTSEL
    /*
     * Dev: the kernel arms the watchdog with WATCHDOG_NON_REBOOT_MAGIC in
     * scratch4 and pets it from a timer. Only a timeout keeps that magic (a
     * restart, a ROM reboot and a captured fault overwrite it), so a hung
     * kernel lands in BOOTSEL and reflashes without a button (p2mac's pattern).
     */
    if (watchdog_enable_caused_reboot())
        reset_usb_boot(0, 0);
#endif
    bool clocks_ok = uclinux_clocks_init_324();
    stdio_init_all();
    p2nux_stamp(P2NUX_PHASE_CLOCKS);
    bool flash_cont = flash_xip_continuous(P2NUX_FLASH_IMAGE_ADDR);   /* K7 lap 13: no command a flash miss */

    p2log("\r\np2nux-proof ok\r\n");
    p2log("flash_xip=%s\r\n", flash_cont ? "continuous" : "kept (the probe differed)");
    p2log("stub=m0 pio_ws2812 clk_sys=%lu clk_usb=%lu\r\n",
          (unsigned long)uclinux_clk_sys_hz(), (unsigned long)uclinux_clk_usb_hz());
#ifdef P2NUX_FAULT_CAPTURE
    /* The dev stub gives a host 2 s to open its CDC: the J1 gate reads the seed line through it, and a captured
     * fault's report goes out there. The prod stub waits for no one */
    p2log_wait_cdc_and_replay(2000);
#endif
#ifdef P2NUX_FAULT_CAPTURE
    if (saved_fault) {
        p2nux_fault_report();
        p2log_flush();
        for (;;) {
            p2log_poll_reconnect_replay();
            sleep_ms(10);
        }
    }
#endif
    if (!clocks_ok) {
        p2log("clocks=FAIL want_sys=%lu want_usb=%lu; kernel handoff blocked\r\n",
              (unsigned long)UCLINUX_CLK_SYS_HZ, (unsigned long)UCLINUX_CLK_USB_HZ);
        p2log_flush();
        goto hang;
    }

#if defined(P2NUX_SD_PROBE) || defined(P2NUX_SD_OWNED_PROBE)
    /* The diagnostic releases its SD owner before Linux takes the board. */
    if (!p2nux_sd_probe()) {
        sticky_rgb("SD_CLEANUP_FAIL", 80, 0, 0);
        goto hang;
    }
#endif

    /* Post-ladder stages (Neo-visible; this lab has no TTL). */
    sticky_rgb("PSRAM", 0, 80, 80); /* cyan */
    int rc = psram_init(PSRAM_CS_PIN);
    if (rc != 0) {
        p2log("psram=FAIL rc=%d\r\n", rc);
        p2log_flush();
        sticky_rgb("PSRAM_FAIL", 80, 0, 0);
        goto hang;
    }
    {
        /* Asserting 8 MiB in the device tree and two configs is not evidence. A smaller part wraps
         * silently and Linux would lay its memory map over an alias of itself. */
        uint32_t bytes = psram_measure_bytes();

        *(volatile uint32_t *)(uintptr_t)P2NUX_PSRAM_BYTES_ADDR = bytes;
        p2log("psram=ok bytes=%u\r\n", bytes);
        if (bytes < PSRAM_WINDOW_BYTES) {
            p2log("psram=SHORT want=%u got=%u\r\n", PSRAM_WINDOW_BYTES, bytes);
            p2log_flush();
            sticky_rgb("PSRAM_SHORT", 80, 0, 0);
            goto hang;
        }
    }
    p2nux_stamp(P2NUX_PHASE_PSRAM);

    sticky_rgb("FLASH", 80, 80, 0); /* yellow */
    uint32_t fbytes = 0, fword = 0, kernel = 0;
    if (!p2nux_flash_image_load(&fbytes, &fword, &kernel)) {
        p2log("flash_image=FAIL\r\n");
        p2log_flush();
        sticky_rgb("FLASH_FAIL", 80, 0, 80); /* magenta */
        goto hang;
    }
    p2log("flash_image=ok len=%lu\r\n", (unsigned long)fbytes);
    p2nux_stamp(P2NUX_PHASE_IMAGE);
    uint32_t iaddr = 0, ibytes = 0;
    if (!p2nux_flash_initrd_load(fbytes, &iaddr, &ibytes)) {       /* the userland's slot */
        p2log("flash_initrd=FAIL\r\n");
        p2log_flush();
        sticky_rgb("FLASH_FAIL", 80, 0, 80); /* magenta */
        goto hang;
    }
    p2nux_stamp(P2NUX_PHASE_INITRD);

    sticky_rgb("UART0", 80, 40, 0); /* orange */
    if (!p2nux_uart_early_init()) {
        p2log("earlycon_uart0=FAIL\r\n");
        p2log_flush();
        sticky_rgb("UART_FAIL", 40, 0, 0);
        goto hang;
    }
    p2log("earlycon_uart0=ok\r\n");

    /* dark for the jump, which gives the host its own gap: the handoff lines flushed, 80 ms, the USB pull-up dropped,
     * 150 ms for the host to see the stub leave before Linux's gadget arrives (jump_kernel.c) */
    sticky_rgb("PREJUMP_OFF", 0, 0, 0);
    p2nux_jump_kernel(kernel, iaddr, ibytes);

hang:
    for (;;) {
        p2log_poll_reconnect_replay();
        p2log("p2nux-proof hang\r\n");
        p2log_flush();
        sleep_ms(1000);
    }
}
