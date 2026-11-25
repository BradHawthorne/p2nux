#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The boot stub's device tree: the board's DTS compiled by dtc and written as boot/stub/fruitjam_minimal_dtb.h.

/chosen carries the stub's slots. `p2nux,slot-rng-seed` (32 bytes) becomes FDT_NOP tokens in the embedded copy, and
the header records where it was and the string offset of its "rng-seed" suffix, so the stub writes a real rng-seed
property there only after a good TRNG collection. `p2nux,image-sha256` and `p2nux,initrd-sha256` stay as zeros the
stub writes digests over; `p2nux,slot-linux,initrd-start` and `-end` are renamed to their suffixes only when the
userland slot holds a cpio; `p2nux,boot-timeline` holds the stub's phase times. The DTB must fit the stub's
4096-byte handoff buffer.

  embed-fruitjam-dtb.py DTS HEADER           write HEADER from DTS
  embed-fruitjam-dtb.py DTS HEADER --check   exit 1 if HEADER is not what DTS gives
"""
import argparse
import struct
import subprocess
import sys
from pathlib import Path

FDT_BEGIN_NODE, FDT_END_NODE, FDT_PROP, FDT_NOP, FDT_END = 1, 2, 3, 4, 9
SLOT, SEED = "p2nux,slot-rng-seed", "rng-seed"
SEED_BYTES = 32
IMAGE, IMAGE_BYTES = "p2nux,image-sha256", 32
# the userland slot, named inert: the stub points each name at its suffix, Linux's name, only with a cpio
INERT = "p2nux,slot-"
INITRD_START, INITRD_END = INERT + "linux,initrd-start", INERT + "linux,initrd-end"
INITRD_SHA = "p2nux,initrd-sha256"
TIMELINE, TIMELINE_BYTES = "p2nux,boot-timeline", 32


def seed_slot(dtb: bytearray):
    """Find /chosen's seed slot, NOP it, and return (property offset, name offset of "rng-seed", value offset of
    the image digest's zeros, and the userland slot's offsets: each inert property's FDT_PROP offset and the
    string offset of its Linux name, and its digest's zeros)."""
    off_struct, off_strings = struct.unpack_from(">II", dtb, 8)
    pos, path, found, image, initrd, timeline = off_struct, [], None, None, {}, None
    while True:
        (token,) = struct.unpack_from(">I", dtb, pos)
        if token == FDT_BEGIN_NODE:
            end = dtb.index(b"\0", pos + 4)
            path.append(dtb[pos + 4:end].decode())
            pos = (end + 1 + 3) & ~3
        elif token == FDT_END_NODE:
            path.pop()
            pos += 4
        elif token == FDT_PROP:
            length, nameoff = struct.unpack_from(">II", dtb, pos + 4)
            name_end = dtb.index(b"\0", off_strings + nameoff)
            name = dtb[off_strings + nameoff:name_end].decode()
            if path == ["", "chosen"] and name in (SLOT, SEED):
                if name != SLOT or length != SEED_BYTES or found:
                    raise ValueError(f"/chosen must hold one {SLOT} of {SEED_BYTES} bytes and no {SEED}")
                found = (pos, nameoff + len(SLOT) - len(SEED))
            if path == ["", "chosen"] and name in (INITRD_START, INITRD_END):
                if length != 4 or name in initrd or any(dtb[pos + 12:pos + 16]):
                    raise ValueError(f"/chosen must hold one {name} of one zero cell")
                initrd[name] = (pos, nameoff + len(INERT))
            if path == ["", "chosen"] and name in ("linux,initrd-start", "linux,initrd-end"):
                raise ValueError(f"/chosen names {name} itself: only the stub may, from the slot")
            if path == ["", "chosen"] and name == INITRD_SHA:
                if length != IMAGE_BYTES or INITRD_SHA in initrd or any(dtb[pos + 12:pos + 12 + length]):
                    raise ValueError(f"/chosen must hold one {INITRD_SHA} of {IMAGE_BYTES} zero bytes")
                initrd[INITRD_SHA] = pos + 12
            if path == ["", "chosen"] and name == IMAGE:
                if length != IMAGE_BYTES or image or any(dtb[pos + 12:pos + 12 + length]):
                    raise ValueError(f"/chosen must hold one {IMAGE} of {IMAGE_BYTES} zero bytes")
                image = pos + 12
            if path == ["", "chosen"] and name == TIMELINE:
                if length != TIMELINE_BYTES or timeline or any(dtb[pos + 12:pos + 12 + length]):
                    raise ValueError(f"/chosen must hold one {TIMELINE} of {TIMELINE_BYTES} zero bytes")
                timeline = pos + 12
            pos = (pos + 12 + length + 3) & ~3
        elif token == FDT_NOP:
            pos += 4
        elif token == FDT_END:
            break
        else:
            raise ValueError(f"bad FDT token {token:#x} at {pos:#x}")
    if not found:
        raise ValueError(f"/chosen has no {SLOT}")
    if image is None:
        raise ValueError(f"/chosen has no {IMAGE}")
    if timeline is None:
        raise ValueError(f"/chosen has no {TIMELINE}")
    for name in (INITRD_START, INITRD_END, INITRD_SHA):
        if name not in initrd:
            raise ValueError(f"/chosen has no {name}")
    prop, seed_nameoff = found
    assert dtb[off_strings + seed_nameoff:off_strings + seed_nameoff + len(SEED) + 1] == SEED.encode() + b"\0"
    for word in range(prop, prop + 12 + SEED_BYTES, 4):
        struct.pack_into(">I", dtb, word, FDT_NOP)
    for name in (INITRD_START, INITRD_END):
        at, linux = initrd[name]
        tail = name[len(INERT):].encode() + b"\0"
        assert dtb[off_strings + linux:off_strings + linux + len(tail)] == tail
    return prop, seed_nameoff, image, initrd, timeline


