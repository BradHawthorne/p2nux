# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/embed-fruitjam-dtb.py: the stub's embedded device tree is the board's DTS, compiled."""
import importlib.util
from pathlib import Path
import shutil
import struct
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent
spec = importlib.util.spec_from_file_location("embed_dtb", TOOLS / "embed-fruitjam-dtb.py")
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)
DTS = REPO / "kernel/files/arch/arm/boot/dts/fruitjam-minimal.dts"
HEADER = REPO / "boot/stub/fruitjam_minimal_dtb.h"


def need_dtc():
    if not shutil.which("dtc"):
        raise unittest.SkipTest("no dtc")


class Embedded(unittest.TestCase):
    def test_the_header_is_the_dts_compiled(self):
        need_dtc()
        self.assertEqual(HEADER.read_text(), E.render(E.compile_dts(DTS)))

    def test_a_changed_dts_gives_another_header(self):
        need_dtc()
        with tempfile.TemporaryDirectory() as d:
            planted = Path(d) / "b.dts"
            planted.write_text(DTS.read_text().replace("init=/init", "init=/init quiet"))
            self.assertNotEqual(HEADER.read_text(), E.render(E.compile_dts(planted)))

    def test_the_seed_slot_is_nops_and_the_digest_zeros(self):
        need_dtc()
        dtb = E.compile_dts(DTS)
        prop, _nameoff, image, _initrd, timeline = E.seed_slot(dtb)
        self.assertEqual(struct.unpack_from(">I", dtb, prop)[0], E.FDT_NOP)
        self.assertEqual(bytes(dtb[image:image + 32]), bytes(32))
        self.assertEqual(bytes(dtb[timeline:timeline + 32]), bytes(32))


if __name__ == "__main__":
    unittest.main()
