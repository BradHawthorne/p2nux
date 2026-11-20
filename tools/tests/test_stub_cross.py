# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The owned half of boot/stub, cross-compiled for the board's Cortex-M33 the way the stub will be built: freestanding,
without FDPIC, with warnings as errors. A file is owned when nothing it includes comes from the pico-sdk or from a
hosted C library, counting what it includes through the stub's own headers. The other files are the reference stub,
which the owned one replaces step by step. Each symbol an owned file needs must come from another owned file, or be
one of the four functions GCC may call in a freestanding program: memcpy, memmove, memset and memcmp (GCC's manual,
"Language Standards Supported by GCC"), or a symbol the stub's linker script defines. PENDING names what an owned file still takes from the reference stub, and the
step that ends it; an entry that is no longer true fails too, so the list stays honest. Skipped without the cross
toolchain."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
STUB = TOOLS.parent / "boot/stub"
sys.path.insert(0, str(TOOLS))
from bench import paths  # noqa: E402

FREESTANDING = {"stdint.h", "stddef.h", "stdarg.h", "stdbool.h", "stdalign.h", "stdnoreturn.h", "limits.h",
                "float.h", "iso646.h"}
GCC_NEEDS = {"memcpy", "memmove", "memset", "memcmp"}
# image_hash.c drives the SHA-256 block through sha256_block.c, still the reference's; the boot on the new base
# (the stub's step 3) brings ours
PENDING = {"image_hash.c": {"p2nux_sha_start", "p2nux_sha_put", "p2nux_sha_sum"}}
FLAGS = ["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-mno-fdpic", "-fno-pic", "-ffreestanding", "-Os",
         "-std=c11", "-Wall", "-Wextra", "-Werror"]
LINKER_SYMBOLS = {s for ld in STUB.glob("*.ld") for s in re.findall(r"^\s*(__\w+)\s*=", ld.read_text(), re.M)}
INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)


def owned(path, seen=None):
    """Whether everything the file includes is freestanding C, Linux's uapi headers, or the stub's own owned headers."""
    seen = set() if seen is None else seen
    if path in seen:
        return True
    seen.add(path)
    for kind, name in INCLUDE.findall(path.read_text()):
        if kind == '"':
            local = STUB / name
            if not local.is_file() or not owned(local, seen):
                return False
        elif not (name in FREESTANDING or name.startswith("linux/")):
            return False
    return True


def symbols(nm, obj, flag):
    out = subprocess.run([nm, flag, str(obj)], check=True, capture_output=True, text=True).stdout
    return {line.split()[-1] for line in out.splitlines() if line.strip()}


class Cross(unittest.TestCase):
    def test_the_owned_files_build_freestanding(self):
        gcc, nm = paths.cross_prefix() + "gcc", paths.cross_prefix() + "nm"
        if not shutil.which(gcc):
            raise unittest.SkipTest(f"no cross compiler at {gcc}")
        files = sorted(p for p in STUB.glob("*.c") if owned(p))
        self.assertTrue(files)
        defined, needed = set(), {}
        with tempfile.TemporaryDirectory() as d:
            for src in files:
                obj = Path(d) / (src.stem + ".o")
                r = subprocess.run([gcc, *FLAGS, "-I", str(STUB), "-c", str(src), "-o", str(obj)],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, f"{src.name}:\n{r.stderr}")
                defined |= symbols(nm, obj, "--defined-only")
                needed[src.name] = symbols(nm, obj, "-u")
        for name, syms in needed.items():
            pending = PENDING.get(name, set())
            self.assertEqual(syms - defined - GCC_NEEDS - LINKER_SYMBOLS - pending, set(), name)
            self.assertEqual(pending - (syms - defined), set(), f"{name}: PENDING lists what it no longer takes")
        self.assertEqual(set(PENDING) - set(needed), set(), "PENDING names a file that is not owned")

    def test_each_owned_header_stands_alone(self):
        """An owned header compiles by itself, so it includes what it uses (rp2350.h before any file uses it)."""
        gcc = paths.cross_prefix() + "gcc"
        if not shutil.which(gcc):
            raise unittest.SkipTest(f"no cross compiler at {gcc}")
        headers = sorted(p for p in STUB.glob("*.h") if owned(p))
        self.assertIn(STUB / "rp2350.h", headers)
        for h in headers:
            r = subprocess.run([gcc, *FLAGS, "-I", str(STUB), "-x", "c", "-fsyntax-only", "-"],
                               input=f'#include "{h.name}"\n', capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, f"{h.name}:\n{r.stderr}")


class Reproducible(unittest.TestCase):
    def test_the_elf_is_the_same_from_any_cwd_and_toolchain_path(self):
        """stub-build's ELF carries no path of the working directory, the workspace or the toolchain's install: two
        builds from different directories, the second reaching the toolchain through a symlink, are the same bytes."""
        gcc = paths.cross_prefix() + "gcc"
        found = shutil.which(gcc)
        if not found:
            raise unittest.SkipTest(f"no cross compiler at {gcc}")
        prefix = Path(found).resolve().parent.parent
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "tc").symlink_to(prefix, target_is_directory=True)
            elves = []
            linked = str(tmp / "tc/bin" / Path(paths.cross_prefix()).name)
            for ws, cwd, cross in (("ws1", tmp, paths.cross_prefix()), ("ws2", TOOLS.parent / "boot", linked)):
                env = dict(os.environ, P2NUX_BUILD=str(tmp / ws), CROSS_COMPILE=cross)
                r = subprocess.run([sys.executable, "-I", str(TOOLS / "stub-build.py"), "first-light"], cwd=cwd,
                                   env=env, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                elves.append((tmp / ws / "stub/first-light/first-light.elf").read_bytes())
            self.assertEqual(elves[0], elves[1])
            for path in (str(tmp), str(prefix), str(TOOLS.parent)):
                self.assertNotIn(path.encode(), elves[0], path)


if __name__ == "__main__":
    unittest.main()
