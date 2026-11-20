# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/test-all.py: a selection that names no suite runs nothing, and fails."""
import contextlib
import importlib.util
import io
from pathlib import Path
import unittest

TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("test_all_tool", TOOLS / "test-all.py")
TA = importlib.util.module_from_spec(spec)
spec.loader.exec_module(TA)


class Selection(unittest.TestCase):
    def test_a_name_that_selects_no_suite_fails(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(TA.main(["nonexistent"]), 2)
        self.assertIn("no suite named nonexistent", err.getvalue())

    def test_a_known_name_lists(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(TA.main(["tools", "--list"]), 0)


if __name__ == "__main__":
    unittest.main()
