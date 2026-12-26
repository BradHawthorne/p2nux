/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Brad Hawthorne */
/* c6-nic: the station's side (wifi.c) and what it calls in main.c. */
#ifndef WIFI_H
#define WIFI_H
#include <stddef.h>
#include <stdint.h>
#include "nic_core.h"

/* wifi.c: the radio up as a station, its MAC in r; with_lock runs fn under main.c's register lock */
void wifi_init(struct nic_regs *r, void (*with_lock)(void (*fn)(void *), void *arg));
/* a host's DATA frame to the radio: 0, or the driver's error */
int wifi_tx(const uint8_t *frame, uint16_t len);
/* one CMD: the REPLY's status, and its fields in fields (n bytes) */
int16_t wifi_cmd(struct nic_cmd *c, uint8_t *fields, size_t *n);

/* main.c: a station frame for the host (copied, then eb freed), and an EVENT */
void nic_post_data(void *buffer, uint16_t len, void *eb);
void nic_post_event(uint8_t event, const uint8_t *fields, size_t n);

#endif
