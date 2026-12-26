#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The release's one file: the boot stub, the kernel's slot and the userland's slot in one UF2 for the BOOTSEL drive,
with a manifest of each region's SHA-256.

    python3 tools/release.py build OUT.uf2 --stub STUB.bin --image Image.flash --userland userland.slot
    python3 tools/release.py check OUT.uf2 [OUT.json]

Each input is checked as the boot ROM and the stub will read it (boot/stub/boot_map.h):
- the stub at 0x10000000, ending before the kernel's slot, with the ROM's IMAGE_DEF block start (0xffffded3,
  image_def.h) in its first 4 KiB, where the ROM looks for one (datasheet 5.9.5);
- the kernel's slot at 0x10100000 (tools/pack-image-flash.py's Image.flash): a length word, without its top bit
  (P2NUX_IMAGE_IN_PLACE), within the stub's bounds and equal to the bytes that follow it;
- the userland's slot at 0x10900000 (tools/userland.py's): a length word, then a romfs ("-rom1fs-") of at most the
  4 MiB the device tree maps.

The UF2 is tools/uf2.py's. OUT.json, beside OUT.uf2 unless given, records each region's address, length and SHA-256,
the input file's name (never its path), and the UF2's SHA-256. The kernel's and the userland's digests are the ones the stub measures at
boot (image_hash.c: the slot's length word and payload). `build` reads the file it wrote back and checks every region
against its input; `check` does the same for a file and its manifest later. On the board, `picotool verify OUT.uf2`
from BOOTSEL compares the flash with every byte of the file.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import sys

TOOLS = Path(__file__).resolve().parent


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), TOOLS / f"{name}.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


uf2 = load("uf2")

STUB_ADDR = 0x10000000
IMAGE_ADDR = 0x10100000                 # P2NUX_FLASH_IMAGE_ADDR
USERLAND_ADDR = 0x10900000              # P2NUX_FLASH_INITRD_ADDR
FLASH_END = 0x11000000                  # P2NUX_FLASH_END
IMAGE_IN_PLACE = 0x80000000             # P2NUX_IMAGE_IN_PLACE
IMAGE_MIN = 64                          # P2NUX_IMAGE_MIN
IMAGE_MAX = USERLAND_ADDR - IMAGE_ADDR - 4      # P2NUX_IMAGE_MAX is the smaller of this and the PSRAM room
USERLAND_MAX = 4 * 1024 * 1024          # boot/stub/fruitjam-stub.dts, userland@10900004
IMAGE_DEF_START = 0xFFFFDED3
IMAGE_DEF_SCAN = 4096


class ReleaseError(ValueError):
    pass


def check_stub(data):
    if not data:
        raise ReleaseError("stub: empty")
    if STUB_ADDR + len(data) > IMAGE_ADDR:
        raise ReleaseError(f"stub: {len(data)} bytes run into the kernel's slot at {IMAGE_ADDR:#010x}")
    head = data[:IMAGE_DEF_SCAN]
    words = struct.unpack_from(f"<{len(head) // 4}I", head)
    if IMAGE_DEF_START not in words:
        raise ReleaseError("stub: no IMAGE_DEF block start in its first 4 KiB; the boot ROM would not start it")


def slot_length(name, data, lo, hi, flags=0):
    if len(data) < 4:
        raise ReleaseError(f"{name}: no length word")
    (word,) = struct.unpack_from("<I", data)
    n = word & ~flags
    if n % 4 or not lo <= n <= hi:
        raise ReleaseError(f"{name}: length {n} is outside {lo}-{hi} or not whole words")
    if len(data) != 4 + n:
        raise ReleaseError(f"{name}: the length word says {n} bytes, the file has {len(data) - 4}")
    return word


def check_image(data):
    word = slot_length("image", data, IMAGE_MIN, IMAGE_MAX, IMAGE_IN_PLACE)
    return {"in_place": bool(word & IMAGE_IN_PLACE)}


