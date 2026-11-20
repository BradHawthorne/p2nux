# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/rp2350.h against the RP2350 datasheet it cites (the build boot/stub/rp2350-datasheet.pin.json pins), read
by a parser of the datasheet's own text that shares nothing with how the header was written. Every define is checked:
  - BLOCK_BASE against every place the datasheet gives the base: the address map's "BLOCK_BASE 0x..." lines and each
    chapter's "registers start at a base address of ...";
  - BLOCK_REG against the offset under the "BLOCK: REG Register" heading, and for a register array its first offset;
    BLOCK_STEM_STRIDE against the spacing of the array, or of the run of registers STEM0, STEM1, ...;
  - BLOCK_REG_FIELD, a BIT(n) or a GENMASK(h, l), against the field's row in that register's table, and
    BLOCK_REG_FIELD_NAME against the field's values, in a table's rows or in its prose;
  - BLOCK_STEM_FIELD (STEM a register's name without its number, as GPIO for GPIO32) against the same field in every
    register of that run;
  - the atomic aliases, a block's write password, the USB DPRAM's layout and the boot ROM's pointers, functions and
    flags against their sections.
A register the datasheet describes twice must agree in both places. A define the parser cannot place fails, so
nothing in the header goes unchecked, and every register names its table (checked) and the stub's step whose board
measurement settles it. The check is shown to fail: every define with its value, or its table, changed is refused.
Skipped without the datasheet's text (the pin says where it lives); a text, or a PDF, other than the pinned one fails.
This holds the header to the datasheet; the board settles the datasheet."""
import hashlib
import json
from pathlib import Path
import re
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1]
STUB = TOOLS.parent / "boot/stub"
sys.path.insert(0, str(TOOLS))
from bench import paths  # noqa: E402

PIN = json.loads((STUB / "rp2350-datasheet.pin.json").read_text())

BASE = re.compile(r"^\s*([A-Z][A-Z0-9_]*)_BASE\s+(0x[0-9a-fA-F]+)\s*$")
BASE_PROSE = re.compile(r"start at a base address of (0x[0-9a-fA-F]+) ?[,(] ?defined as ([A-Z][A-Z0-9_]*)_BASE in "
                        r"(?:the )?(?:Pico )?SDK")
HEADING = re.compile(r"^([A-Z][A-Z0-9_]*): ([A-Z][A-Z0-9_]*)(?:… ([A-Z][A-Z0-9_]*))? Registers?$")
OFFSET = re.compile(r"^Offsets? (0x[0-9a-fA-F]+)(?:… (0x[0-9a-fA-F]+)| \+ 𝑘 × (0x[0-9a-fA-F]+), 𝑘 = (\d+)…(\d+))?\s*$")
FIELD_ROW = re.compile(r"^\s{0,3}(\d{1,2})(?::(\d{1,2}))?\s+([A-Z][A-Z0-9_]*)(?=:|\s|$)")
ENUM_ROW = re.compile(r"^\s{5,}(0x[0-9a-fA-F]+|\d+)\s+([A-Za-z0-9][A-Za-z0-9_]*)(?:\s+\S.*)?$")
WIDTH_PROSE = re.compile(r"\bb([01]+) = (\d+) bits\b")                  # "b11 = 8 bits" (UARTLCR_H WLEN)
VOLTAGE_ROW = re.compile(r"^\s{5,}([01]{5}) - (\d)\.(\d\d)V\b")         # "01111 - 1.30V" (VREG VSEL)
KEY_PROSE = re.compile(r"\bwrite (0x[0-9a-fA-F]+) to ([A-Z][A-Z0-9_]*)\b")  # "write 0x05FA to VECTKEY" (AIRCR)
WRITE_KEY_PROSE = re.compile(r"require a password \( (0x[0-9a-fA-F]+) \) to be written to the top 16 bits")
NOISE = re.compile(r"^(\S.*\s{8,}\d{1,4}|RP2350 Datasheet)\s*$")      # page headers and footers
ALIAS = re.compile(r"Addr \+ (0x[0-9a-f]+) : atomic (XOR|bitmask set|bitmask clear) on write")
ROM_POINTER = re.compile(r"^\s*(0x[0-9a-fA-F]+)\s+16-bit pointer\s+Pointer to a helper function \( "
                         r"rom_table_lookup_(val|entry)\(\) \)")
DPRAM_ROW = re.compile(r"^\s*(0x[0-9a-f]+)\s+(Setup packet|EP(\d+) (in|out) (control|buffer control)"
                       r"|(?:Optional )?EP0 buffer (\d)|Data buffers)\b")
DEFINE = re.compile(r"^#define\s+([A-Z][A-Z0-9_]*)(\()?\s*(.*?)\s*(?:/\*(.*?)\*/)?\s*$")
SECTION = re.compile(r"^(\d+(?:\.\d+)+)\. (\S.*?)\s*$")
TABLE = re.compile(r"^Table (\d+)\.\s*$")
LAYOUT_ROW = re.compile(r"^\s(\d{1,2})(?::(\d{1,2}))?\s{2,}(\S.*?)\s*$")
ROM_CODE = re.compile(r"^Code: '(.)' , '(.)'\s*$")
ROM_FLAG = re.compile(r"^\s*[•◦-]\s+(0x[0-9a-fA-F]+) : ([A-Z][A-Z0-9_]*)\b")
ENUM_PROSE = re.compile(r"\b([A-Za-z][A-Za-z0-9]*) = (\d+)\b")
CITATION = re.compile(r"\bTable (\d+), step ([2-5])\b")
HELPERS = {"BIT", "GENMASK", "FIELD_PREP", "FIELD_GET"}     # the only function-like macros: they hold no fact
# Registers the datasheet lays out only in prose tables (12.7.3.7.3 and 12.7.3.7.4): their fields have no names
# there, so each of our names is tied to the words its row starts with.
LAYOUTS = {
    "USB_EP_CTRL": ("Endpoint control register layout", {
        "ENABLE": "Endpoint enable",
        "DOUBLE_BUFFERED": "Single buffered (64 bytes) = 0, Double buffered",
        "IRQ_EVERY_BUFFER": "Enable interrupt for every transferred buffer",
        "IRQ_EVERY_2_BUFFERS": "Enable interrupt for every 2 transferred buffers",
        "TYPE": "Endpoint Type:",
        "IRQ_ON_STALL": "Interrupt on STALL",
        "IRQ_ON_NAK": "Interrupt on NAK",
        "BUFFER": "Address base offset in DPSRAM",
    }),
    "USB_BUF_CTRL": ("Buffer control register layout", {
        "FULL": "Buffer 0 full.",
        "LAST": "Last buffer of transfer for buffer 0.",
        "DATA1": "Data PID for buffer 0",
        "RESET_SEL": "Reset buffer select to buffer 0",
        "STALL": "Send STALL for device",
        "AVAILABLE": "Buffer 0 available.",
        "LEN": "Buffer 0 transfer length.",
    }),
}


def number(text):
    return int(text.rstrip("uUlL"), 0)


def trailing_number(name):
    return int(re.search(r"(\d+)(?=_|$)", name).group(1))


class Datasheet:
    """What the datasheet's text says, parsed once."""

    def __init__(self, text):
        lines = [line for line in text.splitlines() if not NOISE.match(line)]
        self.bases = {}
        self.prose_bases = {}   # each chapter's own "registers start at a base address of ..."
        for m in BASE_PROSE.finditer(re.sub(r"\s+", " ", "\n".join(lines))):
            self.prose_bases.setdefault(m.group(2), set()).add(int(m.group(1), 16))
        # (block, name) -> one entry per place the register is described:
        #   {"offset", "table", "fields": {name: (hi, lo)}, "enums": {field: {name: value}}}
        self.registers = {}
        self.arrays = {}        # (block, first) -> (first_offset, stride, count)
        self.aliases = {}
        self.passwords = {}     # block -> the password, in place in the top 16 bits
        self.rom = {}
        self.dpram = {}         # name -> (offset, table)
        self.layouts = {}       # caption -> [(hi, lo, words)]
        self.rom_codes = {}     # ROM function -> code
        self.rom_flags = {}     # ROM function -> {flag: value}
        captions = {caption for caption, _ in LAYOUTS.values()}
        current = field = layout = rom_fn = table = None
        section = ""
        for i, line in enumerate(lines):
            m = SECTION.match(line)
            if m:
                current = layout = None
                section = m.group(2)
                rom_fn = m.group(2) if m.group(1).startswith("5.4.8.") and re.fullmatch(r"[a-z0-9_]+", m.group(2)) \
                    else None
                continue
            m = TABLE.match(line)
            if m:
                table = int(m.group(1))
                if i + 1 < len(lines) and lines[i + 1].strip() in captions:
                    layout = self.layouts.setdefault(lines[i + 1].strip(), [])
                    continue
                if current is not None and current["table"] is None:
                    current["table"] = table
            if layout is not None:
                m = LAYOUT_ROW.match(line)
                if m:
                    a, b = int(m.group(1)), int(m.group(2)) if m.group(2) else int(m.group(1))
                    layout.append((max(a, b), min(a, b), re.sub(r"\s+", " ", m.group(3))))
                continue
            if rom_fn:
                m = ROM_CODE.match(line)
                if m:
                    self.rom_codes.setdefault(rom_fn, ord(m.group(2)) << 8 | ord(m.group(1)))
                m = ROM_FLAG.match(line)
                if m:
                    self.rom_flags.setdefault(rom_fn, {}).setdefault(m.group(2), int(m.group(1), 16))
            m = BASE.match(line)
            if m:
                self.bases.setdefault(m.group(1), int(m.group(2), 16))
                continue
            m = WRITE_KEY_PROSE.search(line)
            if m:
                block = re.search(r"\(([A-Z][A-Z0-9_]*)\)", section)
                if block:
                    self.passwords.setdefault(block.group(1), int(m.group(1), 16) << 16)
            m = HEADING.match(line)
            o = OFFSET.match(lines[i + 1]) if m and i + 1 < len(lines) else None
            if o:
                block, first, last = m.groups()
                offset = int(o.group(1), 16)
                current = {"offset": offset, "table": None, "fields": {}, "enums": {}}
                self.registers.setdefault((block, first), []).append(current)
                field = None
                if last and o.group(2):
                    count = trailing_number(last) - trailing_number(first) + 1
                    self.arrays[(block, first)] = (offset, (int(o.group(2), 16) - offset) // (count - 1), count)
                elif last and o.group(3):
                    count = int(o.group(5)) - int(o.group(4)) + 1
                    self.arrays[(block, first)] = (offset, int(o.group(3), 16), count)
                continue
            if current is not None:
                m = FIELD_ROW.match(line)
                if m:
                    hi = int(m.group(1))
                    lo = int(m.group(2)) if m.group(2) else hi
                    field = m.group(3)
                    if field != "Reserved":
                        current["fields"].setdefault(field, (hi, lo))
                if field and field != "Reserved":
                    enums = current["enums"].setdefault(field, {})
                    e = ENUM_ROW.match(line)
                    if e and not m:
                        enums.setdefault(e.group(2).upper(), number(e.group(1)))
                    for w in WIDTH_PROSE.finditer(line):
                        enums.setdefault(w.group(2), int(w.group(1), 2))
                    v = VOLTAGE_ROW.match(line)
                    if v:
                        enums.setdefault(f"{v.group(2)}_{v.group(3)}V", int(v.group(1), 2))
                    k = KEY_PROSE.search(line)
                    if k and k.group(2) == field:
                        enums.setdefault("WRITE", int(k.group(1), 16))
                if m:
                    continue
            m = ALIAS.search(line)
            if m:
                self.aliases.setdefault(m.group(2), int(m.group(1), 16))
            m = ROM_POINTER.match(line)
            if m:
                self.rom.setdefault(m.group(2), int(m.group(1), 16))     # the first table is the Arm one
            m = DPRAM_ROW.match(line)
            if m:
                if m.group(3):
                    key = f"EP{m.group(3)}_{m.group(4).upper()}_{m.group(5).upper().replace(' ', '_')}"
                elif m.group(6):
                    key = f"EP0_BUFFER_{m.group(6)}"
                else:
                    key = m.group(2).upper().replace(" ", "_")          # SETUP_PACKET, DATA_BUFFERS
                self.dpram.setdefault(key, (int(m.group(1), 16), table))

    def reg(self, block, name):
        """The register's first description."""
        return self.registers[(block, name)][0]


def pinned(path, sha256, size):
    """The file's bytes if they are the pinned ones; any other file fails, so a new build cannot pass unnoticed."""
    data = path.read_bytes()
    found = hashlib.sha256(data).hexdigest()
    if (found, len(data)) != (sha256, size):
        raise AssertionError(f"{path} is not the pinned file: sha256 {found}, {len(data)} bytes; the pin holds "
                             f"{sha256}, {size}. A new datasheet build moves the pin, and the header is checked "
                             f"against its text in the same change.")
    return data


def datasheet_text():
    path = paths.expand(PIN["text"])
    if not path.is_file():
        raise unittest.SkipTest(f"no datasheet text at {path} (pdftotext -layout of {PIN['archive']})")
    return pinned(path, PIN["text_sha256"], PIN["text_bytes"]).decode()


def header_defines():
    """Every #define in the header: (name, value, comment), and the names of its function-like macros."""
    out, macros = [], set()
    for line in (STUB / "rp2350.h").read_text().splitlines():
        m = DEFINE.match(line)
        if not m:
            continue
        if m.group(2):
            macros.add(m.group(1))
        elif m.group(1) != "P2NUX_RP2350_H":
            out.append((m.group(1), m.group(3), (m.group(4) or "").strip()))
    return out, macros


def value(text):
    """A define's value: a number, BIT(n) or GENMASK(h, l). Anything else is not a datasheet fact."""
    m = re.fullmatch(r"BIT\((\d+)\)", text)
    if m:
        return ("bits", int(m.group(1)), int(m.group(1)))
    m = re.fullmatch(r"GENMASK\((\d+),\s*(\d+)\)", text)
    if m:
        return ("bits", int(m.group(1)), int(m.group(2)))
    try:
        return ("number", number(text))
    except ValueError:
        return ("other", text)


def mutants(raw, comment):
    """The define with one fact changed: its value (an offset stays word-aligned), then its table."""
    kind, *v = value(raw)
    if kind == "bits" and raw.startswith("BIT"):
        yield f"BIT({(v[0] + 1) % 32})", comment
    elif kind == "bits":
        h, low = v
        yield (f"GENMASK({h}, {low + 1})" if h > low else f"GENMASK({h + 1}, {low})"), comment
    elif kind == "number":
        yield hex(v[0] + (4 if v[0] >= 0x10 else 1)), comment
    m = CITATION.search(comment)
    if m:
        yield raw, comment.replace(f"Table {m.group(1)}", f"Table {int(m.group(1)) + 1}", 1)


class Pin(unittest.TestCase):
    """The pin names one build: the text the parser reads, and the PDF it came from when that is kept too."""

    def test_the_text_is_the_pinned_text(self):
        self.assertTrue(datasheet_text())

    def test_the_pdf_is_the_pinned_build(self):
        path = paths.expand(PIN["archive"])
        if not path.is_file():
            self.skipTest(f"no datasheet PDF at {path}")
        self.assertTrue(pinned(path, PIN["sha256"], PIN["bytes"]))


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.ds = Datasheet(datasheet_text())


class ParserReadsTheDatasheet(Base):
    """The parser itself, on facts read by eye from build 80d627281ed5 (sections 2.1.3, 2.2, 3.7.5, 5.4.1,
    5.4.8.17, 5.4.8.24, 6.3, 6.4, 8.1.7, 8.2.8, 9.11, 12.1.8, 12.6.10, 12.7.3.7, 12.7.5, 12.13.5 and 12.14.6)."""

    def test_known_facts(self):
        ds = self.ds
        self.assertEqual(ds.bases["XOSC"], 0x40048000)
        self.assertEqual(ds.bases["USBCTRL_REGS"], 0x50110000)
        self.assertNotIn("TRNG", ds.bases)                      # not in 2.2's address map
        self.assertEqual(ds.prose_bases["TRNG"], {0x400F0000})
        self.assertEqual(ds.prose_bases["PPB"], {0xE0000000})
        self.assertEqual(ds.prose_bases["USBCTRL_REGS"], {ds.bases["USBCTRL_REGS"]})
        self.assertEqual((ds.reg("XOSC", "CTRL")["offset"], ds.reg("XOSC", "CTRL")["table"]), (0x000, 631))
        self.assertEqual(ds.reg("XOSC", "CTRL")["fields"]["ENABLE"], (23, 12))
        self.assertEqual(ds.reg("XOSC", "CTRL")["enums"]["ENABLE"], {"DISABLE": 3358, "ENABLE": 4011})
        self.assertEqual(ds.reg("XOSC", "STATUS")["fields"]["STABLE"], (31, 31))
        self.assertEqual(ds.reg("USB", "SIE_CTRL")["offset"], 0x04C)
        self.assertEqual(ds.reg("M33", "VTOR")["offset"], 0xED08)
        self.assertEqual(ds.arrays[("M33", "NVIC_ICER0")], (0xE180, 4, 2))
        self.assertEqual(ds.arrays[("DMA", "CH0_CTRL_TRIG")], (0x00C, 0x40, 16))        # "+ k × 0x40, k = 0…15"
        self.assertEqual(ds.reg("DMA", "CH0_CTRL_TRIG")["fields"]["TREQ_SEL"], (22, 17))
        self.assertEqual(ds.reg("DMA", "CH0_CTRL_TRIG")["enums"]["TREQ_SEL"]["XIP_STREAM"], 49)
        self.assertEqual(ds.reg("QMI", "DIRECT_TX")["enums"]["IWIDTH"], {"S": 0, "D": 1, "Q": 2})
        self.assertEqual(ds.reg("QMI", "M1_RFMT")["enums"]["DUMMY_LEN"]["24"], 6)        # "6 24 24 dummy bits"
        self.assertEqual(ds.reg("UART", "UARTLCR_H")["enums"]["WLEN"], {"8": 3, "7": 2, "6": 1, "5": 0})
        self.assertEqual(ds.reg("POWMAN", "VREG")["enums"]["VSEL"]["1_30V"], 0b01111)
        self.assertEqual(ds.reg("M33", "AIRCR")["enums"]["VECTKEY"], {"WRITE": 0x05FA})
        self.assertEqual(ds.passwords, {"POWMAN": 0x5AFE0000})
        self.assertEqual(ds.aliases, {"XOR": 0x1000, "bitmask set": 0x2000, "bitmask clear": 0x3000})
        self.assertEqual(ds.rom, {"val": 0x16, "entry": 0x18})
        self.assertEqual({k: ds.dpram[k][0] for k in ("SETUP_PACKET", "EP1_IN_CONTROL", "EP0_IN_BUFFER_CONTROL",
                                                      "EP15_OUT_BUFFER_CONTROL", "EP0_BUFFER_0", "EP0_BUFFER_1",
                                                      "DATA_BUFFERS")},
                         {"SETUP_PACKET": 0x0, "EP1_IN_CONTROL": 0x8, "EP0_IN_BUFFER_CONTROL": 0x80,
                          "EP15_OUT_BUFFER_CONTROL": 0xFC, "EP0_BUFFER_0": 0x100, "EP0_BUFFER_1": 0x140,
                          "DATA_BUFFERS": 0x180})
        self.assertEqual(ds.dpram["EP1_IN_CONTROL"][1], 1303)
        ep = ds.layouts["Endpoint control register layout"]
        self.assertEqual((ep[0][:2], ep[4][:2]), ((31, 31), (27, 26)))
        self.assertTrue(ep[4][2].startswith("Endpoint Type: Control = 0, Isochronous = 1, Bulk = 2, Interrupt = 3"))
        buf = ds.layouts["Buffer control register layout"]
        self.assertIn((28, 27), [r[:2] for r in buf])          # printed "27:28"
        self.assertEqual(buf[-1], (9, 0, "Buffer 0 transfer length."))
        self.assertEqual(len(ds.rom_codes), 30)
        self.assertEqual(ds.rom_codes["reboot"], ord("B") << 8 | ord("R"))
        self.assertEqual({k: ds.rom_flags["reboot"][k] for k in ("REBOOT_TYPE_BOOTSEL", "NO_RETURN_ON_SUCCESS")},
                         {"REBOOT_TYPE_BOOTSEL": 0x2, "NO_RETURN_ON_SUCCESS": 0x100})
        self.assertEqual(ds.rom_flags["get_sys_info"]["BOOT_INFO"], 0x40)
        self.assertEqual(ds.reg("CLOCKS", "CLK_REF_CTRL")["enums"]["SRC"]["XOSC_CLKSRC"], 2)
        self.assertEqual([p["table"] for p in ds.registers[("POWMAN", "VREG")]], [513])


class Header(Base):
    def setUp(self):
        if not (STUB / "rp2350.h").is_file():
            self.fail("boot/stub/rp2350.h is missing")
        self.defines, self.macros = header_defines()
        self.blocks = sorted({b for b, _ in self.ds.registers}, key=len, reverse=True)

    def cited(self, name, comment, tables):
        m = CITATION.search(comment)
        self.assertIsNotNone(m, f"{name} names its table and its step ('Table N, step S')")
        self.assertIn(int(m.group(1)), tables, f"{name}: Table {m.group(1)} is not where the datasheet gives it")

    def agreed(self, name, facts):
        """The one value every place gives; it fails when there is none or they differ."""
        self.assertTrue(facts, f"{name}: not in the datasheet")
        self.assertEqual(len(set(facts)), 1, f"{name}: the datasheet's places differ: {sorted(set(facts))}")
        return facts[0]

    def place(self, name, raw, comment):
        """Check one define against the datasheet; return what it is, or raise."""
        kind, *v = value(raw)
        aliases = {"REG_ALIAS_XOR": "XOR", "REG_ALIAS_SET": "bitmask set", "REG_ALIAS_CLR": "bitmask clear"}
        if name in aliases:
            self.assertEqual((kind, v[0]), ("number", self.ds.aliases[aliases[name]]), name)
            return "alias"
        if name in ("ROM_TABLE_LOOKUP_VAL", "ROM_TABLE_LOOKUP_ENTRY"):
            self.assertEqual((kind, v[0]), ("number", self.ds.rom[name.rsplit("_", 1)[1].lower()]), name)
            return "rom"
        if name.endswith("_PASSWORD") and name[:-len("_PASSWORD")] in self.ds.passwords:
            self.assertEqual((kind, v[0]), ("number", self.ds.passwords[name[:-len("_PASSWORD")]]), name)
            return "password"
        if name.startswith("USB_DPRAM_"):
            key = name[len("USB_DPRAM_"):]
            self.assertIn(key, self.ds.dpram, name)
            self.cited(name, comment, {self.ds.dpram[key][1]})
            self.assertEqual((kind, v[0]), ("number", self.ds.dpram[key][0]), name)
            return "dpram"
        for prefix, (caption, fields) in LAYOUTS.items():
            if not name.startswith(prefix + "_"):
                continue
            rest = name[len(prefix) + 1:]
            for f in sorted(fields, key=len, reverse=True):
                if rest != f and not rest.startswith(f + "_"):
                    continue
                rows = [r for r in self.ds.layouts[caption] if r[2].startswith(fields[f])]
                self.assertEqual(len(rows), 1, f"{name}: the row starting {fields[f]!r} in {caption}")
                hi, lo, words = rows[0]
                if rest == f:
                    self.assertEqual((kind, *v), ("bits", hi, lo), name)
                    return "layout field"
                enums = {k.upper(): int(n) for k, n in ENUM_PROSE.findall(words)}
                self.assertIn(rest[len(f) + 1:], enums, name)
                self.assertEqual((kind, v[0]), ("number", enums[rest[len(f) + 1:]]), name)
                return "layout value"
            raise AssertionError(f"{name}: not a field of {caption} this test names")
        if name.startswith("ROM_FUNC_"):
            self.assertIn(name[len("ROM_FUNC_"):].lower(), self.ds.rom_codes, name)
            self.assertEqual((kind, v[0]), ("number", self.ds.rom_codes[name[len("ROM_FUNC_"):].lower()]), name)
            return "rom code"
        for fn, flags in self.ds.rom_flags.items():
            stem = fn.upper() + "_"
            flag = name[len("ROM_"):] if name.startswith("ROM_" + stem) else None
            if flag not in flags and flag and flag[len(stem):] in flags:
                flag = flag[len(stem):]          # ROM_REBOOT_NO_RETURN_ON_SUCCESS: reboot's NO_RETURN_ON_SUCCESS
            if flag in flags:
                self.assertEqual((kind, v[0]), ("number", flags[flag]), name)
                return "rom flag"
        if name.endswith("_BASE") and (name[:-5] in self.ds.bases or name[:-5] in self.ds.prose_bases):
            said = set(self.ds.prose_bases.get(name[:-5], set()))
            if name[:-5] in self.ds.bases:
                said.add(self.ds.bases[name[:-5]])
            self.assertEqual(kind, "number", name)
            self.assertEqual(said, {v[0]}, f"{name}: every place the datasheet gives it")
            return "base"
        for block in self.blocks:
            if not name.startswith(block + "_"):
                continue
            rest = name[len(block) + 1:]
            if rest.endswith("_STRIDE"):
                return self.stride(name, block, rest[:-len("_STRIDE")], kind, v)
            regs = sorted((r for b, r in self.ds.registers if b == block and (rest == r or rest.startswith(r + "_"))),
                          key=len, reverse=True)
            for reg in regs:
                places = self.ds.registers[(block, reg)]
                if rest == reg:
                    self.assertEqual(kind, "number", name)
                    self.assertEqual(self.agreed(name, [p["offset"] for p in places]), v[0], name)
                    self.cited(name, comment, {p["table"] for p in places})
                    return "register"
                found = self.field(name, rest[len(reg) + 1:], places, kind, v)
                if not found and any(reg in p["fields"] for p in places):
                    # a register whose one field bears its name, as FC0_SRC's: its values follow the register
                    found = self.field(name, f"{reg}_{rest[len(reg) + 1:]}", places, kind, v)
                if found:
                    return found
            found = self.family(name, block, rest, kind, v)
            if found:
                return found
        raise AssertionError(f"{name} = {raw}: not a fact this parser can find in the datasheet")

    def field(self, name, sub, places, kind, v):
        """sub as FIELD or FIELD_VALUE in the given descriptions of one register, or of a run of them."""
        fields = sorted({f for p in places for f in p["fields"] if sub == f or sub.startswith(f + "_")}, key=len,
                        reverse=True)
        for f in fields:
            if sub == f:
                self.assertEqual(kind, "bits", f"{name} is a BIT() or a GENMASK()")
                self.assertTrue(all(f in p["fields"] for p in places), f"{name}: not in every register of the run")
                self.assertEqual(tuple(v), self.agreed(name, [p["fields"][f] for p in places]), name)
                return "field"
            enum = sub[len(f) + 1:]
            facts = [p["enums"][f][enum] for p in places if enum in p["enums"].get(f, {})]
            if facts:
                self.assertEqual((kind, v[0]), ("number", self.agreed(name, facts)), name)
                return "value"
        return None

    def family(self, name, block, rest, kind, v):
        """BLOCK_STEM_FIELD[_VALUE]: the field in every register STEMn (STEMn_SUFFIX), as FUNCSEL in GPIOn_CTRL."""
        for (b, reg) in list(self.ds.registers):
            if b != block or not re.search(r"\d", reg):
                continue
            stem = re.sub(r"\d+", "", reg, count=1)
            if not rest.startswith(stem + "_"):
                continue
            run = [p for (bb, r), ps in self.ds.registers.items() if bb == block and re.search(r"\d", r) and
                   re.sub(r"\d+", "", r, count=1) == stem for p in ps]
            found = self.field(name, rest[len(stem) + 1:], run, kind, v)
            if found:
                return "run " + found
        return None

    def stride(self, name, block, stem, kind, v):
        """The spacing of the array STEM0… or of the registers STEM0, STEM1, ... each under its own heading."""
        strides = {s for (b, first), (_, s, _) in self.ds.arrays.items()
                   if b == block and re.match(re.escape(stem) + r"0(_|$)", first)}
        run = []
        while (block, f"{stem}{len(run)}") in self.ds.registers:
            run.append(self.ds.reg(block, f"{stem}{len(run)}")["offset"])
        strides |= {b - a for a, b in zip(run, run[1:])}
        self.assertEqual((kind, strides), ("number", {v[0]}), name)
        return "stride"

    def test_every_define_is_the_datasheets(self):
        failures, kinds = [], {}
        for name, raw, comment in self.defines:
            try:
                k = self.place(name, raw, comment)
                kinds[k] = kinds.get(k, 0) + 1
            except AssertionError as e:
                failures.append(str(e).splitlines()[0])
        self.assertEqual(failures, [], f"placed: {kinds}")
        self.assertTrue(kinds.get("register"), "the header defines no register")

    def test_a_changed_value_or_table_is_refused(self):
        survived = []
        for name, raw, comment in self.defines:
            for wrong, wrong_comment in mutants(raw, comment):
                try:
                    self.place(name, wrong, wrong_comment)
                except AssertionError:
                    continue
                survived.append(f"{name} {wrong} /*{wrong_comment}*/")
        self.assertEqual(survived, [], "the check let a changed define through")

    def test_function_like_macros_hold_no_fact(self):
        self.assertEqual(self.macros - HELPERS, set(), "a function-like macro would escape the datasheet check")

    def test_each_name_once(self):
        names = [n for n, _, _ in self.defines]
        self.assertEqual(sorted({n for n in names if names.count(n) > 1}), [])


if __name__ == "__main__":
    unittest.main()
