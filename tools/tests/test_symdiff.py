# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""kernel-tree.py symdiff: one build may differ from another only in what an allow-list names.

A build with more in it (a development profile over a product one) may differ from the other only in symbols its
allow-list names, by pattern or by the object that defines them, and an entry that allows no difference fails the
check as well: the list names exactly what differs."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[1] / "kernel-tree.py"


def build(root, name, syms, objects=()):
    """a build's output as symdiff reads it: symbols.txt (nm -S) and object-symbols.txt (archive:object:nm -S)"""
    out = root / name
    out.mkdir()
    (out / "symbols.txt").write_text("".join(f"00001000 {size:08x} {kind} {sym}\n" for sym, kind, size in syms))
    (out / "object-symbols.txt").write_text(
        "".join(f"vmlinux.a:{obj}:00000000 {size:08x} {kind} {sym}\n" for obj, sym, kind, size in objects))
    return out


class Symdiff(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="symdiff-")
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        shared = [("shared_fn", "T", 16), ("shared_data", "D", 4)]
        self.a = build(self.tmp, "a", shared)
        self.b = build(self.tmp, "b", shared + [("dev_knob", "T", 32), ("dev_helper", "t", 8)],
                       objects=[("drivers/dev/knob.o", "dev_knob", "T", 32)])

    def symdiff(self, names=(), objects=()):
        allow = self.tmp / "allow.json"
        allow.write_text(json.dumps({"allowed_symbol_patterns": list(names), "allowed_object_patterns": list(objects)}))
        report = self.tmp / "report.json"
        got = subprocess.run([sys.executable, str(TOOL), "symdiff", str(self.a), str(self.b), "--allow", str(allow),
                              "--json-out", str(report)], capture_output=True, text=True)
        return got.returncode, json.loads(report.read_text())

    def test_exactly_what_differs_passes(self):
        rc, rep = self.symdiff(names=["dev_helper"], objects=["drivers/dev/*.o"])
        self.assertEqual((rc, rep["not_allowed"], rep["unused_patterns"]), (0, [], []))

    def test_the_allow_list_is_required(self):
        got = subprocess.run([sys.executable, str(TOOL), "symdiff", str(self.a), str(self.b)], capture_output=True,
                             text=True)
        self.assertEqual(got.returncode, 2)
        self.assertIn("--allow", got.stderr)

    def test_a_difference_not_named_fails(self):
        rc, rep = self.symdiff(objects=["drivers/dev/*.o"])
        self.assertEqual((rc, rep["not_allowed"]), (1, ["dev_helper t 8"]))

    def test_a_symbol_pattern_that_allows_nothing_fails(self):
        rc, rep = self.symdiff(names=["dev_helper", "regmap_*"], objects=["drivers/dev/*.o"])
        self.assertEqual((rc, rep["not_allowed"], rep["unused_patterns"]), (1, [], ["regmap_*"]))

    def test_an_object_pattern_that_allows_nothing_fails(self):
        rc, rep = self.symdiff(names=["dev_helper"], objects=["drivers/dev/*.o", "usr/initramfs_data.o"])
        self.assertEqual((rc, rep["unused_patterns"]), (1, ["usr/initramfs_data.o"]))


    def test_empty_or_malformed_evidence_fails(self):
        (self.a / "symbols.txt").write_text("")
        (self.b / "symbols.txt").write_text("malformed output\n")
        allow = self.tmp / "allow.json"
        allow.write_text(json.dumps({"allowed_symbol_patterns": [], "allowed_object_patterns": []}))
        got = subprocess.run([sys.executable, str(TOOL), "symdiff", str(self.a), str(self.b), "--allow", str(allow)],
                             capture_output=True)
        self.assertEqual(got.returncode, 1)
        (self.b / "symbols.txt").write_text("00001000 00000010 T shared_fn\n")
        got = subprocess.run([sys.executable, str(TOOL), "symdiff", str(self.a), str(self.b), "--allow", str(allow)],
                             capture_output=True, text=True)
        self.assertEqual(got.returncode, 1)
        self.assertIn("no sized symbol", got.stderr)


class InitcallNames(unittest.TestCase):
    """The kernel names an initcall __initcall__kmod_<mod>__<COUNTER>_<LINE>_<fn><level>,
    so an edit above late_initcall renames it. The check normalizes those two numbers, and only those: one entry per
    function, no wider."""

    def run_with(self, b_extra, names):
        holder = tempfile.TemporaryDirectory(prefix="symdiff-ic-")
        self.addCleanup(holder.cleanup)
        tmp = Path(holder.name)
        a = build(tmp, "a", [("shared_fn", "T", 16)])
        b = build(tmp, "b", [("shared_fn", "T", 16)] + b_extra)
        allow = tmp / "allow.json"
        allow.write_text(json.dumps({"allowed_symbol_patterns": names, "allowed_object_patterns": []}))
        report = tmp / "report.json"
        got = subprocess.run([sys.executable, str(TOOL), "symdiff", str(a), str(b), "--allow", str(allow),
                              "--json-out", str(report)], capture_output=True, text=True)
        return got.returncode, json.loads(report.read_text())

    def test_a_moved_line_still_matches(self):
        rc, rep = self.run_with([("__initcall__kmod_mydrv__238_399_mydrv_init7", "d", 4)],
                                ["__initcall__kmod_mydrv__238_392_mydrv_init7"])
        self.assertEqual((rc, rep["not_allowed"], rep["unused_patterns"]), (0, [], []))

    def test_a_new_initcall_still_fails(self):
        rc, rep = self.run_with([("__initcall__kmod_mydrv__238_399_mydrv_init7", "d", 4),
                                 ("__initcall__kmod_mydrv__239_420_mydrv_extra7", "d", 4)],
                                ["__initcall__kmod_mydrv__238_392_mydrv_init7"])
        self.assertEqual((rc, rep["not_allowed"]), (1, ["__initcall__kmod_mydrv__239_420_mydrv_extra7 d 4"]))

    def test_another_module_does_not_match(self):
        rc, rep = self.run_with([("__initcall__kmod_other__238_392_mydrv_init7", "d", 4)],
                                ["__initcall__kmod_mydrv__238_392_mydrv_init7"])
        self.assertEqual(rc, 1)

    def test_a_level_change_does_not_match(self):
        rc, rep = self.run_with([("__initcall__kmod_mydrv__238_392_mydrv_init6", "d", 4)],
                                ["__initcall__kmod_mydrv__238_392_mydrv_init7"])
        self.assertEqual(rc, 1)


if __name__ == "__main__":
    unittest.main()
