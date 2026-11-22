// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The C half of the board's program startup (start.S): the fixups, before r9 holds the GOT. */
#include "fixup.h"

uint32_t p2_start_fixup(const struct p2_loadmap *m, const uint32_t *list, const uint32_t *end);

uint32_t p2_start_fixup(const struct p2_loadmap *m, const uint32_t *list, const uint32_t *end)
{
    return p2_fixup(m, list, end);
}
