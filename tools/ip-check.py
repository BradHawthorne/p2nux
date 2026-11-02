#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""The licence and publication gate (AGENTS.md rules 3 and 5), over every tracked source file.

Each source carries `SPDX-License-Identifier: GPL-2.0-only` where Linux puts it: the first line, or the second after
a `#!` line (Documentation/process/license-rules.rst). No source carries another project's copyright notice: work
from elsewhere is an input pinned by hash, never a copy. No tracked file names a workstation's home directory or
holds a secret: a private key, a Wi-Fi passphrase or password assignment, an access token, a MAC address. No tracked
file is binary: every byte of the tree can be reviewed as text.

    python3 tools/ip-check.py

Exit status 1 on any problem.
"""
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE = re.compile(r"(\.(c|h|S|s|py|dts|dtsi|sh|ld|lds|mk)|/(Makefile|Kconfig)|^tools/git-hooks/[^/]+)$")
ALLOWED_TAGS = {"GPL-2.0-only"}
OWNER = "Bradley Hawthorne"
COPYRIGHT = re.compile(r"Copyright\s+(\([cC]\)|©)\s+[0-9, -]+\s+(.+)")
HOME = re.compile(r"(?<![\w/])/home/[A-Za-z0-9_.-]+/|(?<![\w/])/Users/[A-Za-z0-9_.-]+/|[A-Z]:[\\/]Users[\\/]")
SECRETS = [
    ("a private key", re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("a passphrase or password", re.compile(r"\b(psk|wpa_passphrase|passphrase|password|passwd)\s*=\s*\"?[^\s\"]{8,}", re.I)),
    ("an access token", re.compile(r"\b(gh[pousr]_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{40,}|AKIA[0-9A-Z]{16})\b")),
    ("a MAC address", re.compile(r"(?<![0-9A-Fa-f:])([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:])")),
]


def tracked():
    out = subprocess.run(["git", "-C", str(REPO), "ls-files"], capture_output=True, text=True, check=True).stdout
    return [f for f in out.split("\n") if f]


def source_problems(rel, text):
    """What a tracked source file breaks of the licence rule."""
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
    for n, line in enumerate(lines, 1):
        c = COPYRIGHT.search(line)
        if c and OWNER not in c.group(2):
            problems.append(f"{rel}:{n}: another project's copyright notice ({c.group(2).strip()[:60]})")
    return problems


def publication_problems(rel, text):
    """What any tracked text file breaks of the publication rule."""
    problems = []
    for n, line in enumerate(text.splitlines(), 1):
        if HOME.search(line):
            problems.append(f"{rel}:{n}: a workstation's home directory")
        problems += [f"{rel}:{n}: {what}" for what, pattern in SECRETS if pattern.search(line)]
    return problems


def main():
    problems, sources = [], 0
    for rel in tracked():
        path = REPO / rel
        if not path.is_file():
            continue
        data = path.read_bytes()
        if b"\0" in data[:8192]:
            problems.append(f"{rel}: a binary file")
            continue
        text = data.decode("utf-8", errors="replace")
        if SOURCE.search(rel) and rel != "tools/ip-check.py":
            sources += 1
            problems += source_problems(rel, text)
        if rel not in ("tools/ip-check.py", "tools/tests/test_ip_check.py"):
            problems += publication_problems(rel, text)
    for p in problems:
        print("  ", p)
    print(f"ip-check: {'FAIL' if problems else 'PASS'} ({sources} sources, {len(problems)} problems)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
