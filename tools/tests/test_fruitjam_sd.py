#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Layer 08's SD card engine on the host, from kernel/files/drivers/block/fruitjam_sd (fixtures in fruitjam_sd/).

- The engine itself, fruitjam_sd.c as the kernel builds it, against a card model, with only the board's primitives
  replaced (fruitjam_sd/fruitjam_sd_hw.h): identification and its failures, CMD17 and CMD18 reads, CMD24 and CMD25
  writes, the CRC16 lanes, the CSD's capacity, the high-speed trial, the PIO command machine. Under ASan and UBSan.
- The PIO builders (fruitjam_sd_rx_instr.h, _tx_instr.h, _cmd_instr.h): the shipped words are their builds, and a
  timing they cannot keep builds nothing.
- The PIO programs run cycle by cycle (fruitjam_sd/pio_model.py): the receiver's words are fruitjam_sd_rx.pio's,
  every block of a stream lands exact whatever the gaps and however late the DMA is re-armed, and every build the
  builders print is held to the model's assembler and run against a card.

Nothing here touches the board; what it does not model is the wire's electrical timing and real DMA arbitration.
"""
import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DRIVER = REPO / "kernel/files/drivers/block/fruitjam_sd"
FIXTURES = Path(__file__).resolve().parent / "fruitjam_sd"
CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fno-omit-frame-pointer"]


def compiler():
    cc = shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host gcc")
    return cc


def sanitizers(cc, d):
    """ASan and UBSan when this host links them, else UBSan alone."""
    probe = Path(d) / "probe.c"
    probe.write_text("int main(void) { return 0; }\n")
    for flags in (["-fsanitize=address,undefined"], ["-fsanitize=undefined"]):
        if subprocess.run([cc, *flags, str(probe), "-o", str(Path(d) / "probe")], capture_output=True).returncode == 0:
            return flags
    return []


class Engine(unittest.TestCase):
    def test_the_engine_against_a_card_model(self):
        cc = compiler()
        with tempfile.TemporaryDirectory() as d:
            # the engine beside the host's primitives, so its "fruitjam_sd_hw.h" is the model's
            for name in ("fruitjam_sd.c", "fruitjam_sd.h"):
                shutil.copy(DRIVER / name, d)
            shutil.copy(FIXTURES / "fruitjam_sd_hw.h", d)
            exe = Path(d) / "runtime"
            subprocess.run([cc, *CFLAGS, *sanitizers(cc, d), "-fno-sanitize-recover=all", "-I", d,
                            str(FIXTURES / "runtime.c"), "-o", str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        self.assertRegex(run.stdout, r"^PASS \d+ ")


class Programs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = compiler()
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "linux").mkdir()
            (Path(d) / "linux" / "types.h").write_text("#include <stdbool.h>\n#include <stdint.h>\n"
                                                      "typedef uint16_t u16;\n")
            exe = Path(d) / "builds"
            subprocess.run([cc, *CFLAGS, *sanitizers(cc, d), "-fno-sanitize-recover=all", "-I", d,
                            "-I", str(DRIVER), str(FIXTURES / "builds.c"), "-o", str(exe)], check=True)
            cls.builds = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    def test_the_builders_make_the_shipped_words(self):
        self.assertEqual(self.builds.returncode, 0, self.builds.stderr[-2000:])

    def test_the_programs_run_cycle_by_cycle_against_a_card(self):
        self.assertEqual(self.builds.returncode, 0, self.builds.stderr[-2000:])
        sys.path.insert(0, str(FIXTURES))
        try:
            import pio_model
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                pio_model.run(self.builds.stdout)
        finally:
            sys.path.remove(str(FIXTURES))
        self.assertIn("PASS", out.getvalue())


if __name__ == "__main__":
    unittest.main()
