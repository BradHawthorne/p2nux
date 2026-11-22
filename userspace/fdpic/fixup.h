/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A static FDPIC program's relocation, done by the program itself at every exec, before anything reads a pointer.
 *
 * Linux's binfmt_elf_fdpic loads each segment wherever it fits and tells the program where, in r7 at entry
 * (ELF_FDPIC_PLAT_INIT in arch/arm/include/asm/elf.h): a loadmap, struct elf32_fdpic_loadmap of
 * include/uapi/linux/elf-fdpic.h, one entry per segment with its load address, its link-time address and its size.
 * An address the linker wrote moves by its segment's (addr - p_vaddr).
 *
 * The linker lists every word that holds such an address in .rofixup, between __ROFIXUP_LIST__ and __ROFIXUP_END__,
 * each entry the word's own link-time address, and ends the list with the GOT's address, which the program then
 * keeps in r9 (the FDPIC register). A program with no pointer to relocate has no list and no GOT, and r9 is 0. An
 * entry of 0xffffffff names nothing. A word whose value is in no segment (the
 * null of an unused weak function's slot) is left as it is; one past a segment's end is that segment's, as a C
 * pointer one past an array may be. ../check.py checks the same contract on every program before it is packed.
 *
 * Pure: no global, no call out of this file, so it runs before r9 is set. P2_WORD reaches a word by its address; the
 * host tests give it a buffer instead.
 */
#ifndef P2_FDPIC_FIXUP_H
#define P2_FDPIC_FIXUP_H
#include <stdint.h>

#ifndef P2_WORD
#define P2_WORD(a) (*(uint32_t *)(uintptr_t)(a))
#endif

#define P2_FIXUP_NONE 0xffffffffu

struct p2_loadseg {
    uint32_t addr;          /* where the segment is */
    uint32_t p_vaddr;       /* where the linker put it */
    uint32_t p_memsz;
};

struct p2_loadmap {
    uint16_t version;
    uint16_t nsegs;
    struct p2_loadseg segs[];
};

/* a link-time address where the process has it; an address in no segment unchanged */
static inline uint32_t p2_reloc(const struct p2_loadmap *m, uint32_t a)
{
    unsigned i;

    for (i = 0; i < m->nsegs; i++)
        if (a - m->segs[i].p_vaddr < m->segs[i].p_memsz)
            return a - m->segs[i].p_vaddr + m->segs[i].addr;
    for (i = 0; i < m->nsegs; i++)
        if (a == m->segs[i].p_vaddr + m->segs[i].p_memsz)
            return a - m->segs[i].p_vaddr + m->segs[i].addr;
    return a;
}

/* every word the list names relocated; the GOT's address where the process has it, 0 with no list */
static inline uint32_t p2_fixup(const struct p2_loadmap *m, const uint32_t *list, const uint32_t *end)
{
    const uint32_t *p;

    if (list >= end)
        return 0;
    for (p = list; p + 1 < end; p++) {
        uint32_t w;

        if (*p == P2_FIXUP_NONE)
            continue;
        w = p2_reloc(m, *p);
        P2_WORD(w) = p2_reloc(m, P2_WORD(w));
    }
    return p2_reloc(m, end[-1]);
}
#endif
