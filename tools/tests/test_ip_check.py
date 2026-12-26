# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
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

HEAD = "// SPDX-License-Identifier: GPL-2.0-only\n// Copyright (C) 2026 Brad Hawthorne\n"


class Licence(unittest.TestCase):
    def test_a_source_of_ours_passes(self):
        self.assertEqual(IP.source_problems("a.c", HEAD + "int x;\n"), [])
        self.assertEqual(IP.source_problems("a.sh", "#!/bin/sh\n# SPDX-License-Identifier: GPL-2.0-only\n"
                                                    "# Copyright (C) 2026 Brad Hawthorne\n"), [])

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
            got = IP.source_problems("a.c", f"// SPDX-License-Identifier: {tag}\n// Copyright (C) 2026 Brad Hawthorne\n")
            self.assertEqual(got, [f"a.c: licence {tag}, not GPL-2.0-only"], tag)

    def test_another_projects_copyright_is_a_copy(self):
        notice = "Copy" + "right (" + "c) 2020 Raspberry Pi Ltd"   # in pieces, so this file holds no such notice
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

    def test_a_section_number_cited_as_one_is_not(self):
        for line in ("clk_usb onto them (8.1.6.1, 8.2, 8.6)", "the watchdog (5.4.8." + "24), which",
                     " * 8.1.2.2), and far", "the IMAGE_TYPE item: 5.9.3.1, Tables 49", "    5.4.8.17, 5.4.8.24, 6.3,",
                     "C11 7.21.6.12"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [], line)

    def test_an_address_in_a_section_number_s_clothes_is_still_found(self):
        for line in ("(192.168." + "1.20)", "see section 10.0." + "0.5", "(10.64." + "1.2)", "gw 10.1." + "1.1 ok"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), ["a.md:1: an IPv4 address"], line)

    def test_an_email_address_is_found_but_the_project_s_and_examples_are_not(self):
        self.assertEqual(IP.publication_problems("a.md", "mail some" + "one@" + "gmail.com\n"),
                         ["a.md:1: an email address"])
        self.assertEqual(IP.publication_problems("a.md", "Brad Hawthorne <brad@sim.vu>, <brad@aii.gs>, x@example.invalid\n"), [])

    def test_a_16_hex_digit_identifier_is_found_unless_a_pinned_hash_s_head(self):
        token = "9a3f" + "0c1d" + "77e2" + "b405"
        self.assertEqual(IP.publication_problems("a.md", f"serial {token}\n"), ["a.md:1: a 16-hex-digit identifier"])
        self.assertEqual(IP.publication_problems("a.md", f"Image {token}\n", {token}), [])
        self.assertEqual(IP.publication_problems("a.md", "digits 0123456789ABCDEF\n"), [])
        self.assertEqual(IP.publication_problems("a.md", "sha256 " + token * 4 + "\n", {token * 4}), [])
        # a sha256 no pinned field carries is a run whose head may be a serial
        self.assertEqual(IP.publication_problems("a.md", "sha256 " + token * 4 + "\n"),
                         ["a.md:1: a 16-hex-digit identifier"])

    def test_a_home_directory_without_a_trailing_slash_or_under_wsl_is_found(self):
        for line in ("cd /home/" + "alice", "/mnt/c/Users/" + "alice/x"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), ["a.md:1: a workstation's home directory"],
                             line)

    def test_a_foreign_notice_without_the_c_symbol_is_found(self):
        text = "// SPDX-License-Identifier: GPL-2.0-only\n// Copyright (C) 2026 Brad Hawthorne\n" \
               "// Copy" + "right 2020 Some" + "one Else\n"
        self.assertEqual(IP.source_problems("a.c", text), ["a.c:3: a copyright notice of someone not in HOLDERS"])

    def test_a_record_label_from_outside_the_repository_is_found(self):
        for line in ("load map (ADR" + "-018)", "woken (AD" + "-27)", "(AK" + "-24)", "park-on-ref (HR" + "-030)"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"),
                             ["a.md:1: a label of a record outside the repository"], line)
        self.assertEqual(IP.publication_problems("a.md", "CHARLOAD-3 and AD-HOC\n"), [])

    def test_the_workspace_by_its_name_is_not(self):
        self.assertEqual(IP.publication_problems("a.md", "~/p2linux-build and $HOME/p2linux-build\n"), [])


