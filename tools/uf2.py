#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""UF2 files for the RP2350's boot ROM, written from flash segments or an ELF, and read back.

The format is the UF2 specification's (github.com/microsoft/uf2, README.md at commit 90e9741f, "File format",
"Flags" and "Extensions"): 512-byte blocks of little-endian words, a 32-byte header, 476 bytes of data padded with
zeros, and a final magic. The RP2350's ROM adds its own rules (datasheet build 80d627281ed5, 5.5.2 and 5.5.3):
- a family ID in every block;
- a payload of 256 bytes at a 256-byte boundary;
- a flash image inside 0x10000000-0x12000000, where a write past the flash's end wraps to its start.

The Fruit Jam's flash is 16 MiB, so this tool keeps every block below 0x11000000.

These are hypotheses until the boot stub's step 2 settles them on the board: the ROM takes the file, and the flash
reads back equal to it.

    python3 tools/uf2.py write out.uf2 0x10000000:stub.bin [0x10100000:kernel.slot ...]
    python3 tools/uf2.py write out.uf2 stub.elf
    python3 tools/uf2.py info out.uf2

`--abs-block` puts first the block that erratum RP2350-E10 asks for on A2 chips (datasheet D.2.1): family absolute,
block 0 of 2, at the flash's last 256 bytes, marked with the RP2_IGNORE_BLOCK extension so that A3 and later ROMs
skip it. An A2 ROM writes it, which erases the flash's last sector.
"""
import argparse
from pathlib import Path
import struct
import sys

MAGIC_START0 = 0x0A324655            # "UF2\n"
MAGIC_START1 = 0x9E5D5157
MAGIC_END = 0x0AB16F30
FLAG_FAMILY = 0x00002000             # the header's last word is a family ID
FLAG_EXTENSIONS = 0x00008000         # extension tags follow the payload
BLOCK = 512
DATA = 476
PAGE = 256                           # the ROM takes no other payload size

FAMILY = {"rp2350-arm-s": 0xE48BFF59, "absolute": 0xE48BFF57}
RP2_IGNORE_BLOCK = 0x9957E304        # a tag word: size 4 in its low byte, the extension's type above it

FLASH_BASE = 0x10000000
FLASH_END = FLASH_BASE + 16 * 1024 * 1024
ABS_BLOCK_ADDR = FLASH_END - PAGE
PAD = 0xFF                           # the part of a page past a segment's end: flash as erased


class Uf2Error(ValueError):
    pass


def pages(segments):
    """{page address: 256 bytes} for [(address, bytes)]: each segment starts on a page, inside the flash, and no two
    overlap. A page that two segments share is merged; what neither covers is PAD."""
    out, owner = {}, {}
    for addr, data in segments:
        if not data:
            raise Uf2Error(f"segment at {addr:#010x} is empty")
        if addr % PAGE:
            raise Uf2Error(f"segment at {addr:#010x} does not start on a 256-byte page")
        if addr < FLASH_BASE or addr + len(data) > FLASH_END:
            raise Uf2Error(f"segment {addr:#010x}+{len(data):#x} is outside the 16 MiB flash "
                           f"{FLASH_BASE:#010x}-{FLASH_END:#010x}")
        for off in range(0, len(data), PAGE):
            page = addr + off
            chunk = data[off:off + PAGE]
            buf = out.setdefault(page, bytearray([PAD]) * PAGE)
            used = owner.setdefault(page, bytearray(PAGE))
            for i, b in enumerate(chunk):
                if used[i]:
                    raise Uf2Error(f"segments overlap at {page + i:#010x}")
                used[i] = 1
                buf[i] = b
    return {a: bytes(b) for a, b in out.items()}


def block(addr, payload, number, total, family, flags=FLAG_FAMILY, extension=b""):
    assert len(payload) == PAGE
    data = payload + extension
    assert len(data) <= DATA
    head = struct.pack("<8I", MAGIC_START0, MAGIC_START1, flags, addr, PAGE, number, total, family)
    return head + data + bytes(DATA - len(data)) + struct.pack("<I", MAGIC_END)


def write(page_map, family="rp2350-arm-s", abs_block=False):
    """The UF2 file's bytes: one block a page, in address order, numbered from 0."""
    if not page_map:
        raise Uf2Error("nothing to write")
    fam = FAMILY[family]
    out = []
    if abs_block:
        if ABS_BLOCK_ADDR in page_map:
            raise Uf2Error(f"--abs-block would erase the image's own page at {ABS_BLOCK_ADDR:#010x}")
        tags = struct.pack("<2I", RP2_IGNORE_BLOCK, 0)           # the extension, then the list's end
        out.append(block(ABS_BLOCK_ADDR, bytes([PAD]) * PAGE, 0, 2, FAMILY["absolute"],
                         FLAG_FAMILY | FLAG_EXTENSIONS, tags))
    addrs = sorted(page_map)
    out += [block(a, page_map[a], n, len(addrs), fam) for n, a in enumerate(addrs)]
    return b"".join(out)


