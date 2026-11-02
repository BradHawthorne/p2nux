# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""tools/ip-check.py: one licence, placed where Linux places it; no copy of another project; no workstation path."""
import importlib.util
from pathlib import Path
import unittest

TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("ip_check", TOOLS / "ip-check.py")
IP = importlib.util.module_from_spec(spec)
spec.loader.exec_module(IP)

HEAD = "// SPDX-License-Identifier: GPL-2.0-only\n// Copyright (C) 2026 Bradley Hawthorne\n"


class Licence(unittest.TestCase):
    def test_a_source_of_ours_passes(self):
        self.assertEqual(IP.source_problems("a.c", HEAD + "int x;\n"), [])
        self.assertEqual(IP.source_problems("a.sh", "#!/bin/sh\n# SPDX-License-Identifier: GPL-2.0-only\n"), [])

    def test_a_source_without_its_tag_fails(self):
        self.assertEqual(IP.source_problems("a.c", "int x;\n"), ["a.c: no SPDX-License-Identifier"])

    def test_the_tag_goes_on_the_first_line(self):
        self.assertEqual(IP.source_problems("a.c", "int x;\n" + HEAD),
                         ["a.c: the SPDX line is not the file's first (the second after #!)"])

    def test_one_licence(self):
        for tag in ("GPL-2.0-or-later", "GPL-2.0", "MIT", "Apache-2.0"):
            got = IP.source_problems("a.c", f"// SPDX-License-Identifier: {tag}\n")
            self.assertEqual(got, [f"a.c: licence {tag}, not GPL-2.0-only"], tag)

    def test_another_projects_copyright_is_a_copy(self):
        notice = "Copy" + "right (c) 2020 Raspberry Pi Ltd"   # in pieces, so this file holds no such notice
        got = IP.source_problems("a.c", HEAD + f"/* {notice} */\n")
        self.assertEqual(len(got), 1)
        self.assertIn("a.c:3: another project's copyright notice", got[0])


class Publication(unittest.TestCase):
    def test_a_home_directory_is_found(self):
        for path in ("/home/someone/build", "/Users/someone/x", "C:\\Users\\someone\\x"):
            self.assertEqual(len(IP.publication_problems("a.md", f"see {path}\n")), 1, path)

    def test_a_secret_is_found(self):
        cases = {"a private key": "-----BEGIN OPENSSH " + "PRIVATE KEY-----",
                 "a passphrase or password": "ps" + 'k="correct-horse-battery"',
                 "an access token": "gh" + "p_" + "a" * 36,
                 "a MAC address": "02:" + "11:22:33:44:55"}
        for what, line in cases.items():
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [f"a.md:1: {what}"], what)

    def test_what_only_looks_like_a_secret_is_not(self):
        for line in ("the passphrase is set at first boot", "password = ask", "12:34:56 elapsed",
                     "fe80::1:2:3:4", "sha256 0a:1b"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [], line)

    def test_the_workspace_by_its_name_is_not(self):
        self.assertEqual(IP.publication_problems("a.md", "~/p2linux-build and $HOME/p2linux-build\n"), [])


class Repository(unittest.TestCase):
    def test_the_repository_passes(self):
        problems = []
        for rel in IP.tracked():
            path = IP.REPO / rel
            if path.is_file() and IP.SOURCE.search(rel) and rel != "tools/ip-check.py":
                problems += IP.source_problems(rel, path.read_text(encoding="utf-8", errors="replace"))
        self.assertEqual(problems, [])


if __name__ == "__main__":
    unittest.main()
