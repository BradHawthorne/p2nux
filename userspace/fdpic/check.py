#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The gate every FDPIC program for the board passes before it is packed: the ELF's form, then its static fixups.

    python3 userspace/fdpic/check.py --stack 8192 init [--stack 4096 head ...]

The form is what Linux's binfmt_elf_fdpic takes and uClibc's static startup can finish without a loader: ELF32
little-endian with the ARM FDPIC OS ABI (65, which elf_check_fdpic() requires), an ET_EXEC for ARM (a PIE would need
dynamic relocations the static startup does not apply), EABI version 5 without the hard-float ABI, a Thumb entry
inside an executable load segment, no PT_INTERP and no PT_DYNAMIC, a GNU_STACK that is not executable and asks for
exactly the stack the build gave (-z stack-size), and no runtime relocation section.

The fixups are the startup's: start.S and fixup.h (and uClibc's crtreloc.c, for init) rewrite each word that .rofixup
names, at every exec, and the list ends with the GOT's address; a program with no pointer has neither list nor GOT. Each target must be an initialized word of a load segment, each nonzero value must point into
the program's own segments (one past the last segment's end is allowed, as uClibc allows it), no word may be named
twice, and every nonzero GOT word must be named. A fixup may never land in a read-only segment: a no-MMU kernel
maps a program's read-only segment once and shares it with every process that runs it (binfmt_elf_fdpic.c maps it
MAP_PRIVATE from the file, and nommu.c shares such a mapping when nothing writes it), so a second exec would see the
first process's relocated addresses where it expects the file's and rewrite them wrong. writable_fixups() checks
that one rule. Exit status 1 when any program fails.
"""
import hashlib
import json
from pathlib import Path
import struct
import sys

PT_LOAD, PT_DYNAMIC, PT_INTERP, PT_GNU_STACK = 1, 2, 3, 0x6474E551
PF_X, PF_W = 1, 2
SHT_RELA, SHT_REL = 4, 9


def elf_details(data, stack):
    """The program's form, its load segments and its fixups' counts; ValueError for anything else."""
    if data[:4] != b"\x7fELF" or data[4:7] != bytes((1, 1, 1)):
        raise ValueError("expected ELF32, little endian, version 1")
    if data[7] != 65:
        raise ValueError("expected the ARM FDPIC OS ABI (65), which binfmt_elf_fdpic requires")
    fields = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
    kind, machine, version, entry, phoff, shoff, flags, _, phsize, phnum, shsize, shnum, shstrndx = fields
    if kind != 2 or machine != 40 or version != 1:
        raise ValueError("expected an ARM ET_EXEC: the static FDPIC startup cannot apply a PIE's relocations")
    if flags & 0xFF000000 != 0x05000000 or flags & 0x400:
        raise ValueError("expected EABI5 without the hard-float ABI")
    if not entry & 1:
        raise ValueError("the entry must select Thumb state: the Cortex-M33 has no Arm state")
    if phsize != 32 or phoff + phsize * phnum > len(data):
        raise ValueError("invalid program-header table")
    loads, stack_size = [], None
    for index in range(phnum):
        ptype, offset, vaddr, _, filesz, memsz, pflags, align = struct.unpack_from("<8I", data, phoff + phsize * index)
        if offset + filesz > len(data) or memsz < filesz:
            raise ValueError("invalid segment bounds")
        if ptype == PT_INTERP:
            raise ValueError("PT_INTERP: the program must need no dynamic loader")
        if ptype == PT_DYNAMIC:
            raise ValueError("PT_DYNAMIC: the static startup has no dynamic relocator")
        if ptype == PT_LOAD:
            loads.append({"vaddr": vaddr, "file_offset": offset, "file_bytes": filesz, "memory_bytes": memsz,
                          "flags": pflags, "alignment": align})
        if ptype == PT_GNU_STACK:
            stack_size = memsz
            if pflags & PF_X:
                raise ValueError("an executable stack")
    if not any(p["flags"] & PF_X and p["vaddr"] <= (entry & ~1) < p["vaddr"] + p["memory_bytes"] for p in loads):
        raise ValueError("the Thumb entry must lie in an executable load segment")
    if stack_size != stack:
        raise ValueError(f"expected a {stack}-byte GNU_STACK reservation, found {stack_size}")
    fixups = static_fixups(data, loads, shoff, shsize, shnum, shstrndx)
    return {"format": "ELF32 ARM FDPIC EABI5 Thumb, static, soft float", "entry": hex(entry), "load_segments": loads,
            "load_memory_bytes": sum(p["memory_bytes"] for p in loads), "requested_stack_bytes": stack_size,
            **fixups, "writable_static_fixups": writable_fixups(data, loads)}


def sections(data, shoff, shsize, shnum, shstrndx):
    """{name: (type, vaddr, offset, size)}"""
    if shsize != 40 or not 0 < shstrndx < shnum or shoff + shnum * shsize > len(data):
        raise ValueError("invalid section table")
    table = [struct.unpack_from("<10I", data, shoff + i * shsize) for i in range(shnum)]
    names = table[shstrndx]
    strings = data[names[4]:names[4] + names[5]]
    named = {}
    for name, kind, _, vaddr, offset, size, *_ in table:
        end = strings.find(b"\0", name)
        if name >= len(strings) or end < 0:
            raise ValueError("invalid section name")
        if kind != 8 and offset + size > len(data):           # SHT_NOBITS has no bytes in the file
            raise ValueError("invalid section data")
        named[strings[name:end].decode("ascii")] = (kind, vaddr, offset, size)
    return named


def static_fixups(data, loads, shoff, shsize, shnum, shstrndx):
    """The .rofixup contract uClibc's ARM crtreloc.c reads."""
    named = sections(data, shoff, shsize, shnum, shstrndx)
    if any(kind in (SHT_RELA, SHT_REL) and size for kind, _, _, size in named.values()):
        raise ValueError("a runtime relocation section: the static startup applies only .rofixup")
    if ".rofixup" not in named and ".got" not in named:
        return {"static_fixup_bytes": 0, "static_fixup_count": 0, "static_got_bytes": 0}   # nothing to relocate
    try:
        _, _, offset, size = named[".rofixup"]
        _, got_addr, got_offset, got_size = named[".got"]
    except KeyError as error:
        raise ValueError("a static FDPIC program has both .rofixup and .got, or neither") from error
    if size < 4 or size % 4 or got_size % 4:   # at least the GOT's own address
        raise ValueError("invalid .rofixup or .got size")
    entries = struct.unpack_from(f"<{size // 4}I", data, offset)
    if entries[-1] != got_addr:
        raise ValueError(".rofixup must end with the GOT's address, which the startup relocates itself from")
    named_targets = [t for t in entries[:-1] if t != 0xFFFFFFFF]
    targets = set(named_targets)
    if len(targets) != len(named_targets):
        raise ValueError("a word named twice would be relocated twice")

    def mapped(pointer):
        return any(p["vaddr"] <= pointer < p["vaddr"] + p["memory_bytes"] or
                   (i == len(loads) - 1 and pointer == p["vaddr"] + p["memory_bytes"])
                   for i, p in enumerate(loads))

    for target in targets:
        segment = next((p for p in loads if p["vaddr"] <= target and target + 4 <= p["vaddr"] + p["file_bytes"]), None)
        if segment is None:
            raise ValueError(f"fixup {target:#x} is not an initialized word of a load segment")
        value = struct.unpack_from("<I", data, segment["file_offset"] + target - segment["vaddr"])[0]
        # the linker leaves an unused weak function's descriptor slot null; it is never called
        if value and not mapped(value):
            raise ValueError(f"fixup {target:#x} points outside the program ({value:#x})")
    for at in range(0, got_size, 4):
        value = struct.unpack_from("<I", data, got_offset + at)[0]
        if value and (got_addr + at not in targets or not mapped(value)):
            raise ValueError("a nonzero GOT word without a valid fixup")
    return {"static_fixup_bytes": size, "static_fixup_count": len(targets), "static_got_bytes": got_size}


