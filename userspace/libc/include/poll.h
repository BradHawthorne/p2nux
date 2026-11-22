/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* poll(2) and asm-generic/poll.h's struct and events. */
#ifndef P2_POLL_H
#define P2_POLL_H
#include <asm/poll.h>
typedef unsigned long nfds_t;
int poll(struct pollfd *fds, nfds_t n, int timeout_ms);
#endif
