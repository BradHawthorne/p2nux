/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
/* Quiesce NVIC + SysTick before Linux jump (ADR / post-jump hang). */
void p2nux_irqs_quiesce(void);
