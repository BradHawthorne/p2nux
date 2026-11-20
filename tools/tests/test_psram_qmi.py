# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/psram_qmi.h: the PSRAM's register words, compiled on the host. At the stub's 324 MHz the words are
fixed numbers; at every system clock from 10 to 600 MHz the timing word keeps the part's limits (APS6404L: tCPH
18 ns, tCEM 8 us, our 96 MHz and 7 us) and each field its width."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[2] / "boot/stub/psram_qmi.h"

HARNESS = r"""
#include <stdio.h>
#include "psram_qmi.h"
int main(void)
{
	printf("fixed %08x %08x %02x %02x %08x %08x\n", PSRAM_QMI_RFMT, PSRAM_QMI_WFMT, PSRAM_QMI_RCMD, PSRAM_QMI_WCMD,
	       PSRAM_QMI_DIRECT_CSR, PSRAM_QMI_TX_ENTER_QUAD);
	printf("at324 %08x\n", psram_qmi_timing_word(324000000u));
	for (unsigned long hz = 10000000ul; hz <= 600000000ul; hz += 250000ul) {
		struct psram_qmi_timing t = psram_qmi_timing_at((uint32_t)hz);
		printf("t %lu %u %u %u %u %08x\n", hz, t.clkdiv, t.rxdelay, t.max_select, t.min_deselect,
		       psram_qmi_timing_word((uint32_t)hz));
	}
	return 0;
}
"""


def run():
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host C compiler")
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "h.c", Path(d) / "h"
        src.write_text(HARNESS)
        subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover",
                        "-I", str(HEADER.parent), str(src), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.splitlines()


class PsramWords(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        out = run()
        cls.fixed = next(line for line in out if line.startswith("fixed")).split()[1:]
        cls.at324 = next(line for line in out if line.startswith("at324")).split()[1]
        cls.rows = [tuple(int(x, 16) if i == 5 else int(x) for i, x in enumerate(line.split()[1:]))
                    for line in out if line.startswith("t ")]

    def test_the_formats_are_all_quad_with_six_wait_cycles_on_a_read(self):
        rfmt, wfmt, rcmd, wcmd, _, _ = self.fixed
        self.assertEqual((rfmt, wfmt), ("000612aa", "000012aa"))   # widths 2 (quad) x5, 8-bit prefix; 24 dummy bits
        self.assertEqual((rcmd, wcmd), ("eb", "38"))

    def test_direct_mode_sends_enter_quad_mode_slowly_on_chip_select_1(self):
        self.assertEqual(self.fixed[4:], ["02800081", "00100035"])   # CLKDIV 10, AUTO_CS1N, EN; NOPUSH | 'h35

    def test_the_stubs_clock_gives_its_timing_word(self):
        # 324 MHz: CLKDIV 4 (81 MHz), RXDELAY 4, MIN_DESELECT 4, MAX_SELECT 35, PAGEBREAK 1024, COOLDOWN 1
        self.assertEqual(self.at324, "60464404")

    def test_every_clock_keeps_the_parts_limits(self):
        self.assertGreater(len(self.rows), 2000)
        for hz, div, rx, sel, desel, word in self.rows:
            with self.subTest(hz=hz):
                self.assertLessEqual(hz / div, 96e6)                          # SCK
                self.assertEqual(rx, min(div, 7))                             # half an SCK: the falling edge
                self.assertGreaterEqual(sel, 1)                               # 0 would mean no limit
                self.assertLessEqual(sel * 64 / hz, 7e-6)                     # chip select low, within the budget
                self.assertLessEqual(sel, 63)
                if sel < 63:                                                  # and the whole budget
                    self.assertGreater((sel + 1) * 64 / hz, 7e-6)
                self.assertGreaterEqual(((div + 1) // 2 + desel) / hz, 18e-9 - 1e-15)   # tCPH
                self.assertLessEqual(desel, 31)
                if desel:                                                     # and no more than it needs
                    self.assertLess(((div + 1) // 2 + desel - 1) / hz, 18e-9)
                self.assertEqual(word, 1 << 30 | 2 << 28 | sel << 17 | desel << 12 | rx << 8 | div)


if __name__ == "__main__":
    unittest.main()