C = "Copy" + "right"             # the word, and the symbol below, in pieces: this file holds no notice of its own
SYM = "(" + "c)"
OURS = f"// SPDX-License-Identifier: GPL-2.0-only\n// {C} (C) 2026 Brad Hawthorne\n"


class LicenceHoles(unittest.TestCase):
    """Every form a foreign notice or a second licence takes is found; ours in its usual forms is not."""

    def test_every_form_of_a_foreign_notice_is_found(self):
        for line in (f"// SPDX-File{C}Text: 2020 Raspberry Pi Ltd", f"// {C.lower()} {SYM} 2019 ARM Limited",
                     f"// {C} Raspberry Pi Ltd", f"// {SYM} 2020 Raspberry Pi Ltd", f"/* {C} {SYM} 2020,Raspberry Pi */",
                     f"// {C} {SYM} 2020-2021 Raspberry Pi (Trading) Ltd."):
            self.assertEqual(IP.source_problems("a.c", OURS + line + "\n"),
                             ["a.c:3: a copyright notice of someone not in HOLDERS"], line)

    def test_a_co_holder_is_found(self):
        text = f"// SPDX-License-Identifier: GPL-2.0-only\n// {C} {SYM.upper()} 2026 Brad Hawthorne and Raspberry Pi Ltd\n"
        self.assertEqual(IP.source_problems("a.c", text), ["a.c:2: a copyright notice of someone not in HOLDERS"])

    def test_our_notice_in_its_forms_passes(self):
        for line in (f"// {C} (C) 2026 Brad Hawthorne <brad@sim.vu>", f"/* {C} 2026 Brad Hawthorne. */",
                     f"# SPDX-File{C}Text: 2026 Brad Hawthorne", "# the copy" + "right line comes second",
                     "# a copy" + "right notice of anyone not listed"):
            self.assertEqual(IP.source_problems("a.c", OURS + line + "\n"), [], line)

    def test_a_second_licence_is_found(self):
        tag = "SPDX-License-" + "Identifier"
        text = OURS + f"/* {tag}: BSD-3-Clause */\n"
        self.assertEqual(IP.source_problems("a.c", text), ["a.c: licence BSD-3-Clause, not GPL-2.0-only"])

    def test_the_c6_firmware_is_apache_2_0_and_only_that(self):
        tag = "SPDX-License-" + "Identifier"
        head = lambda expr: f"/* {tag}: {expr} */\n/* {C} (C) 2026 Brad Hawthorne */\n"
        self.assertEqual(IP.source_problems("firmware/c6-nic/main/main.c", head("Apache-2.0")), [])
        self.assertEqual(len(IP.source_problems("firmware/c6-nic/main/main.c", head("GPL-2.0-only"))), 1)
        self.assertEqual(len(IP.source_problems("tools/a.c", head("Apache-2.0"))), 1)

    def test_the_device_tree_s_dual_licences_by_file_type(self):
        tag = "SPDX-License-" + "Identifier"
        dts, yaml = "(GPL-2.0-only OR MIT)", "(GPL-2.0-only OR BSD-2-Clause)"
        head = lambda c, expr: f"{c} {tag}: {expr}\n{c} {C} (C) 2026 Brad Hawthorne\n"
        binding = "Documentation/devicetree/bindings/timer/raspberrypi,rp2350-timer.yaml"
        self.assertEqual(IP.source_problems("arch/arm/boot/dts/a.dts", head("//", dts)), [])
        self.assertEqual(IP.source_problems("arch/arm/boot/dts/a.dtsi", head("//", dts)), [])
        self.assertEqual(IP.source_problems(binding, head("#", yaml)), [])
        self.assertEqual(IP.source_problems("a.dts", head("//", "GPL-2.0-only")), [])
        self.assertTrue(IP.SOURCE.search(binding))
        for rel, c, expr in (("a.c", "//", dts), ("a.dts", "//", yaml), (binding, "#", dts), ("a.py", "#", yaml),
                             ("a.dts", "//", "(GPL-2.0-only OR BSD-3-Clause)"), ("a.dts", "//", "MIT")):
            got = IP.source_problems(rel, head(c, expr))
            self.assertEqual(len(got), 1, (rel, expr))
            self.assertIn(f"licence {expr}", got[0])


