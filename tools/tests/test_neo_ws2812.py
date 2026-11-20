# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/neo_ws2812_instr.h: the status LEDs' PIO program, decoded by the RP2350 PIO instruction set (datasheet
11.4) and run cycle by cycle on frames of words, as the state machine runs it: autopull at 24 bits, most significant
first, an OUT that stalls while the FIFO is empty. Every bit's high and low must fall inside both parts' windows
(WS2812B and SK6812MINI datasheets), and the line must be low while the program waits for data."""
import re
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[2] / "boot/stub/neo_ws2812_instr.h"
SYS_HZ = 324_000_000
WINDOWS_NS = {"T0H": (250, 450), "T1H": (650, 750), "T0L": (750, 1000), "T1L": (450, 600)}


def program():
    text = HEADER.read_text()
    words = [int(w, 16) for w in re.search(r"neo_ws2812_instructions\[\] = \{([^}]*)\}", text).group(1).split(",")]
    defines = {k: int(v) for k, v in re.findall(r"#define (NEO_\w+)\s+(\d+)u", text)}
    return words, defines


def decode(word):
    """(op, destination, operand, delay) under no side-set: the 5-bit field at 12:8 is all delay."""
    op = {0b011: "OUT", 0b101: "MOV", 0b111: "SET"}[word >> 13]
    delay = word >> 8 & 0x1F
    if op == "MOV":
        return op, word >> 5 & 7, (word >> 3 & 3, word & 7), delay
    return op, word >> 5 & 7, word & 0x1F, delay


def run(words, frame, threshold=24, idle_cycles=40):
    """The pin's level each PIO cycle while `frame` (a FIFO's words) goes out, then `idle_cycles` more."""
    fifo, osr, shifted, x, pin, pc, levels = list(frame), 0, 32, 0, 0, 0, []
    while True:
        op, dest, operand, delay = decode(words[pc])
        if op == "OUT":
            if shifted >= threshold:
                if not fifo:                      # stalled: the line holds its level
                    levels.extend([pin] * idle_cycles)
                    return levels
                osr, shifted = fifo.pop(0), 0
            assert (dest, operand) == (1, 1), "out x, 1"
            x, osr, shifted = osr >> 31 & 1, osr << 1 & 0xFFFFFFFF, shifted + 1
        elif op == "SET":
            assert dest == 0, "set pins"
            pin = operand & 1
        else:
            assert dest == 0 and operand == (0, 1), "mov pins, x"
            pin = x
        levels.extend([pin] * (1 + delay))
        pc = (pc + 1) % len(words)


def bits_of(levels):
    """Each bit as (high cycles, low cycles), split at the rising edges."""
    rises = [i for i in range(1, len(levels)) if levels[i] and not levels[i - 1]]
    if levels and levels[0]:
        rises.insert(0, 0)
    out = []
    for a, b in zip(rises, rises[1:] + [len(levels)]):
        high = next((i for i in range(a, b) if not levels[i]), b) - a
        out.append((high, b - a - high))
    return out


class NeoWs2812(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.words, cls.defines = program()
        hz = cls.defines["NEO_BIT_HZ"] * cls.defines["NEO_CYCLES_PER_BIT"]
        cls.div = SYS_HZ / hz
        cls.ns = 1e9 * cls.div / SYS_HZ

    def test_the_words_are_the_four_instructions(self):
        self.assertEqual([decode(w)[0] for w in self.words], ["OUT", "SET", "MOV", "SET"])
        self.assertEqual([hex(w) for w in self.words], ["0x6021", "0xe701", "0xa601", "0xea00"])

    def test_the_cycle_constants_are_the_programs(self):
        d = [decode(w)[3] + 1 for w in self.words]
        self.assertEqual(d[1], self.defines["NEO_HIGH_CYCLES"])
        self.assertEqual(d[2], self.defines["NEO_DATA_CYCLES"])
        self.assertEqual(d[3] + d[0], self.defines["NEO_LOW_CYCLES"])
        self.assertEqual(sum(d), self.defines["NEO_CYCLES_PER_BIT"])

    def test_the_divider_is_whole_at_the_stubs_clock(self):
        self.assertEqual(self.div, 15)

    def test_every_bit_keeps_both_parts_windows(self):
        frame = [0xA5C3_0F00, 0xFFFF_FF00, 0x0000_0000, 0x8000_0100, 0x7E81_3C00]
        levels = run(self.words, frame)
        bits = bits_of(levels)
        sent = [w >> (31 - i) & 1 for w in frame for i in range(24)]
        self.assertEqual(len(bits), len(sent))
        for i, ((high, low), bit) in enumerate(zip(bits[:-1], sent)):
            with self.subTest(bit=i, value=bit):
                for name, cycles in (("T%dH" % bit, high), ("T%dL" % bit, low)):
                    lo, hi = WINDOWS_NS[name]
                    self.assertGreaterEqual(cycles * self.ns, lo + 40, name)
                    self.assertLessEqual(cycles * self.ns, hi - 40, name)
        high, _ = bits[-1]
        self.assertEqual(high * self.ns > 500, sent[-1] == 1)   # the last bit: its high decides it

    def test_the_line_is_low_while_waiting_and_after_the_frame(self):
        self.assertEqual(run(self.words, [], idle_cycles=100), [0] * 100)
        self.assertEqual(run(self.words, [0xFF00_0000], idle_cycles=100)[-100:], [0] * 100)


if __name__ == "__main__":
    unittest.main()