def read(data):
    """[{addr, payload, number, total, family, flags, extension}] for a UF2 file, every block checked against the
    specification and the ROM's rules above."""
    if len(data) % BLOCK or not data:
        raise Uf2Error(f"{len(data)} bytes is not a whole number of 512-byte blocks")
    blocks = []
    for i in range(0, len(data), BLOCK):
        m0, m1, flags, addr, size, number, total, family = struct.unpack_from("<8I", data, i)
        (end,) = struct.unpack_from("<I", data, i + BLOCK - 4)
        where = f"block {i // BLOCK}"
        if (m0, m1, end) != (MAGIC_START0, MAGIC_START1, MAGIC_END):
            raise Uf2Error(f"{where}: bad magic")
        if not flags & FLAG_FAMILY or family not in FAMILY.values():
            raise Uf2Error(f"{where}: no family ID the RP2350 ROM takes ({family:#010x})")
        if size != PAGE or addr % PAGE:
            raise Uf2Error(f"{where}: payload {size} at {addr:#010x}, not 256 bytes on a page")
        if not FLASH_BASE <= addr < FLASH_END:
            raise Uf2Error(f"{where}: {addr:#010x} is outside the flash")
        if number >= total:
            raise Uf2Error(f"{where}: block {number} of {total}")
        body = data[i + 32:i + 32 + DATA]
        blocks.append({"addr": addr, "payload": body[:PAGE], "number": number, "total": total, "family": family,
                       "flags": flags, "extension": body[PAGE:PAGE + 8] if flags & FLAG_EXTENSIONS else b""})
    return blocks


def image(blocks):
    """The page map a file writes: the image's blocks only (its own family), each numbered once, none missing."""
    main = [b for b in blocks if b["family"] != FAMILY["absolute"]]
    if not main:
        raise Uf2Error("no image blocks")
    total = main[0]["total"]
    if {b["total"] for b in main} != {total} or sorted(b["number"] for b in main) != list(range(total)):
        raise Uf2Error("the image's blocks are not numbered 0..total-1 exactly once")
    return {b["addr"]: b["payload"] for b in main}


def elf_segments(data):
    """[(load address, bytes)] for an ELF's PT_LOAD segments with bytes in the file, at their load (physical)
    addresses: ELF32, little-endian, Arm (the ELF specification's header and program header tables)."""
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise Uf2Error("not a 32-bit little-endian ELF")
    e_machine, = struct.unpack_from("<H", data, 18)
    if e_machine != 40:
        raise Uf2Error(f"not an Arm ELF (e_machine {e_machine})")
    e_phoff, = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    segs = []
    for n in range(e_phnum):
        p_type, p_offset, _vaddr, p_paddr, p_filesz = struct.unpack_from("<5I", data, e_phoff + n * e_phentsize)
        if p_type == 1 and p_filesz:
            segs.append((p_paddr, data[p_offset:p_offset + p_filesz]))
    if not segs:
        raise Uf2Error("the ELF has no loadable bytes")
    return segs


def segments_from_args(items):
    segs = []
    for item in items:
        addr, sep, name = item.partition(":")
        if sep and addr.lower().startswith("0x"):
            segs.append((int(addr, 16), Path(name).read_bytes()))
        else:
            segs += elf_segments(Path(item).read_bytes())
    return segs


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    w = sub.add_parser("write", help="write a UF2 from ADDRESS:FILE segments or ELF files")
    w.add_argument("out")
    w.add_argument("inputs", nargs="+", metavar="0xADDRESS:FILE | FILE.elf")
    w.add_argument("--abs-block", action="store_true", help="the RP2350-E10 block for A2 chips, first")
    i = sub.add_parser("info", help="check a UF2 and list what it writes")
    i.add_argument("file")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "write":
            out = write(pages(segments_from_args(args.inputs)), abs_block=args.abs_block)
            Path(args.out).write_bytes(out)
            print(f"{args.out}: {len(out) // BLOCK} blocks")
        else:
            blocks = read(Path(args.file).read_bytes())
            page_map = image(blocks)
            extra = len(blocks) - len(page_map)
            runs, start, prev = [], None, None
            for a in sorted(page_map):
                if prev is None or a != prev + PAGE:
                    if start is not None:
                        runs.append((start, prev + PAGE))
                    start = a
                prev = a
            runs.append((start, prev + PAGE))
            for lo, hi in runs:
                print(f"{lo:#010x}-{hi:#010x} {hi - lo} bytes")
            print(f"{len(page_map)} image blocks, family {blocks[-1]['family']:#010x}"
                  + (f", {extra} absolute block(s) first" if extra else ""))
    except (Uf2Error, OSError) as e:
        print(f"uf2: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