def render(dtb: bytearray) -> str:
    if not 40 <= len(dtb) <= 4096:
        raise ValueError("DTB must fit the stub's 4096-byte handoff buffer")
    magic, total = struct.unpack_from(">II", dtb)
    if magic != 0xD00DFEED or total != len(dtb):
        raise ValueError("invalid DTB magic or total size")
    prop, seed_nameoff, image, initrd, timeline = seed_slot(dtb)
    lines = ["/* SPDX-License-Identifier: GPL-2.0-only */",
             "/* Copyright (C) 2026 Brad Hawthorne */",
             "#pragma once", "#include <stdint.h>",
             f"static const uint32_t fruitjam_minimal_dtb_len = {len(dtb)};",
             "/* The NOP'd seed slot: FDT_PROP token offset, and the string offset of \"rng-seed\". */",
             f"static const uint32_t fruitjam_minimal_dtb_seed_prop = {prop};",
             f"static const uint32_t fruitjam_minimal_dtb_seed_nameoff = {seed_nameoff};",
             "/* The zeros of /chosen's \"p2nux,image-sha256\" the stub writes the Image slot's digest over. */",
             f"static const uint32_t fruitjam_minimal_dtb_image_sha256 = {image};",
             "/* The userland slot's inert properties - each FDT_PROP token's offset and the string offset",
             " * of its Linux name, which the stub points it at only with a cpio - and its digest's zeros. */",
             f"static const uint32_t fruitjam_minimal_dtb_initrd_start_prop = {initrd[INITRD_START][0]};",
             f"static const uint32_t fruitjam_minimal_dtb_initrd_start_nameoff = {initrd[INITRD_START][1]};",
             f"static const uint32_t fruitjam_minimal_dtb_initrd_end_prop = {initrd[INITRD_END][0]};",
             f"static const uint32_t fruitjam_minimal_dtb_initrd_end_nameoff = {initrd[INITRD_END][1]};",
             f"static const uint32_t fruitjam_minimal_dtb_initrd_sha256 = {initrd[INITRD_SHA]};",
             "/* The zero cells of /chosen's \"p2nux,boot-timeline\", the stub's phases' times. */",
             f"static const uint32_t fruitjam_minimal_dtb_boot_timeline = {timeline};",
             "static const uint8_t fruitjam_minimal_dtb[] = {"]
    lines.extend("  " + ", ".join(f"0x{byte:02x}" for byte in dtb[i:i + 12]) + ","
                 for i in range(0, len(dtb), 12))
    lines.append("};")
    return "\n".join(lines) + "\n"


def compile_dts(dts: Path, dtc: str = "dtc") -> bytearray:
    run = subprocess.run([dtc, "-I", "dts", "-O", "dtb", "-o", "-", str(dts)], capture_output=True)
    if run.returncode:
        raise ValueError(f"dtc failed: {run.stderr.decode(errors='replace').strip()[:600]}")
    return bytearray(run.stdout)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("dts", type=Path)
    parser.add_argument("header", type=Path)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--dtc", default="dtc")
    args = parser.parse_args()
    try:
        dtb = compile_dts(args.dts, args.dtc)
        content = render(dtb)
    except (OSError, ValueError) as error:
        parser.exit(1, f"DTB embedding refused: {error}\n")
    current = args.header.read_text() if args.header.exists() else None
    if args.check:
        if current != content:
            parser.exit(1, f"{args.header} is not {args.dts} compiled; run without --check and rebuild the stub\n")
        print(f"{args.header}: {len(dtb)} bytes, as {args.dts} gives")
        return 0
    if current != content:
        args.header.write_text(content, newline="\n")
    print(f"Embedded {len(dtb)} bytes in {args.header}; rebuild the stub before flashing")
    return 0


if __name__ == "__main__":
    sys.exit(main())
