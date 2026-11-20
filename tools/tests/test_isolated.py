# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Every tool runs as `python3 -I tools/<tool>.py`, from any directory: isolated mode puts neither the script's
directory nor the user's site-packages on sys.path, so a tool that imports bench puts tools/ first itself."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]


class Isolated(unittest.TestCase):
    def test_every_tool_prints_its_help_under_isolated_mode(self):
        tools = sorted(TOOLS.glob("*.py"))
        self.assertTrue(tools)
        with tempfile.TemporaryDirectory() as cwd:
            env = dict(os.environ, P2NUX_BUILD=str(Path(cwd) / "ws"))
            for tool in tools:
                got = subprocess.run([sys.executable, "-I", str(tool), "--help"], cwd=cwd, env=env,
                                     capture_output=True, text=True)
                self.assertEqual(got.returncode, 0, f"{tool.name}:\n{got.stderr}")
                self.assertIn("usage:", got.stdout, tool.name)


if __name__ == "__main__":
    unittest.main()
