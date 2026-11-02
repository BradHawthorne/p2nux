#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""The licence and publication gate (AGENTS.md rules 3 and 5), over what a push would publish.

What it reads: every file as staged (the index, which is what the next commit holds) and every file of every commit
reachable from any ref (a secret removed from HEAD is still published by an older commit).

Licence, staged sources only: each carries `SPDX-License-Identifier: GPL-2.0-only` where Linux puts it, the first
line or the second after a `#!` line (Documentation/process/license-rules.rst), and a copyright line in its first
five lines. No source carries a copyright notice of anyone not listed in HOLDERS: work from elsewhere is an input
pinned by hash, never a copy (a contributor's name is added to HOLDERS when the owner accepts their work).
Documentation and data files are covered by LICENSE.

Publication, every file and every commit: no workstation home directory, no secret (a private key, a password or
passphrase, an SSID, a bearer or access token), no network address (an IPv4 address, a MAC address), and no binary
file. Reports name the file, line and kind, never the matched value. A test fixture uses the placeholder `someone`
(as in /home/someone/) or the documentation addresses (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24). A number cited
as a datasheet's section ("datasheet 12.7.3.8") is not an address.

    python3 tools/ip-check.py

Exit status 1 on any problem. Pattern scanning bounds the risk and proves nothing: a maintained secret scanner runs
beside it once the repository is hosted.
"""
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE = re.compile(r"(\.(c|h|S|s|py|dts|dtsi|sh|ld|lds|mk)|/(Makefile|Kconfig)|^tools/git-hooks/[^/]+)$")
ALLOWED_TAGS = {"GPL-2.0-only"}
HOLDERS = ("Bradley Hawthorne",)
COPYRIGHT = re.compile(r"Copyright\s+(\([cC]\)|©)\s+[0-9, -]+\s+(.+)")
PLACEHOLDER = "someone"
HOME = re.compile(r"(?<![\w/])/home/([A-Za-z0-9_.-]+)/|(?<![\w/])/Users/([A-Za-z0-9_.-]+)/|"
                  r"[A-Z]:[\\/]Users[\\/]([A-Za-z0-9_.-]+)")
KEY = r"""["']?\b(?:psk|wpa_passphrase|passphrase|password|passwd|secret|api[_-]?key)\b["']?"""
SECRETS = [
    ("a private key", re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("a passphrase or password", re.compile(KEY + r"""\s*[:=]\s*(?:"[^"\n]{8,}"|'[^'\n]{8,}'|[^\s"',;)]{8,})""",
                                            re.I)),
    ("an SSID", re.compile(r"""["']?\bssid\b["']?\s*[:=]\s*["']?[^\s"'<>{}$,;)]+""", re.I)),
    ("a bearer token", re.compile(r"\bBearer\s+[A-Za-z0-9._~+/=-]{16,}")),
    ("an access token", re.compile(r"\b(gh[pousr]_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{40,}|AKIA[0-9A-Z]{16})\b")),
    ("a MAC address", re.compile(r"(?<![0-9A-Fa-f:])([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:])")),
]
IPV4 = re.compile(r"(?<![\w.])((?:\d{1,3}\.){3}\d{1,3})(?![\w.])")
# A datasheet's section number has an address's shape ("datasheet 12.7.3.8"): one cited as such is not an address.
SECTION = re.compile(r"(?:datasheet|section|§)\s*$", re.I)
DOC_NETS = ("192.0.2.", "198.51.100.", "203.0.113.")


def git(*args, data=None):
    return subprocess.run(["git", "-C", str(REPO), *args], input=data, capture_output=True, check=True).stdout


def address(text):
    """An IPv4 address that names a host: not 0.0.0.0, loopback, broadcast, or a documentation range."""
    a = text.split(".")
    if any(int(x) > 255 or (len(x) > 1 and x[0] == "0") for x in a):
        return False
    return not (text == "0.0.0.0" or a[0] == "127" or text == "255.255.255.255" or text.startswith(DOC_NETS))


def source_problems(rel, text):
    """What a staged source file breaks of the licence rule."""
    problems = []
    lines = text.splitlines()
    first = 1 if lines and lines[0].startswith("#!") else 0
    m = re.search(r"SPDX-License-Identifier:\s*([A-Za-z0-9.+ -]+?)\s*(\*/|$)", text, re.M)
    if not m:
        problems.append(f"{rel}: no SPDX-License-Identifier")
    else:
        if not (len(lines) > first and "SPDX-License-Identifier:" in lines[first]):
            problems.append(f"{rel}: the SPDX line is not the file's first (the second after #!)")
        if m.group(1).strip() not in ALLOWED_TAGS:
            problems.append(f"{rel}: licence {m.group(1).strip()}, not {' or '.join(sorted(ALLOWED_TAGS))}")
    if not any(COPYRIGHT.search(line) for line in lines[:5]):
        problems.append(f"{rel}: no copyright line in its first five lines")
    for n, line in enumerate(lines, 1):
        c = COPYRIGHT.search(line)
        if c and not any(h in c.group(2) for h in HOLDERS):
            problems.append(f"{rel}:{n}: a copyright notice of someone not in HOLDERS")
    return problems


def publication_problems(rel, text):
    """What any file breaks of the publication rule: file, line and kind, never the value."""
    problems = []
    for n, line in enumerate(text.splitlines(), 1):
        if any(PLACEHOLDER not in m.groups() for m in HOME.finditer(line)):
            problems.append(f"{rel}:{n}: a workstation's home directory")
        problems += [f"{rel}:{n}: {what}" for what, pattern in SECRETS if pattern.search(line)]
        if any(address(m.group(1)) and not SECTION.search(line[:m.start()]) for m in IPV4.finditer(line)):
            problems.append(f"{rel}:{n}: an IPv4 address")
    return problems


def blobs(spec_lines):
    """{blob id: path} for `<mode> <id> ...<TAB><path>` lines (ls-files -s, ls-tree -r), regular files only."""
    out = {}
    for line in spec_lines:
        meta, _, path = line.partition("\t")
        fields = meta.split()
        mode = fields[0]
        oid = fields[1] if len(fields) == 3 and fields[1] != "blob" else fields[2] if fields[1] == "blob" else fields[1]
        if mode in ("100644", "100755"):
            out.setdefault(oid, path)
    return out


def contents(oids):
    """{blob id: bytes}, read in one git cat-file --batch."""
    raw = git("cat-file", "--batch", data="".join(f"{o}\n" for o in oids).encode())
    out, i = {}, 0
    for oid in oids:
        header_end = raw.index(b"\n", i)
        size = int(raw[i:header_end].split()[2])
        out[oid] = raw[header_end + 1: header_end + 1 + size]
        i = header_end + 1 + size + 1
    return out


def published():
    """(staged {id: path}, every committed {id: 'path @ commit'}): the index and each commit reachable from a ref."""
    staged = blobs(git("ls-files", "-s").decode().splitlines())
    history = {}
    for commit in git("rev-list", "--all").decode().split():
        for oid, path in blobs(git("ls-tree", "-r", commit).decode().splitlines()).items():
            history.setdefault(oid, f"{path} @ {commit[:12]}")
    return staged, history


def main():
    staged, history = published()
    data = contents(sorted(set(staged) | set(history)))
    problems, sources = [], 0
    for oid, where in list(staged.items()) + [(o, w) for o, w in history.items() if o not in staged]:
        body = data[oid]
        if b"\0" in body[:8192]:
            problems.append(f"{where}: a binary file")
            continue
        text = body.decode("utf-8", errors="replace")
        if oid in staged and SOURCE.search(where):
            sources += 1
            problems += source_problems(where, text)
        problems += publication_problems(where, text)
    for p in problems:
        print("  ", p)
    print(f"ip-check: {'FAIL' if problems else 'PASS'} ({sources} staged sources, {len(staged)} staged files, "
          f"{len(history)} committed blobs, {len(problems)} problems)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
