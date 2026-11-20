// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/**
 * CDC boot-log ring — Fruit Jam precise: host cannot cache pre-open TX.
 * We keep the stub log in SRAM and replay when the host opens CDC.
 */
#include "cdc_log.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"

/* The dev stub holds after a captured fault and replays its report to each host that opens the CDC: the report
 * carries the faulting stack and the console's last lines (fault_capture.c), so its ring holds twice as much. */
#ifdef P2NUX_FAULT_CAPTURE
#define P2LOG_RING 8192u
#else
#define P2LOG_RING 4096u
#endif

static char s_ring[P2LOG_RING];
static unsigned s_len;
static bool s_was_connected;

static void ring_putc(char ch) {
    if (s_len + 1u >= P2LOG_RING) {
        unsigned keep = P2LOG_RING / 2u;
        memmove(s_ring, s_ring + (s_len - keep), keep);
        s_len = keep;
    }
    s_ring[s_len++] = ch;
}

void p2log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((unsigned)n >= sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    for (int i = 0; i < n; ++i) {
        ring_putc(buf[i]);
    }
    if (stdio_usb_connected()) {
        fwrite(buf, 1, (size_t)n, stdout);
    }
}

void p2log_flush(void) {
    fflush(stdout);
}

void p2log_replay(void) {
    if (!stdio_usb_connected() || s_len == 0u) {
        return;
    }
    fwrite("\r\n--- p2log replay ---\r\n", 1, 24, stdout);
    fwrite(s_ring, 1, s_len, stdout);
    fwrite("--- end replay ---\r\n", 1, 19, stdout);
    fflush(stdout);
}

void p2log_wait_cdc_and_replay(unsigned timeout_ms) {
    unsigned waited = 0;
    while (waited < timeout_ms && !stdio_usb_connected()) {
        sleep_ms(10);
        waited += 10;
    }
    sleep_ms(30);
    if (stdio_usb_connected()) {
        p2log_replay();
        s_was_connected = true;
    }
}

void p2log_poll_reconnect_replay(void) {
    bool now = stdio_usb_connected();
    if (now && !s_was_connected) {
        p2log_replay();
    }
    s_was_connected = now;
}