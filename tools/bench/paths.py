# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Where the build workspace is, and which cross toolchain builds for the board: one owner for both.

`P2NUX_BUILD` names the build workspace, by default `~/p2linux-build`. `CROSS_COMPILE` names the cross prefix, by
default `$P2NUX_BUILD/toolchain/bin/arm-uclinuxfdpiceabi-`, where toolchain/build.sh installs it. A shell script
says the same in two lines:

    P2NUX_BUILD=${P2NUX_BUILD:-$HOME/p2linux-build}
    cross=${CROSS_COMPILE:-$P2NUX_BUILD/toolchain/bin/arm-uclinuxfdpiceabi-}

A path a JSON file pins as `~/p2linux-build/...` (the kernel archive, the toolchain) is read through `expand()`, so
it follows P2NUX_BUILD too.
"""
import os
from pathlib import Path

DEFAULT = "~/p2linux-build"
TOOLCHAIN_BIN = "toolchain/bin"
TRIPLET = "arm-uclinuxfdpiceabi-"


REPO = Path(__file__).resolve().parents[2]


def build_dir():
    """The build workspace: $P2NUX_BUILD, else ~/p2linux-build. Never the repository, inside it, or holding it: builds
    live outside it (AGENTS.md rule 5), so a tool that writes there cannot write into the repository, and a clone
    inside the workspace is refused, as toolchain/build.sh refuses it."""
    p = Path(os.path.expanduser(os.environ.get("P2NUX_BUILD") or DEFAULT))
    if p.resolve().is_relative_to(REPO):
        raise SystemExit(f"refusing the build workspace {p}: it is inside the repository; set P2NUX_BUILD outside it")
    if REPO.resolve().is_relative_to(p.resolve()):
        raise SystemExit(f"refusing the build workspace {p}: the repository is inside it; clone the repository "
                         f"outside $P2NUX_BUILD, or set P2NUX_BUILD elsewhere")
    return p


def build_path(*parts):
    return build_dir().joinpath(*parts)


def toolchain_bin():
    return build_path(TOOLCHAIN_BIN)


def cross_prefix():
    """The cross prefix: $CROSS_COMPILE, else the workspace's FDPIC toolchain."""
    return os.environ.get("CROSS_COMPILE") or str(toolchain_bin() / TRIPLET)


def expand(path):
    """A path as a pin writes it: `~/p2linux-build/...` under the workspace P2NUX_BUILD names, else `~` expanded."""
    text = str(path)
    if text == DEFAULT:
        return build_dir()
    if text.startswith(DEFAULT + "/"):
        return build_dir() / text[len(DEFAULT) + 1:]
    return Path(os.path.expanduser(text))