def check_userland(data):
    slot_length("userland", data, 124, USERLAND_MAX)    # P2NUX_INITRD_MIN
    if data[4:12] != b"-rom1fs-":
        raise ReleaseError("userland: the slot does not hold a romfs")
    return {}


REGIONS = (("stub", STUB_ADDR, check_stub), ("image", IMAGE_ADDR, check_image),
           ("userland", USERLAND_ADDR, check_userland))


def sha(data):
    return hashlib.sha256(data).hexdigest()


def region_bytes(page_map, addr, n):
    out = bytearray()
    for page in range(addr - addr % uf2.PAGE, addr + n, uf2.PAGE):
        if page not in page_map:
            raise ReleaseError(f"the UF2 does not write the page at {page:#010x}")
        out += page_map[page]
    off = addr % uf2.PAGE
    return bytes(out[off:off + n])


def check_file(data, regions):
    """Every region of the manifest read back from the UF2 file's bytes, by its length and digest."""
    page_map = uf2.image(uf2.read(data))
    for r in regions:
        got = sha(region_bytes(page_map, int(r["address"], 16), r["bytes"]))
        if got != r["sha256"]:
            raise ReleaseError(f"{r['name']}: the UF2 holds {got}, the manifest {r['sha256']}")
    wanted = {p for r in regions
              for p in range(int(r["address"], 16), int(r["address"], 16) + r["bytes"], uf2.PAGE)}
    if set(page_map) != wanted:
        raise ReleaseError("the UF2 writes pages no region accounts for")


def build(out, inputs, manifest=None):
    regions, segs = [], []
    for name, addr, check in REGIONS:
        path = Path(inputs[name])
        data = path.read_bytes()
        extra = check(data) or {}
        regions.append({"name": name, "address": f"{addr:#010x}", "bytes": len(data), "sha256": sha(data),
                        "input": path.name, **extra})     # the file's name only: a build host's paths stay off it
        segs.append((addr, data))
    data = uf2.write(uf2.pages(segs))
    check_file(data, regions)
    out = Path(out)
    manifest = Path(manifest) if manifest else out.with_suffix(".json")
    for p in (out, manifest):
        if p.exists():
            raise ReleaseError(f"{p} exists; a release file is not overwritten")
    out.write_bytes(data)
    record = {"tool": "tools/release.py", "uf2": out.name, "uf2_bytes": len(data), "uf2_sha256": sha(data),
              "blocks": len(data) // uf2.BLOCK, "regions": regions}
    manifest.write_text(json.dumps(record, indent=1) + "\n")
    return record, manifest


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="write the release UF2 and its manifest")
    b.add_argument("out")
    b.add_argument("--stub", required=True)
    b.add_argument("--image", required=True, help="Image.flash, tools/pack-image-flash.py's")
    b.add_argument("--userland", required=True, help="userland.slot, tools/userland.py's")
    b.add_argument("--manifest")
    c = sub.add_parser("check", help="check a release UF2 against its manifest")
    c.add_argument("file")
    c.add_argument("manifest", nargs="?")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "build":
            rec, man = build(args.out, {"stub": args.stub, "image": args.image, "userland": args.userland},
                             args.manifest)
        else:
            path = Path(args.file)
            man = Path(args.manifest) if args.manifest else path.with_suffix(".json")
            rec = json.loads(man.read_text())
            data = path.read_bytes()
            if sha(data) != rec["uf2_sha256"]:
                raise ReleaseError(f"{path}: SHA-256 {sha(data)}, the manifest {rec['uf2_sha256']}")
            check_file(data, rec["regions"])
    except (ReleaseError, uf2.Uf2Error, OSError) as e:
        sys.exit(f"release.py: {e}")
    for r in rec["regions"]:
        print(f"{r['name']:9} {r['address']} {r['bytes']:>9} bytes  sha256 {r['sha256']}")
    print(f"{args.cmd == 'build' and args.out or args.file}: {rec['blocks']} blocks, sha256 {rec['uf2_sha256']} "
          f"({man}); every region read back equal")


if __name__ == "__main__":
    main()