def writable_fixups(data, loads):
    """How many fixups the program has; ValueError if one modifies a read-only (shared) load segment."""
    fields = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
    named = sections(data, fields[5], fields[10], fields[11], fields[12])
    if ".rofixup" not in named:
        return 0
    _, _, offset, size = named[".rofixup"]
    count = 0
    for target in struct.unpack_from(f"<{size // 4}I", data, offset)[:-1]:
        if target == 0xFFFFFFFF:
            continue
        segment = next(p for p in loads if p["vaddr"] <= target and target + 4 <= p["vaddr"] + p["file_bytes"])
        if not segment["flags"] & PF_W:
            raise ValueError(f"static fixup {target:#x} modifies a shared read-only load segment")
        count += 1
    return count


def main(argv=None):
    words = sys.argv[1:] if argv is None else list(argv)
    if not words or words[0] in ("-h", "--help"):
        print(__doc__)
        return 0 if words else 2
    stack, plan, bad = None, [], 0
    it = iter(words)
    for word in it:
        if word == "--stack":
            stack = int(next(it, "0"))
        elif stack is None:
            print(f"{word}: no --stack given before it", file=sys.stderr)
            return 2
        else:
            plan.append((Path(word), stack))
    if not plan:
        print("no program named", file=sys.stderr)
        return 2
    report = {}
    for path, want in plan:
        data = path.read_bytes()
        try:
            report[str(path)] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                                 **elf_details(data, want)}
        except ValueError as error:
            report[str(path)] = {"refused": str(error)}
            print(f"{path}: refused: {error}", file=sys.stderr)
            bad += 1
    print(json.dumps(report, indent=2))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
