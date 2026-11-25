# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/upstream-export.py: a layer cut by file and hunk, covered exactly once, and the leak check."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("upstream_export", TOOLS / "upstream-export.py")
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)

BASE = "".join(f"line {i}\n" for i in range(1, 41))
AFTER = BASE.replace("line 5\n", "line 5\nnew a\n").replace("line 20\n", "changed 20\n") \
            .replace("line 35\n", "line 35\nnew c1\nnew c2\n")


def git(tmp, *a, data=None):
    return subprocess.run(["git", "-C", str(tmp), *a], input=data, check=True, capture_output=True).stdout


def layer_diff():
    with tempfile.TemporaryDirectory() as tmp:
        git(tmp, "init", "-q")
        (Path(tmp) / "a.c").write_text(BASE)
        git(tmp, "add", "-A")
        git(tmp, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "a")
        (Path(tmp) / "a.c").write_text(AFTER)
        return git(tmp, "diff", "--full-index")


def apply_in_order(patches):
    with tempfile.TemporaryDirectory() as tmp:
        git(tmp, "init", "-q")
        (Path(tmp) / "a.c").write_text(BASE)
        for p in patches:
            git(tmp, "apply", "-", data=p)
        return (Path(tmp) / "a.c").read_text()


class Cut(unittest.TestCase):
    def setUp(self):
        self.diff = E.split_diff(layer_diff())

    def entries(self, *specs):
        return [{"layer": "L", "paths": list(s)} for s in specs]

    def test_three_hunks(self):
        self.assertEqual(len(self.diff["a.c"][1]), 3)

    def test_hunks_cut_and_applied_in_order_give_the_layer(self):
        sel, taken, owned = E.select(self.entries(["a.c#2"], ["a.c#1,3"]), self.diff, {})
        self.assertEqual(E.coverage_problems("L", taken, owned), [])
        self.assertEqual(apply_in_order([p for p, _f in sel]), AFTER)

    def test_a_hunk_taken_twice_or_never_is_refused(self):
        _s, taken, owned = E.select(self.entries(["a.c#1,2"], ["a.c#2"]), self.diff, {})
        self.assertEqual(E.coverage_problems("L", taken, owned), ["L: a.c#2 taken 2 times", "L: a.c#3 taken 0 times"])

    def test_owned_files_whole_and_once(self):
        owned = {"d/x.c": (b"x\n", "0644"), "d/y.c": (b"y\n", "0644")}
        sel, taken, tk = E.select(self.entries(["a.c", "d/x.c"]), self.diff, owned)
        self.assertEqual(sel[0][1], {"d/x.c": owned["d/x.c"]})
        self.assertEqual(E.coverage_problems("L", taken, tk), ["L: d/y.c taken 0 times"])
        _s, taken, tk = E.select(self.entries(["a.c", "d/*"]), self.diff, owned)
        self.assertEqual(E.coverage_problems("L", taken, tk), [])

    def test_unknown_path_or_hunk_stops(self):
        for spec_ in (["b.c"], ["a.c#4"], ["d/x.c#1"]):
            with self.assertRaises(SystemExit):
                E.select(self.entries(spec_), self.diff, {"d/x.c": (b"x\n", "0644")})


class BothAdded(unittest.TestCase):
    def block(self, ours, base, theirs):
        return f"<<<<<<< ours\n{ours}||||||| base\n{base}=======\n{theirs}>>>>>>> theirs\n"

    def test_both_added_keeps_the_base_then_the_patch(self):
        text = "a\n" + self.block("x\n", "", "y\n") + "z\n"
        self.assertEqual(E.both_added(text), ("a\nx\ny\nz\n", 1))

    def test_a_conflict_with_a_base_is_refused(self):
        self.assertIsNone(E.both_added("a\n" + self.block("x\n", "old\n", "y\n")))
        self.assertIsNone(E.both_added(self.block("x\n", "", "y\n") + self.block("p\n", "q\n", "r\n")))

    def test_no_conflict_is_not_a_resolution(self):
        self.assertIsNone(E.both_added("a\n"))


class Leaks(unittest.TestCase):
    PLANTED = ["see ADR" + "-070", "after the regate", "the p2nux tree", "in des" + "ign/mined/x.md", "captures/run1",
               "Assisted-by: someone", "#ifdef CONFIG_FRUITJAM_DEV", "TEST ONLY: net", "(M3" + "3: the floor)"]
    CLEAN = ["/* Cortex-M33: clear it */", "Fixes: c5e0cbe2858d (\"irqchip: nvic\")", "Documentation/arch/arm/",
             "ldr r0, [r1, #4]", "stack 10:30"]

    def test_each_planted_leak_is_found(self):
        for text in self.PLANTED:
            self.assertTrue(E.leaks(text), text)

    def test_kernel_text_passes(self):
        for text in self.CLEAN:
            self.assertEqual(E.leaks(text), [], text)

    def test_only_the_message_and_added_lines_count(self):
        mbox = ("From x\nSubject: [PATCH] a\n\nThe body.\n---\n a.c | 2 +-\n\n"
                "diff --git a/a.c b/a.c\n--- a/a.c\n+++ b/a.c\n@@ -1,2 +1,2 @@\n p2nux context\n-p2nux old\n+new\n")
        self.assertEqual(E.leaks(E.patch_text_for_leaks(mbox)), [])
        self.assertTrue(E.leaks(E.patch_text_for_leaks(mbox.replace("+new", "+p2nux new"))))


if __name__ == "__main__":
    unittest.main()
