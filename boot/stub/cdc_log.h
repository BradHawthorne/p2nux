/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdarg.h>
#include <stdbool.h>

void p2log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void p2log_flush(void);
void p2log_replay(void);
void p2log_wait_cdc_and_replay(unsigned timeout_ms);
/** Replay once when CDC transitions disconnected → connected. */
void p2log_poll_reconnect_replay(void);