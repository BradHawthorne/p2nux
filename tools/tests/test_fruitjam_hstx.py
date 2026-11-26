#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Layer 11's display engine on the host, from kernel/files/drivers/video/fruitjam_hstx (fixtures in fruitjam_hstx/).

- fruitjam_hstx.c: the modes and their refresh, the per-line command lists, the frame table, row indexing, packing
  and the test patterns.
- fruitjam_hstx_text.c: glyph cells on the plane, the cursor, wrapping and the ring scroll.
- fruitjam_hstx_regs.h: the register offsets and DMA control words.
- fruitjam_hstx_keymap.c: the console's US keymap, key codes and modifiers to the bytes a terminal sends.

Each is built under ASan and UBSan, then plain at -O2. Nothing here touches the board.
"""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DRIVER = REPO / "kernel/files/drivers/video/fruitjam_hstx"
FIXTURES = Path(__file__).resolve().parent / "fruitjam_hstx"
BASE = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(DRIVER)]
BUILDS = {"sanitized": ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"], "plain": ["-O2"]}
SUITES = {
    "hstx": [FIXTURES / "test_hstx.c", DRIVER / "fruitjam_hstx.c"],
    "text": [FIXTURES / "test_text.c", DRIVER / "fruitjam_hstx_text.c", DRIVER / "fruitjam_hstx.c"],
    "regs": [FIXTURES / "test_regs.c"],
    "keymap": [FIXTURES / "test_keymap.c", DRIVER / "fruitjam_hstx_keymap.c"],
}


class Engine(unittest.TestCase):
    def run_suite(self, name):
        cc = shutil.which("gcc")
        if cc is None:
            self.skipTest("no host gcc")
        with tempfile.TemporaryDirectory() as tmp:
            for build, flags in BUILDS.items():
                binary = Path(tmp) / f"{name}-{build}"
                made = subprocess.run([cc, *BASE, *flags, *map(str, SUITES[name]), "-o", str(binary)],
                                      capture_output=True, text=True, timeout=120)
                self.assertEqual(made.returncode, 0, f"{name} ({build}) did not build:\n{made.stderr[-2000:]}")
                ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
                self.assertEqual(ran.returncode, 0, f"{name} ({build}) failed:\n{(ran.stdout + ran.stderr)[-2000:]}")

    def test_the_scanout_core(self):
        self.run_suite("hstx")

    def test_the_text_layer(self):
        self.run_suite("text")

    def test_the_register_bindings(self):
        self.run_suite("regs")

    def test_the_console_keymap(self):
        self.run_suite("keymap")


if __name__ == "__main__":
    unittest.main()
