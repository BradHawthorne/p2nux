#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""The RP2350 USB device's double-buffer arithmetic, compiled from layer 04's rp2350_udc_dbuf.h. One half of a buffer control word, the whole word for one or two halves
(buffer 1 in the upper 16 bits with the other PID, the selector's reset on a fresh arm), the half the controller
says to handle, a half's length, and the DPRAM pairs inside the device's kilobyte."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HEADER = REPO / "kernel/files/drivers/usb/gadget/udc/rp2350_udc_dbuf.h"

HARNESS = r"""
#include <stdio.h>
#include "rp2350_udc_dbuf.h"
int main(void)
{
	printf("half_out 0x%04x\n", (unsigned)udc_dbuf_half(64, 0, 0));
	printf("half_in1 0x%04x\n", (unsigned)udc_dbuf_half(64, 1, 1));
	printf("half_zlp 0x%04x\n", (unsigned)udc_dbuf_half(0, 0, 1));
	printf("in_pair 0x%08x\n", (unsigned)udc_dbuf_ctrl(64, 64, 0, 1, 2, 1));
	printf("in_pair_d1 0x%08x\n", (unsigned)udc_dbuf_ctrl(64, 7, 1, 1, 2, 0));
	printf("in_one 0x%08x\n", (unsigned)udc_dbuf_ctrl(10, 0, 1, 1, 1, 1));
	printf("out_pair 0x%08x\n", (unsigned)udc_dbuf_ctrl(64, 64, 0, 0, 2, 1));
	printf("which %u %u %u %u\n", udc_dbuf_which(0x0u, 2), udc_dbuf_which(0x4u, 2), udc_dbuf_which(0x4u, 3),
	       udc_dbuf_which(0xffffffffu, 5));
	printf("len %u %u\n", udc_dbuf_len(0x6025d440u, 0), udc_dbuf_len(0x6025d440u, 1));
	printf("layout 0x%x 0x%x 0x%x 0x%x\n", UDC_DBUF_IN_OFF, UDC_DBUF_OUT_OFF, UDC_DBUF_INT_OFF, UDC_DBUF_END);
	return 0;
}
"""


def results():
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host C compiler")
    if not HEADER.exists():
        raise AssertionError(f"{HEADER.relative_to(REPO)} is missing")
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "h.c", Path(d) / "h"
        src.write_text(HARNESS)
        subprocess.run([cc, "-std=c99", "-Wall", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover",
                        "-I", str(HEADER.parent), str(src), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    return {line.split(" ", 1)[0]: line.split(" ", 1)[1] for line in out.splitlines()}


class DoubleBufferTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.r = results()

    def test_an_out_half_is_its_length_available_and_last(self):
        self.assertEqual(self.r["half_out"], "0x4440")

    def test_a_filled_in_half_with_data1_adds_full_and_the_pid(self):
        self.assertEqual(self.r["half_in1"], "0xe440")

    def test_a_zero_length_in_half_is_still_armed(self):
        self.assertEqual(self.r["half_zlp"], "0xc400")

    def test_a_fresh_in_pair_is_data0_then_data1_with_the_selector_reset(self):
        self.assertEqual(self.r["in_pair"], "0xe440d440")

    def test_a_running_pair_starting_at_data1_puts_data0_in_buffer_1_and_no_reset(self):
        self.assertEqual(self.r["in_pair_d1"], "0xc407e440")

    def test_one_half_leaves_buffer_1_empty(self):
        self.assertEqual(self.r["in_one"], "0x0000f40a")

    def test_an_out_pair_has_no_full_bits(self):
        self.assertEqual(self.r["out_pair"], "0x64405440")

    def test_the_half_to_handle_is_the_endpoints_bit_of_buff_cpu_should_handle(self):
        self.assertEqual(self.r["which"], "0 1 0 1")

    def test_a_halfs_length_is_its_ten_bits(self):
        self.assertEqual(self.r["len"], "64 37")

    def test_the_pairs_fit_the_devices_kilobyte(self):
        # bulk IN 0x180-0x1ff, interrupt 0x200, bulk OUT 0x240-0x2bf; the endpoints end at 0x2c0 of 0x400
        self.assertEqual(self.r["layout"], "0x180 0x240 0x200 0x2c0")


if __name__ == "__main__":
    unittest.main()
