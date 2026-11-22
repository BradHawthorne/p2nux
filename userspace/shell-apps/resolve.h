/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2_RESOLVE_H
#define P2_RESOLVE_H
#include <stdint.h>

/*
 * name's IPv4 address (network order) from the first server in /etc/resolv.conf (netup's), two tries of 2 s: 0, or
 * the reason as a word in *why: no-server, no-such-name, timeout, error
 */
int p2_resolve(const char *name, uint32_t *addr, const char **why);
#endif
