#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# The userland the kernel boots to: /init (the shell) and the shell apps, each checked, packed into the userland's
# flash slot (tools/userland.py).
#     userspace/build.sh [OUT]          OUT defaults to $P2NUX_BUILD/userland; CROSS_COMPILE as the other scripts
# OUT/userland.slot is the slot (0x10900000), OUT/userland.romfs its romfs alone, OUT/userland.json the manifest.
# Each build starts from an empty OUT, so nothing from an earlier one is packed.
set -eu
export LC_ALL=C
export PYTHONDONTWRITEBYTECODE=1
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(dirname -- "$here")
P2NUX_BUILD=${P2NUX_BUILD:-$HOME/p2linux-build}
out=${1:-$P2NUX_BUILD/userland}
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
case "$out/" in
    "$repo"/*) echo "refusing $out: builds live outside the repository" >&2; exit 2 ;;
esac
rm -rf "$out/init" "$out/shell-apps" "$out/userland.slot" "$out/userland.romfs" "$out/userland.json"
# init waits up to 5 s for the card's partition (p2sh.c, P2SH_CARD_TRIES): the card driver (layer 08) registers it
# from delayed work, about 0.9 s into the boot, after init has started. P2SH_CARD_TRIES=N overrides the 50 tries.
OUT="$out/init" sh "$here/fruitjam/build.sh"
OUT="$out/shell-apps" sh "$here/shell-apps/build.sh"
python3 "$repo/tools/userland.py" pack "$out" "$out/userland.slot" --romfs "$out/userland.romfs" \
    --manifest "$out/userland.json"
