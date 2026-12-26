#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The licence and publication gate (AGENTS.md rules 3 and 5), over what a push would publish.

What it reads: every file as staged (the index, which is what the next commit holds), every file of every commit
reachable from any ref (a secret removed from HEAD is still published by an older commit), and every such commit's
message, author and committer. With --worktree it reads instead what a `git add -A` would stage: the working tree's
bytes of every tracked file (a tracked file deleted there is left out), and the files git neither tracks nor ignores.
A symlink is read as git stores it, its link text, never the file it points at.

Licence, staged sources only: each carries `SPDX-License-Identifier: GPL-2.0-only` where Linux puts it, the first
line or the second after a `#!` line (Documentation/process/license-rules.rst), and a copyright line in its first
five lines; any further SPDX-License-Identifier is GPL-2.0-only too. The one separate work, firmware/c6-nic/, is
Apache-2.0 in the same places instead (SEPARATE_WORKS). Every copyright notice in a source names the
holders in HOLDERS and no one else: a `Copyright` line in any case, with or without the symbol or a year, a bare
symbol and year, and an SPDX-FileCopyrightText line. Work from elsewhere is an input pinned by hash, never a copy (a
contributor's name is added to HOLDERS when the owner accepts their work). Documentation and data files are covered
by LICENSE.

Publication, every file and every commit: no workstation home directory, no secret (a private key, a password or
passphrase, an SSID, a bearer or access token, and the Wi-Fi tools' command-line forms of the last three: nmcli,
wpa_passphrase, iwctl, an iwconfig ESSID), no network address (an IPv4 address, a MAC address), no email address but
the project's identity (EMAILS) and the reserved example domains, no identifier shaped like a chip's unique ID or a
USB serial, and no binary file, except a PNG screenshot under docs/media/ (docs/media/*.png) that begins with the PNG signature. The identifier is 16 hex digits: alone, as the head of a longer run of hex digits
(inside a 32-digit run among them), or split into two 0x-prefixed words, eight colon- or dash-separated bytes, or two
eight-digit halves joined by a dash. A run of hex digits passes only as a hash a pinned field carries, or the head of
one: the kernel pin's and the datasheet pin's (any *.pin.json), an identity's `expect`, toolchain/build.sh's sums and
a patch's `index` lines. A split form passes also when it has no letter digit or fewer than six distinct digits, as a
pair of addresses or a date usually has. A commit's author and committer must be the project's identity.

What is staged, or with --worktree would be, also carries no label of a record kept outside this repository: one to
four letters, a dash of any kind or an underscore, and a number, in any case, unless LABELS_ALLOWED names it (a
licence, a hash, an encoding, a standard or Linux's key codes); nor a step tag, one capital letter, a number and an optional small
letter, before a colon, unless a hyphen joins it to a word, as in a part's name (Cortex-M33:). A reader cannot
follow either, so what it says is written out where it is cited. History is not held to that: a label is not a
secret, and it is not worth rewriting published commits for. Reports name the file, line and kind, never the matched
value. A test fixture uses the placeholder `someone` (as in /home/someone/), an `example.invalid` address or the
documentation addresses (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24).

A datasheet's section number has an address's shape. One is taken as a section when every part is 1 to 31 and it is
cited as one: after "datasheet", "section", "§", "Table" or "C11" on its line, inside parentheses, or listed beside a
shorter section number ("8.1.6.1, 8.2"). An address written that way would pass; one with a part above 31 or a zero,
as almost every host's address has, never does.

    python3 tools/ip-check.py               # the index and history
    python3 tools/ip-check.py --worktree    # what a `git add -A` would stage, and history

Known limits. Each check is a pattern over one line at a time, so a value split across lines, encoded (base64, a
decimal serial) or assembled at run time passes. A password after `=` or `:` is found at 8 characters or more, the
shortest WPA passphrase; a shorter one, one read from a file or standard input, and one given to a tool this list
does not name, pass. An SSID is found only in the forms above. A label of five letters or more, or one written
without its dash, passes. A notice is a source's line: a holder named in a NOTICES-style text file is not checked,
and a split form that is a pinned hash's head is not told from one that is not. Pattern scanning bounds the risk and
proves nothing: a maintained secret scanner runs beside it once the repository is hosted.

Exit status 1 on any problem.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE = re.compile(r"(\.(c|h|S|s|py|dts|dtsi|sh|ld|lds|mk|cmake)|(^|/)(Makefile|Kconfig|CMakeLists\.txt)|"
                    r"^tools/git-hooks/[^/]+|(^|/)Documentation/devicetree/bindings/.+\.yaml)$")
ALLOWED_TAGS = {"GPL-2.0-only"}
# The device tree's two exceptions, by file type (docs/provenance.md): a binding is dual-licensed as the kernel's
# Documentation/devicetree/bindings/submitting-patches.rst (item 3) asks, and a .dts or .dtsi so that other
# projects that read device trees (U-Boot, Zephyr) can take it.
DUAL_TAGS = [(re.compile(r"(^|/)Documentation/devicetree/bindings/.+\.yaml$"), "(GPL-2.0-only OR BSD-2-Clause)"),
             (re.compile(r"\.dtsi?$"), "(GPL-2.0-only OR MIT)")]
# A separate work in its own directory, under its own licence: the ESP32-C6's firmware links ESP-IDF and Espressif's
# radio libraries, which GPL-2.0-only code is never linked with, so it is Apache-2.0, ESP-IDF's licence, and only that
# (firmware/c6-nic/README.md).
SEPARATE_WORKS = [(re.compile(r"^firmware/c6-nic/"), "Apache-2.0")]
HOLDERS = ("Brad Hawthorne",)
SPDX = re.compile(r"SPDX-License-Identifier:\s*([A-Za-z0-9.+() -]+?)\s*(\*/|$)", re.M)
COPYRIGHT = re.compile(r"Copyright\s+(\([cC]\)|©)\s+[0-9, -]+\s+(.+)")
# Every form of a notice, each giving its holder: a foreign holder must not pass for want of the word, the symbol,
# the year or the case.
YEARS = r"(?:\d{4}(?:\s*[-,]\s*\d{4})*[\s,]*)"
SYMBOL = r"(?:\(c\)|©)"
NOTICES = [
    re.compile(rf"\bcopyright\s*(?:{SYMBOL}\s*)?{YEARS}?\s*(?P<holder>[^\W_].*)", re.I),        # the word, then...
    re.compile(rf"(?<!\w){SYMBOL}\s*{YEARS}\s*(?P<holder>[^\W_].*)", re.I),                       # the symbol and a year
    re.compile(rf"SPDX-FileCopyrightText:\s*(?:{SYMBOL}\s*)?{YEARS}?\s*(?P<holder>[^\W_].*)", re.I),
]
COMMENT_LEAD = re.compile(r"^\s*(?:#+|//+|/\*+|\*+|;+|--|<!--|\")?\s*$")
EMAILS = ("brad@sim.vu", "brad@aii.gs")
EXAMPLE_DOMAINS = ("example.invalid", "example.com", "example.org", "example.net")
EMAIL = re.compile(r"[A-Za-z0-9._%+-]+@([A-Za-z0-9-]+\.)+[A-Za-z]{2,}")
HEX_RUN = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{16,}(?![0-9A-Fa-f])")
# a 16-digit identifier split in two or eight (the module's doc)
HEX_SPLIT = re.compile(r"(?<![\w-])0x([0-9A-Fa-f]{8})[ \t]+0x([0-9A-Fa-f]{8})(?![0-9A-Fa-f])|"
                       r"(?<![0-9A-Fa-f:-])((?:[0-9A-Fa-f]{2}:){7}[0-9A-Fa-f]{2}|(?:[0-9A-Fa-f]{2}-){7}[0-9A-Fa-f]{2}|"
                       r"[0-9A-Fa-f]{8}-[0-9A-Fa-f]{8})(?![0-9A-Fa-f])")
HEX_DIGITS = "0123456789abcdef"
DASHES = "\\-\u2010\u2011\u2012\u2013\u2014\u2015\u2212\ufe58\ufe63\uff0d_"   # any dash, and the underscore
LABEL = re.compile(rf"(?<![A-Za-z0-9_.{DASHES}])([A-Za-z]{{1,4}})[{DASHES}](\d+)(?![A-Za-z0-9_]|\.\d)")
# what the repository's own text has of that shape and is no record's label: licences, hashes, encodings, standards
LABELS_ALLOWED = {"GPL", "LGPL", "AGPL", "BSD", "MIT", "SHA", "MD", "UTF", "CVE", "RFC", "ISO", "IEC",
                  "KEY"}    # KEY: Linux's input key codes, KEY_1 to KEY_0
LABELS_ALLOWED_EXACT = {"NON-8250"}    # Linux's Kconfig: "Non-8250 serial port support"
STEP_TAG = re.compile(r"(?<![\w.])(?<![A-Za-z]-)[A-Z]\d{1,2}[a-z]?:(?![\d/\\])")  # not a part name: Cortex-M33:
PLACEHOLDER = "someone"
HOME = re.compile(r"(?<![\w/])/home/([A-Za-z0-9_.-]+)(?![\w.-])|(?<![\w/])/Users/([A-Za-z0-9_.-]+)(?![\w.-])|"
                  r"/mnt/[a-z]/Users/([A-Za-z0-9_.-]+)|[A-Za-z]:[\\/]Users[\\/]([A-Za-z0-9_.-]+)")
KEY = r"""["']?\b(?:psk|wpa_passphrase|passphrase|password|passwd|secret|api[_-]?key)\b["']?"""
# a value on a command line, not a placeholder (<...>, $VAR, {...}) nor a flag
ARG = r"""\s+(?!["']?[<${-])["']?[^\s"'<>{}$]+"""
SECRETS = [
    ("a private key", re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("a passphrase or password", re.compile(KEY + r"""\s*[:=]\s*(?:"[^"\n]{8,}"|'[^'\n]{8,}'|[^\s"',;)]{8,})""",
                                            re.I)),
    ("a passphrase or password", re.compile(r"\bnmcli\b.*?\b(?:password|wifi-sec\.psk|psk)" + ARG)),
    ("a passphrase or password", re.compile(r"\bwpa_passphrase" + ARG + ARG)),
    ("an SSID", re.compile(r"""["']?\bssid\b["']?\s*[:=]\s*["']?[^\s"'<>{}$,;)]+""", re.I)),
    ("an SSID", re.compile(r"\bnmcli\b.*?\b(?:ssid|802-11-wireless\.ssid)" + ARG)),
    ("an SSID", re.compile(r"\bnmcli\b.*?\bwifi\s+connect" + ARG)),
    ("an SSID", re.compile(r"\bwpa_passphrase" + ARG)),
    ("an SSID", re.compile(r"\biwctl\b.*?\bconnect(?:-hidden)?" + ARG)),
    ("an SSID", re.compile(r"""\bESSID\s*[:=]\s*"(?!off/any"|<|\$)[^"\n]+\"""")),
    ("a bearer token", re.compile(r"\bBearer\s+[A-Za-z0-9._~+/=-]{16,}")),
    ("an access token", re.compile(r"\b(gh[pousr]_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{40,}|AKIA[0-9A-Z]{16})\b")),
    ("a MAC address", re.compile(r"(?<![0-9A-Fa-f:])([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:])")),
]
IPV4 = re.compile(r"(?<![\w.])((?:\d{1,3}\.){3}\d{1,3})(?![\w.])")
# A datasheet's section number has an address's shape: how one is cited (the module's doc).
CITED = re.compile(r"\b(?:datasheets?|sections?|tables?|C11)\b|§", re.I)
SHORT_SECTION = re.compile(r"(?<![\w.])\d{1,2}(?:\.\d{1,2}){1,2}(?![\w.])")
DOC_NETS = ("192.0.2.", "198.51.100.", "203.0.113.")


def git(*args, data=None):
    return subprocess.run(["git", "-C", str(REPO), *args], input=data, capture_output=True, check=True).stdout


def section(line, m):
    """Whether the dotted number at m is a section number cited as one."""
    if not all(1 <= int(x) <= 31 for x in m.group(1).split(".")):
        return False
    before, after = line[:m.start()], line[m.end():]
    in_parens = before.rfind("(") > before.rfind(")") or (after.find(")") != -1 and
                                                          (after.find("(") == -1 or after.find(")") < after.find("(")))
    return bool(CITED.search(line)) or in_parens or bool(SHORT_SECTION.search(before + " " + after))


def address(text):
    """An IPv4 address that names a host: not 0.0.0.0, loopback, broadcast, or a documentation range."""
    a = text.split(".")
    if any(int(x) > 255 or (len(x) > 1 and x[0] == "0") for x in a):
        return False
    return not (text == "0.0.0.0" or a[0] == "127" or text == "255.255.255.255" or text.startswith(DOC_NETS))


def allowed_tags(rel):
    """The SPDX expressions a source at REL may carry: GPL-2.0-only, and for a device tree file its one dual form."""
    for pattern, tag in SEPARATE_WORKS:
        if pattern.search(rel):
            return {tag}
    return ALLOWED_TAGS | {tag for pattern, tag in DUAL_TAGS if pattern.search(rel)}


def holder_ok(holder):
    """Whether a notice's holder text names HOLDERS and no one else. It ends at an escape, a quote, an email's <, a
    closing parenthesis or a comment's close (a source's own fixtures and comments); several holders are joined by
    ',', '&' or 'and'."""
    text = re.split(r"\\[nrt]|[\"'<)]|\*/|-->", holder)[0]
    text = re.sub(r"(?i)\ball rights reserved\b", "", text).strip(" .;,\t")
    names = [n.strip(" .") for n in re.split(r"\s*,\s*|\s+and\s+|\s*&\s*", text) if n.strip(" .")]
    return bool(names) and all(n in HOLDERS for n in names)


def notices(line):
    """The holders of every copyright notice on LINE. The word alone, with no symbol and no year, is a notice only
    at the start of a comment and before a capital: prose about copyright is not one."""
    found = []
    for i, pattern in enumerate(NOTICES):
        for m in pattern.finditer(line):
            if i == 0:
                bare = not re.match(rf"\s*(?:{SYMBOL}|\d{{4}})", line[m.start() + len("copyright"):], re.I)
                if bare and not (COMMENT_LEAD.match(line[:m.start()]) and m.group("holder")[:1].isupper()):
                    continue
            if i == 1 and re.search(r"\bcopyright\s*$", line[:m.start()], re.I):
                continue                                    # the symbol of a notice the word already found
            if i == 0 and re.search(r"SPDX-FileCopyrightText:\s*$", line[:m.start()], re.I):
                continue
            found.append(m.group("holder"))
    return found


def source_problems(rel, text):
    """What a staged source file breaks of the licence rule."""
    problems = []
    lines = text.splitlines()
    first = 1 if lines and lines[0].startswith("#!") else 0
    tags = list(SPDX.finditer(text))
    allowed = allowed_tags(rel)
    if not tags:
        problems.append(f"{rel}: no SPDX-License-Identifier")
    else:
        if not (len(lines) > first and "SPDX-License-Identifier:" in lines[first]):
            problems.append(f"{rel}: the SPDX line is not the file's first (the second after #!)")
        for m in tags:
            if m.group(1).strip() not in allowed:
                problems.append(f"{rel}: licence {m.group(1).strip()}, not {' or '.join(sorted(allowed))}")
    if not any(COPYRIGHT.search(line) for line in lines[:5]):
        problems.append(f"{rel}: no copyright line in its first five lines")
    for n, line in enumerate(lines, 1):
        if any(not holder_ok(h) for h in notices(line)):
            problems.append(f"{rel}:{n}: a copyright notice of someone not in HOLDERS")
    return problems


def email_allowed(addr):
    addr = addr.lower()
    return addr in EMAILS or addr.rpartition("@")[2] in EXAMPLE_DOMAINS


def label_problem(line):
    """Whether LINE carries a label of a record outside the repository, or a step tag (the module's doc)."""
    for m in LABEL.finditer(line):
        prefix = m.group(1).upper()
        if prefix not in LABELS_ALLOWED and f"{prefix}-{m.group(2)}" not in LABELS_ALLOWED_EXACT:
            return True
    return bool(STEP_TAG.search(line))


def hex_allowed(run, pinned):
    """A run of hex digits that is a pinned hash, or the head of one (16 digits at least), the digit alphabet, or of
    fewer than four distinct digits (a fill, an all-ones mask): no chip's ID has that shape."""
    run = run.lower()
    return run == HEX_DIGITS or len(set(run)) < 4 or any(h.startswith(run) for h in pinned)


def split_identifier(m, pinned):
    """Whether a split form is an identifier: 16 digits with a letter among them and six distinct digits or more,
    and not a pinned hash's head."""
    digits = re.sub(r"[^0-9A-Fa-f]", "", m.group(0).replace("0x", "").replace("0X", "")).lower()
    return (len(digits) == 16 and re.search("[a-f]", digits) is not None and len(set(digits)) >= 6
            and not hex_allowed(digits, pinned))


def publication_problems(rel, text, pinned=frozenset(), labels=True):
    """What any file breaks of the publication rule: file, line and kind, never the value. PINNED holds the hashes
    the repository's pinned fields carry (pinned_hashes), which a run of 16 hex digits or more may be or begin."""
    problems = []
    for n, line in enumerate(text.splitlines(), 1):
        if any(PLACEHOLDER not in m.groups() for m in HOME.finditer(line)):
            problems.append(f"{rel}:{n}: a workstation's home directory")
        if any(not email_allowed(m.group(0)) for m in EMAIL.finditer(line)):
            problems.append(f"{rel}:{n}: an email address")
        if (any(not hex_allowed(m.group(0), pinned) for m in HEX_RUN.finditer(line))
                or any(split_identifier(m, pinned) for m in HEX_SPLIT.finditer(line))):
            problems.append(f"{rel}:{n}: a 16-hex-digit identifier")
        if labels and label_problem(line):
            problems.append(f"{rel}:{n}: a label of a record outside the repository")
        kinds = []
        for what, pattern in SECRETS:
            if what not in kinds and pattern.search(line):
                kinds.append(what)
        problems += [f"{rel}:{n}: {what}" for what in kinds]
        if any(address(m.group(1)) and not section(line, m) for m in IPV4.finditer(line)):
            problems.append(f"{rel}:{n}: an IPv4 address")
    return problems


HEX_PIN = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{16,}(?![0-9A-Fa-f])")


def pinned_hashes(rel, text):
    """The hashes REL's pinned fields carry: every run in a *.pin.json (the kernel's, the datasheet's), the values
    of a kernel identity's `expect`, toolchain/build.sh's sums (a name, a URL, a sha256 on one line), and a
    patch's `index` lines. Nothing else whitelists a run of hex digits."""
    out = set()
    if rel.endswith(".pin.json"):
        out |= {m.group(0).lower() for m in HEX_PIN.finditer(text)}
    elif re.match(r"kernel/identities/[^/]+\.json$", rel):
        try:
            expect = json.loads(text).get("expect", {})
        except (ValueError, AttributeError):
            expect = {}
        out |= {v.lower() for v in expect.values() if isinstance(v, str) and re.fullmatch(r"[0-9a-fA-F]{16,}", v)}
    elif rel == "toolchain/build.sh":
        out |= {m.group(1).lower() for m in re.finditer(r"^\S+ \S+ ([0-9a-f]{64})$", text, re.M)}
    elif rel.endswith(".patch"):
        out |= {h.lower() for m in re.finditer(r"^index ([0-9a-f]{7,64})\.\.([0-9a-f]{7,64})\b", text, re.M)
                for h in m.groups()}
    return out


def blobs(spec_lines):
    """{blob id: path} for `<mode> <id> ...<TAB><path>` lines (ls-files -s, ls-tree -r), regular files only."""
    out = {}
    for line in spec_lines:
        meta, _, path = line.partition("\t")
        fields = meta.split()
        mode = fields[0]
        oid = fields[1] if len(fields) == 3 and fields[1] != "blob" else fields[2] if fields[1] == "blob" else fields[1]
        if mode in ("100644", "100755", "120000"):	# a symlink's blob is its target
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
    for commit in commits():
        for oid, path in blobs(git("ls-tree", "-r", commit).decode().splitlines()).items():
            history.setdefault(oid, f"{path} @ {commit[:12]}")
    return staged, history


PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
MEDIA_PNG = re.compile(r"docs/media/[^/]+\.png\Z")


def media_png(path, body):
    """A screenshot under docs/media/ (docs/media/*.png) whose bytes begin with the PNG signature: the one binary
    file the gate accepts. Any other binary file, and a docs/media/*.png without that signature, is still rejected."""
    return bool(MEDIA_PNG.fullmatch(path)) and body.startswith(PNG_SIGNATURE)


def commits():
    return git("rev-list", "--all").decode().split()


def worktree_bytes(path):
    """What `git add -A` would stage for PATH: a symlink's link text, a file's bytes; None for anything else."""
    if path.is_symlink():
        return os.fsencode(os.readlink(path))
    return path.read_bytes() if path.is_file() else None


def worktree():
    """({path: bytes} a `git add -A` would stage of the tracked files, {path: bytes} of the files git does not
    track and does not ignore): the working tree's bytes, never the index's. A tracked file deleted in the working
    tree, and a submodule, is left out."""
    tracked = [p for p in git("ls-files", "-z").decode(errors="surrogateescape").split("\0") if p]
    others = [p for p in git("ls-files", "-o", "--exclude-standard", "-z").decode(errors="surrogateescape")
              .split("\0") if p]
    read = lambda paths: {p: b for p in paths if (b := worktree_bytes(REPO / p)) is not None}
    return read(dict.fromkeys(tracked)), read(others)


def untracked():
    """{path: bytes} of the files a `git add -A` would stage that git does not track: neither tracked nor ignored."""
    return worktree()[1]


def commit_problems(ids, pinned=frozenset()):
    """A commit's message is published like a file, and its author and committer are its identity."""
    problems = []
    for commit in ids:
        raw = git("cat-file", "commit", commit).decode("utf-8", errors="replace")
        head, _, message = raw.partition("\n\n")
        for line in head.splitlines():
            kind, _, rest = line.partition(" ")
            if kind in ("author", "committer"):
                m = re.search(r"<([^>]*)>", rest)
                if not m or m.group(1).lower() not in EMAILS:
                    problems.append(f"commit {commit[:12]}: the {kind} is not the project's identity")
        problems += publication_problems(f"commit {commit[:12]} message", message, pinned, labels=False)
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description="the licence and publication gate")
    ap.add_argument("--worktree", action="store_true",
                    help="check what a `git add -A` would stage (the working tree's files) in place of the index")
    args = ap.parse_args(argv)
    staged, history = published()
    ids = commits()
    data = contents(sorted(set(staged) | set(history)))
    # every (path, where, bytes, held to the licence rule as a staged source?)
    if args.worktree:
        tracked, extra = worktree()
        items = [(path, path, body, True) for path, body in tracked.items()]
        items += [(path, path, body, True) for path, body in extra.items()]
    else:
        tracked, extra = {}, {}
        items = [(where, where, data[oid], True) for oid, where in staged.items()]
    items += [(where.rsplit(" @ ", 1)[0], where, data[oid], False) for oid, where in history.items()
              if args.worktree or oid not in staged]
    if args.worktree:   # a committed blob the working tree still holds is checked once, as staged
        held = {body for _p, _w, body, s in items if s}
        items = [it for it in items if it[3] or it[2] not in held]
    pinned = set()
    for path, _where, body, _s in items:
        pinned |= pinned_hashes(path, body.decode("utf-8", errors="replace"))
    problems, sources = commit_problems(ids, pinned), 0
    for path, where, body, as_staged in items:
        if b"\0" in body[:8192]:
            if media_png(path, body):
                continue
            problems.append(f"{where}: a binary file")
            continue
        text = body.decode("utf-8", errors="replace")
        if as_staged and SOURCE.search(path):
            sources += 1
            problems += source_problems(where, text)
        problems += publication_problems(where, text, pinned, labels=as_staged)
    for p in problems:
        print("  ", p)
    what = (f"{len(tracked)} tracked and {len(extra)} untracked files as a `git add -A` would stage them"
            if args.worktree else f"{len(staged)} staged files")
    print(f"ip-check: {'FAIL' if problems else 'PASS'} ({sources} sources, {what}, {len(history)} committed blobs, "
          f"{len(ids)} commits, {len(problems)} problems)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
