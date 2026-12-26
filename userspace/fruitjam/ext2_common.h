/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * ext2 rules the owned formatter (mkfs.ext2) and checker (fsck.ext2) must agree on. One owner, so the two
 * cannot drift apart: the formatter once left out the powers of 7, and every filesystem of 8 groups or more
 * (1 GiB and up) put group 7's bitmaps where its backup superblock and descriptor table belong.
 */
#ifndef P2NUX_EXT2_COMMON_H
#define P2NUX_EXT2_COMMON_H

/*
 * Sparse superblocks (EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER): a backup superblock and group descriptor table
 * sit in group 0, group 1 and every group whose number is a power of 3, 5 or 7, as Linux's ext2_group_sparse()
 * decides. Each loop stops before x * p could pass g, so no product can overflow, whatever the width of g.
 */
static inline int ext2_sparse_group(unsigned long g)
{
    unsigned long x;

    if (g <= 1)
        return 1;
    for (x = 3; x <= g; x *= 3) {
        if (x == g)
            return 1;
        if (x > g / 3)
            break;
    }
    for (x = 5; x <= g; x *= 5) {
        if (x == g)
            return 1;
        if (x > g / 5)
            break;
    }
    for (x = 7; x <= g; x *= 7) {
        if (x == g)
            return 1;
        if (x > g / 7)
            break;
    }
    return 0;
}

#endif
