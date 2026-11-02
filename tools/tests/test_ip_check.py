# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""tools/ip-check.py: one licence, placed where Linux places it; no copy of another project; no workstation path."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("ip_check", TOOLS / "ip-check.py")
IP = importlib.util.module_from_spec(spec)
spec.loader.exec_module(IP)

HEAD = "// SPDX-License-Identifier: GPL-2.0-only\n// Copyright (C) 2026 Bradley Hawthorne\n"


class Licence(unittest.TestCase):
    def test_a_source_of_ours_passes(self):
        self.assertEqual(IP.source_problems("a.c", HEAD + "int x;\n"), [])
        self.assertEqual(IP.source_problems("a.sh", "#!/bin/sh\n# SPDX-License-Identifier: GPL-2.0-only\n"
                                                    "# Copyright (C) 2026 Bradley Hawthorne\n"), [])

    def test_a_source_without_its_copyright_fails(self):
        self.assertEqual(IP.source_problems("a.py", "# SPDX-License-Identifier: GPL-2.0-only\nprint(1)\n"),
                         ["a.py: no copyright line in its first five lines"])

    def test_a_source_without_its_tag_fails(self):
        self.assertEqual(IP.source_problems("a.c", "int x;\n"),
                         ["a.c: no SPDX-License-Identifier", "a.c: no copyright line in its first five lines"])

    def test_the_tag_goes_on_the_first_line(self):
        self.assertEqual(IP.source_problems("a.c", "int x;\n" + HEAD),
                         ["a.c: the SPDX line is not the file's first (the second after #!)"])

    def test_one_licence(self):
        for tag in ("GPL-2.0-or-later", "GPL-2.0", "MIT", "Apache-2.0"):
            got = IP.source_problems("a.c", f"// SPDX-License-Identifier: {tag}\n// Copyright (C) 2026 Bradley Hawthorne\n")
            self.assertEqual(got, [f"a.c: licence {tag}, not GPL-2.0-only"], tag)

    def test_another_projects_copyright_is_a_copy(self):
        notice = "Copy" + "right (c) 2020 Raspberry Pi Ltd"   # in pieces, so this file holds no such notice
        got = IP.source_problems("a.c", HEAD + f"/* {notice} */\n")
        self.assertEqual(len(got), 1)
        self.assertEqual(got, ["a.c:3: a copyright notice of someone not in HOLDERS"])


class Publication(unittest.TestCase):
    def test_a_home_directory_is_found(self):
        for path in ("/home/" + "brad/build", "/Users/" + "brad/x", "C:\\Users\\" + "brad\\x"):
            self.assertEqual(len(IP.publication_problems("a.md", f"see {path}\n")), 1, path)

    def test_a_secret_is_found(self):
        cases = {"a private key": "-----BEGIN OPENSSH " + "PRIVATE KEY-----",
                 "a passphrase or password": "ps" + 'k="correct-horse-battery"',
                 "an access token": "gh" + "p_" + "a" * 36,
                 "a MAC address": "02:" + "11:22:33:44:55",
                 "an IPv4 address": "host=10." + "1.2.3",
                 "an S" + "SID": "ss" + 'id="synthetic-network"',
                 "a bearer token": "Authorization: Bear" + "er synthetic-long-token"}
        for what, line in cases.items():
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [f"a.md:1: {what}"], what)

    def test_a_password_in_its_usual_forms_is_found(self):
        for line in ('{"pass' + 'word": "synthetic-long-password"}', "pass" + "word = 'long secret phrase'",
                     "wpa_pass" + "phrase=abcdefghij", "api_" + 'key: "abcdefghijkl"'):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), ["a.md:1: a passphrase or password"], line)

    def test_what_only_looks_like_a_secret_is_not(self):
        for line in ("the passphrase is set at first boot", "password = ask", "12:34:56 elapsed",
                     "fe80::1:2:3:4", "sha256 0a:1b", "the ssid: <your network>", "ssid=$1",
                     "binutils 2.46.0.20260210", "version 1.2.3", "bind 0.0.0.0 and 127.0.0.1",
                     "example 192.0.2.10", "/home/someone/build", "ls /home/ on any host",
                     "(datasheet 12.7.3.8)", "see section 4.1.2.3", "§ 10.6.1.2"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [], line)

    def test_a_section_number_not_cited_as_one_is_still_an_address(self):
        self.assertEqual(IP.publication_problems("a.md", "the value, 12.7." + "2.2\n"), ["a.md:1: an IPv4 address"])

    def test_the_workspace_by_its_name_is_not(self):
        self.assertEqual(IP.publication_problems("a.md", "~/p2linux-build and $HOME/p2linux-build\n"), [])


class History(unittest.TestCase):
    def test_a_secret_removed_from_head_is_still_found(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = lambda *a: subprocess.run(["git", "-C", tmp, *a], check=True, capture_output=True)
            run("init", "-q")
            run("config", "user.email", "t@example.invalid")
            run("config", "user.name", "t")
            note = Path(tmp) / "notes.md"
            note.write_text("host=10." + "9.8.7\n")
            run("add", "-A")
            run("commit", "-q", "-m", "a")
            note.write_text("nothing\n")
            run("commit", "-qam", "b")
            saved, IP.REPO = IP.REPO, Path(tmp)
            try:
                staged, history = IP.published()
                data = IP.contents(sorted(set(staged) | set(history)))
                found = [p for oid, where in history.items()
                         for p in IP.publication_problems(where, data[oid].decode())]
            finally:
                IP.REPO = saved
            self.assertEqual(len(found), 1)
            self.assertIn("notes.md @ ", found[0])
            self.assertTrue(found[0].endswith(": an IPv4 address"))


class Repository(unittest.TestCase):
    def test_the_staged_sources_pass(self):
        staged, _history = IP.published()
        data = IP.contents(sorted(staged))
        problems = [p for oid, rel in staged.items() if IP.SOURCE.search(rel)
                    for p in IP.source_problems(rel, data[oid].decode("utf-8", errors="replace"))]
        self.assertEqual(problems, [])


if __name__ == "__main__":
    unittest.main()
