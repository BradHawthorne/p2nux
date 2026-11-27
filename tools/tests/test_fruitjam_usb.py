#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The Fruit Jam's PIO-USB host on the host, from kernel/files/drivers/input/fruitjam_usb (fixtures in fruitjam_usb/).

- fruitjam_usb_wire.c: CRCs, packet builders, line states and packing, timing from clk_sys, the sampling receiver
  model and the run meters' decode, the capture end rules.
- fruitjam_usb_enum.c: the configuration walker for HID boot interfaces.
- fruitjam_usb_hub.c: the hub descriptor and port status decoders and the class request bytes.
- fruitjam_usb_kbd_state.c and fruitjam_usb_sched.h: keyboard snapshot, trust and typematic; endpoint scheduling
  against the hardware frames.
- fruitjam_usb_keycode.c: HID usages as key codes, and with the console's keymap (fruitjam_hstx_keymap.c) the bytes
  a key types, against a model of the US layout in usage order.
- userspace/shell-apps/typekeys_map.h: the board's virtual-keyboard typist (typekeys) against the console's keymap,
  every character it types coming out of the console as itself.

Each is built under ASan and UBSan, then plain at -O2. Nothing here touches the board.
"""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DRIVER = REPO / "kernel/files/drivers/input/fruitjam_usb"
FIXTURES = Path(__file__).resolve().parent / "fruitjam_usb"
CONSOLE = REPO / "kernel/files/drivers/video/fruitjam_hstx"
APPS = REPO / "userspace/shell-apps"
BASE = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(DRIVER), "-I", str(CONSOLE), "-I", str(APPS)]
BUILDS = {"sanitized": ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"], "plain": ["-O2"]}
SUITES = {
    "wire": [FIXTURES / "test_wire.c", DRIVER / "fruitjam_usb_wire.c"],
    "enum": [FIXTURES / "test_enum.c", DRIVER / "fruitjam_usb_enum.c"],
    "hub": [FIXTURES / "test_hub.c", DRIVER / "fruitjam_usb_hub.c", DRIVER / "fruitjam_usb_wire.c"],
    "kbd_state": [FIXTURES / "test_kbd_state.c", DRIVER / "fruitjam_usb_kbd_state.c"],
    "keycode": [FIXTURES / "test_keycode.c", DRIVER / "fruitjam_usb_keycode.c", CONSOLE / "fruitjam_hstx_keymap.c"],
    "typekeys": [FIXTURES / "test_typekeys.c", CONSOLE / "fruitjam_hstx_keymap.c"],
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
                ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
                self.assertEqual(ran.returncode, 0, f"{name} ({build}) failed:\n{(ran.stdout + ran.stderr)[-2000:]}")

    def test_the_wire_engine(self):
        self.run_suite("wire")

    def test_the_descriptor_walker(self):
        self.run_suite("enum")

    def test_the_hub_requests(self):
        self.run_suite("hub")

    def test_the_keyboard_state_and_scheduling(self):
        self.run_suite("kbd_state")

    def test_usages_to_key_codes_to_the_console(self):
        self.run_suite("keycode")

    def test_typekeys_types_what_the_console_shows(self):
        self.run_suite("typekeys")


if __name__ == "__main__":
    unittest.main()
