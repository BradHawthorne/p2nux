#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The kernel's flash slot (0x10100000) as the boot stub reads it: a little-endian length word, then the Image.

    python3 tools/pack-image-flash.py IMAGE [-o OUT] [--in-place]

The stub copies whole words (boot/stub/flash_image.c), so the Image is padded with zeros to one: an Image ends on a
word, an xipImage where its copied data ends, after everything its head copies, where nothing reads. --in-place sets
the length word's top bit (boot_map.h's P2NUX_IMAGE_IN_PLACE) for an xipImage linked at the slot's payload
(CONFIG_XIP_PHYS_ADDR 0x10100004): the stub then runs it where it is instead of copying it to PSRAM. A kernel built
with CONFIG_XIP_KERNEL needs it, and one built without must not have it. The length must fit the slot (8 MiB, to the
userland's slot) and the PSRAM window the stub copies a kernel into (boot_map.h's P2NUX_IMAGE_MAX), and be at least
P2NUX_IMAGE_MIN.

OUT defaults to Image.flash beside IMAGE. A file git tracks is never overwritten: a recorded result is evidence, and
evidence is not edited.

    python3 tools/uf2.py write kernel.uf2 0x10100000:Image.flash
"""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import sys

IMAGE_IN_PLACE = 0x80000000                     # P2NUX_IMAGE_IN_PLACE
SLOT_ROOM = 0x10900000 - 0x10100000 - 4         # P2NUX_SLOT_ROOM: to the userland's slot, after the length word
PSRAM_ROOM = 0x11000000 + 8 * 1024 * 1024 - 0x11008000   # P2NUX_PSRAM_ROOM: from P2NUX_KERNEL_PSRAM to the window's end
IMAGE_MIN, IMAGE_MAX = 64, min(SLOT_ROOM, PSRAM_ROOM)


def pack(data, in_place=False):
    """the slot's bytes for an Image's"""
    data = data + b"\0" * (-len(data) % 4)
    if not IMAGE_MIN <= len(data) <= IMAGE_MAX:
        raise ValueError(f"{len(data)} bytes: the slot takes {IMAGE_MIN} to {IMAGE_MAX}")
    return struct.pack("<I", len(data) | (IMAGE_IN_PLACE if in_place else 0)) + data


def tracked(path):
    try:
        r = subprocess.run(["git", "-C", str(path.parent), "ls-files", "--error-unmatch", path.name],
                           capture_output=True)
    except (OSError, ValueError):
        return False
    return r.returncode == 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("-o", "--output", type=Path, help="default: Image.flash beside the Image")
    ap.add_argument("--in-place", action="store_true", help="an xipImage, run in place from the slot")
    args = ap.parse_args(argv)
    if not args.image.is_file():
        print(f"missing Image: {args.image}", file=sys.stderr)
        return 1
    out = args.output or args.image.with_name("Image.flash")
    if out.parent.is_dir() and tracked(out):
        print(f"refusing to overwrite a file git tracks: {out}", file=sys.stderr)
        return 1
    data = args.image.read_bytes()
    try:
        blob = pack(data, args.in_place)
    except ValueError as error:
        print(f"{args.image}: {error}", file=sys.stderr)
        return 1
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob)
    print(f"Image       {args.image}  size={len(data)}  sha256={hashlib.sha256(data).hexdigest()}")
    print(f"Image.flash {out}  size={len(blob)}  sha256={hashlib.sha256(blob).hexdigest()}"
          f"{'  in place' if args.in_place else ''}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