class Identifiers(unittest.TestCase):
    TOKEN = "9a3f" + "0c1d" + "77e2" + "b405"     # synthetic

    def found(self, line, pinned=frozenset()):
        return "a.md:1: a 16-hex-digit identifier" in IP.publication_problems("a.md", line + "\n", pinned)

    def test_an_identifier_in_a_longer_run_or_split_is_found(self):
        h = self.TOKEN
        for line in ("id " + h + "0" * 48, h + h, "0x" + h[:8] + " 0x" + h[8:], ":".join(h[i:i + 2] for i in range(0, 16, 2)),
                     "-".join(h[i:i + 2] for i in range(0, 16, 2)), h[:8] + "-" + h[8:], "serial " + h + "ff"):
            self.assertTrue(self.found(line), line)

    def test_only_a_pinned_field_whitelists(self):
        h = self.TOKEN
        full = h * 4
        self.assertTrue(self.found("serial " + h, {h}) is False)       # a pinned head passes
        self.assertTrue(self.found("id " + h + "0" * 48, {full}))       # the head of something else does not
        self.assertFalse(self.found("sha256 " + full, {full}))
        self.assertFalse(self.found("Image " + full[:16], {full}))
        self.assertFalse(self.found("Image " + full[:20], {full}))

    def test_the_pinned_fields(self):
        h = self.TOKEN * 4
        blob = "ab" * 20
        self.assertEqual(IP.pinned_hashes("kernel/tree/linux-9.9.pin.json", f'{{"sha256": "{h}"}}'), {h})
        self.assertEqual(IP.pinned_hashes("boot/stub/x.pin.json", f'{{"text_sha256": "{h}"}}'), {h})
        self.assertEqual(IP.pinned_hashes("kernel/identities/a.json", f'{{"expect": {{"image_sha256": "{h}"}}, '
                                                                      f'"_doc": "{"cd" * 32}"}}'), {h})
        self.assertEqual(IP.pinned_hashes("toolchain/build.sh", f"$X.tar.xz $URL/x {h}\necho {'ef' * 32}\n"), {h})
        self.assertEqual(IP.pinned_hashes("kernel/layers/01.patch", f"index {blob}..{'cd' * 20} 100644\n"),
                         {blob, "cd" * 20})
        self.assertEqual(IP.pinned_hashes("docs/a.md", f"sha256 {h}\n"), set())

    def test_hashes_and_numbers_that_are_not_identifiers(self):
        for line in ("reg = <0x11000000 0x00800000>;", "TABLE = [0x" + "ffffded3, 0x" + "10210142]",
                     "between 20261111-20261112", "digits 0123456789ABCDEF", "uuid 123e4567-e89b-12d3-a456-426614174000",
                     "sha256 0a:1b", "12:34:56 elapsed"):
            self.assertFalse(self.found(line), line)


