#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Build the owned boot stub's images with the repo's own GCC, freestanding: no C library, no libgcc, no SDK. Linking
without them is the proof that nothing needs them.

    python3 tools/stub-build.py first-light      # the step 2 test image, in place in flash
    python3 tools/stub-build.py first-light-ram  # the same, run from SRAM: picotool loads the ELF from BOOTSEL

Writes $P2NUX_BUILD/stub/<image>/<image>.{elf,map}, for a flash image also .bin and .uf2 (tools/uf2.py's, at
0x10000000), and prints each file's SHA-256 and the image's size. The ELF is the same bytes from any working directory
and any toolchain install path: the compiler runs in the repository, whose path is mapped to ".", and the toolchain's
prefix is mapped to "/toolchain", so neither reaches the debug information. The .map names the objects by their
absolute paths in the workspace."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

TOOLS = Path(__file__).resolve().parent
STUB = TOOLS.parent / "boot/stub"
sys.path.insert(0, str(TOOLS))
from bench import paths  # noqa: E402

FIRST_LIGHT = ["start.c", "clocks.c", "leds.c", "rom.c", "usbd.c", "usb_desc.c", "fmt.c", "libc.c", "first_light.c"]
IMAGES = {                              # name: (sources, linker script, in flash)
    "first-light": (FIRST_LIGHT, "stub.ld", True),
    "first-light-ram": (FIRST_LIGHT, "stub-ram.ld", False),
}
CFLAGS = ["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-mno-fdpic", "-fno-pic", "-ffreestanding", "-Os",
          "-std=c11", "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-fdata-sections", "-g",
          f"-ffile-prefix-map={TOOLS.parent}=."]
LDFLAGS = ["-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments"]
FLASH = 0x10000000


def run(*cmd):
    subprocess.run([str(c) for c in cmd], check=True, cwd=TOOLS.parent)


def toolchain_map(gcc):
    """-ffile-prefix-map for the toolchain's install prefix, as reached through PATH and as resolved: the compiler
    records its own headers' directories by the resolved path, and a symlinked workspace reaches it by another."""
    found = shutil.which(gcc)
    if not found:
        raise SystemExit(f"no cross compiler at {gcc}")
    prefixes = dict.fromkeys(str(p.parent.parent) for p in (Path(found).absolute(), Path(found).resolve()))
    return [f"-ffile-prefix-map={prefix}=/toolchain" for prefix in prefixes]


def build(name):
    cross = paths.cross_prefix()
    out = paths.build_path("stub", name)
    out.mkdir(parents=True, exist_ok=True)
    sources, script, in_flash = IMAGES[name]
    cflags = CFLAGS + toolchain_map(cross + "gcc")
    objs = []
    for src in sources:
        obj = out / (Path(src).stem + ".o")
        run(cross + "gcc", *cflags, "-I", STUB, "-c", STUB / src, "-o", obj)
        objs.append(obj)
    elf, binary, uf2, map_ = (out / f"{name}.{ext}" for ext in ("elf", "bin", "uf2", "map"))
    run(cross + "gcc", *cflags, *LDFLAGS, f"-L{STUB}", "-T", STUB / script, f"-Wl,-Map={map_}", *objs, "-o", elf)
    outputs = [elf]
    if in_flash:
        run(cross + "objcopy", "-O", "binary", "--only-section=.text", "--only-section=.data", elf, binary)
        run(sys.executable, TOOLS / "uf2.py", "write", uf2, f"{FLASH:#x}:{binary}")
        outputs += [binary, uf2]
    for f in outputs:
        print(f"{hashlib.sha256(f.read_bytes()).hexdigest()}  {f}")
    sizes = subprocess.run([cross + "size", "-A", str(elf)], check=True, capture_output=True, text=True).stdout
    print(sizes.strip())
    return outputs[-1]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", choices=sorted(IMAGES))
    build(ap.parse_args(argv).image)


if __name__ == "__main__":
    main()
