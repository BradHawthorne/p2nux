/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdint.h>

/* All five status LEDs to one colour, each channel 0-255. Waits until the LEDs have latched it. */
void p2nux_neo_show_rgb(uint8_t r, uint8_t g, uint8_t b);