class Labels(unittest.TestCase):
    def found(self, line):
        return IP.publication_problems("a.md", line + "\n") == ["a.md:1: a label of a record outside the repository"]

    def test_a_label_of_any_prefix_case_or_dash_is_found(self):
        for line in ("see adr" + "-014", "(AB" + "-09)", "(AU" + "-44)", "(EH" + "-3)", "ADR‑" + "014",
                     "ADR–" + "7", "ADR_" + "014", "X" + "-1 says", "R2" + "b: the floor", "(M3" + "3: the floor)"):
            self.assertTrue(self.found(line), line)

    def test_what_has_the_shape_and_is_no_label(self):
        for line in ("GPL-2.0-only, LGPL-2.1, BSD-3-Clause, BSD-2-Clause", "SHA-256 and UTF-8, utf-8",
                     "CVE-2024-12345 and RFC-6234", "# Non-8250 serial port support", "uClibc-ng-1.0.57, gcc-16.1.0",
                     "claude-opus-5-5", "DIV_0_TRP", "the RP2350: its TIMER0", "CHARLOAD-3 and AD-HOC",
                     "Cortex-M33, ARMv8-M", "/* Cortex-M33: clear it */", "x86-64", "C11 7.21.6.12", "r3: free here",
                     "[KEY_1] = '1', case KEY_6:"):
            self.assertFalse(self.found(line), line)

    def test_history_is_not_held_to_labels(self):
        self.assertEqual(IP.publication_problems("a.md", "(AB" + "-09)\n", labels=False), [])


class WiFi(unittest.TestCase):
    def test_the_command_line_forms_are_found(self):
        cases = {"nmcli dev wifi con" + "nect HomeNet pass" + "word s3cretpass99": ["a passphrase or password", "an SSID"],
                 "nmcli con add type wifi ss" + "id HomeNet": ["an SSID"],
                 "nmcli con modify x wifi-sec.p" + "sk s3cretpass99": ["a passphrase or password"],
                 "wpa_pass" + "phrase HomeNet s3cretpass99": ["a passphrase or password", "an SSID"],
                 "iwctl station wlan0 con" + "nect HomeNet": ["an SSID"],
                 'ES' + 'SID:"HomeNet"': ["an SSID"]}
        for line, kinds in cases.items():
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [f"a.md:1: {k}" for k in kinds], line)

    def test_placeholders_are_not(self):
        for line in ("nmcli dev wifi connect <ssid> pass" + "word <passphrase>", "wpa_pass" + "phrase $SSID $PSK",
                     "iwctl station wlan0 con" + "nect <network>", 'ES' + 'SID:off/any', "nmcli dev wifi list"):
            self.assertEqual(IP.publication_problems("a.md", line + "\n"), [], line)


class Worktree(unittest.TestCase):
    """--worktree checks what `git add -A` would stage: the working tree's bytes, a symlink's link text."""

    def test_what_git_add_would_stage(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = lambda *a: subprocess.run(["git", "-C", tmp, *a], check=True, capture_output=True)
            run("init", "-q")
            run("config", "user.email", "t@example.invalid")
            run("config", "user.name", "t")
            root = Path(tmp)
            (root / "notes.md").write_text("nothing\n")
            (root / "gone.md").write_text("gone\n")
            outside = root.parent / (root.name + "-target")
            outside.write_text("host=10." + "9.8.7\n")
            try:
                (root / "link").symlink_to(outside)
                run("add", "-A")
                run("commit", "-q", "-m", "a")
                (root / "notes.md").write_text("host=10." + "9.8.7\n")   # modified, not staged
                (root / "gone.md").unlink()
                (root / "new-link").symlink_to(outside)
                saved, IP.REPO = IP.REPO, root
                try:
                    tracked, others = IP.worktree()
                    staged, _history = IP.published()
                finally:
                    IP.REPO = saved
            finally:
                outside.unlink()
            self.assertEqual(tracked["notes.md"], ("host=10." + "9.8.7\n").encode())   # not the index's bytes
            self.assertNotIn("gone.md", tracked)
            self.assertEqual(tracked["link"], str(outside).encode())                # the link text, not the target
            self.assertEqual(others, {"new-link": str(outside).encode()})
            self.assertIn("notes.md", staged.values())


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
    def test_the_sources_a_commit_would_hold_pass(self):
        """The working tree's sources, as `git add -A` would stage them: what the next commit holds once the owner
        stages it (the index itself is ip-check's own run)."""
        tracked, others = IP.worktree()
        problems = [p for rel, body in {**tracked, **others}.items() if IP.SOURCE.search(rel)
                    for p in IP.source_problems(rel, body.decode("utf-8", errors="replace"))]
        self.assertEqual(problems, [])


if __name__ == "__main__":
    unittest.main()
