#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# The release file, every region built from this checkout and nothing else (docs/release.md):
#     tools/release-build.sh OUT
# OUT must not exist and must be outside the repository. It gets:
#   stub/p2nux_m0_stub.bin  the production boot stub: P2NUX_WATCHDOG_BOOTSEL off, the build date pinned
#   linux/                  a fresh kernel tree (tools/kernel-tree.py create), kernel/ its build of the identity
#   Image.flash             the kernel's slot, run in place (tools/pack-image-flash.py --in-place)
#   userland/               userspace/build.sh's output; userland/userland.slot is the userland's slot
#   p2nux-v0.1.uf2, .json   the release file and its manifest (tools/release.py)
#   SOURCE                  the checkout's commit, whether it had changes, and the tree id of its files
#   THIRD-PARTY-LICENSES.txt  the licence texts of the stub's pico-sdk, TinyUSB, newlib and libgcc parts
# Needs $P2NUX_BUILD (default ~/p2linux-build) to hold what docs/toolchain.md, docs/kernel.md and docs/boot.md
# fetch: toolchain/, the pinned kernel archive, sdk/pico-sdk (2.1.1) and sdk/arm-gcc (Arm GNU Toolchain 14.2.Rel1).
# The kernel must match its identity's expected hash, or the build stops; the release file is checked against
# release/NAME.pin.json when there is one.
set -eu
export LC_ALL=C
export PYTHONDONTWRITEBYTECODE=1
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(dirname -- "$here")
B=${P2NUX_BUILD:-$HOME/p2linux-build}
export P2NUX_BUILD="$B"
IDENT=rp2350-input
NAME=p2nux-v0.1
STUB_DATE='Dec 16 2026'     # pico-sdk records the build date in the stub's binary information: pinned, so it repeats
[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
[ ! -e "$1" ] || { echo "refusing $1: it exists" >&2; exit 2; }
case "$1" in
    /*) target=$1 ;;
    *) target=$(pwd)/$1 ;;
esac
case "$target/" in
    "$repo"/*) echo "refusing $target: builds live outside the repository" >&2; exit 2 ;;
esac
mkdir -p "$target"
out=$(CDPATH= cd -- "$target" && pwd)
cd "$repo"

# what the files came from: with uncommitted changes, the tree id of the working tree as it stands
idx=$(mktemp)
trap 'rm -f "$idx"' EXIT
cp "$(git rev-parse --git-path index)" "$idx"
GIT_INDEX_FILE=$idx git add -A
{
    echo "commit $(git rev-parse HEAD)"
    if [ -n "$(git status --porcelain)" ]; then echo "changes yes"; else echo "changes no"; fi
    echo "tree $(GIT_INDEX_FILE=$idx git write-tree)"
} > "$out/SOURCE"

# picotool 2.1.1 as docs/boot.md builds it, so pico-sdk does not fetch and build its own
PICO_SDK_PATH=$B/sdk/pico-sdk PICO_TOOLCHAIN_PATH=$B/sdk/arm-gcc cmake -S boot/stub -B "$out/stub" -G Ninja \
    -Dpicotool_DIR="$B/sdk/picotool-install/picotool" -DP2NUX_FAULT_CAPTURE=OFF -DP2NUX_USB_RESET=OFF -DP2NUX_WATCHDOG_BOOTSEL=OFF "-DP2NUX_BUILD_DATE=$STUB_DATE" > "$out/stub.log"
ninja -C "$out/stub" >> "$out/stub.log"

upto=$(python3 -c "import json, sys; print(json.load(open(sys.argv[1]))['upto'])" "kernel/identities/$IDENT.json")
python3 tools/kernel-tree.py create "$out/linux" --upto "$upto" > "$out/kernel.log"
python3 tools/kernel-tree.py build "$out/linux" "$IDENT" --out "$out/kernel" >> "$out/kernel.log"
python3 tools/pack-image-flash.py "$out/kernel/Image" -o "$out/Image.flash" --in-place >> "$out/kernel.log"

sh userspace/build.sh "$out/userland" > "$out/userland.log"

python3 tools/release.py build "$out/$NAME.uf2" --stub "$out/stub/p2nux_m0_stub.bin" --image "$out/Image.flash" \
    --userland "$out/userland/userland.slot"
# the notices the stub's third-party parts ask to ship with it (NOTICES, B)
{
    echo "Third-party licenses for the p2nux boot stub in $NAME.uf2 (see NOTICES in the source)."
    for f in "$B/sdk/pico-sdk/LICENSE.TXT" "$B/sdk/pico-sdk/lib/tinyusb/LICENSE" "$B/sdk/arm-gcc/license.txt"; do
        printf '
==== %s ====

' "$(basename "$(dirname "$f")")/$(basename "$f")"
        cat "$f"
    done
} > "$out/THIRD-PARTY-LICENSES.txt"
cat "$out/SOURCE"
# against the release's pin, when it has one
if [ -f "release/$NAME.pin.json" ]; then
    python3 - "release/$NAME.pin.json" "$out/$NAME.json" "$out/kernel/Image" <<'PY'
import hashlib, json, sys
pin, got = json.load(open(sys.argv[1])), json.load(open(sys.argv[2]))
image = hashlib.sha256(open(sys.argv[3], "rb").read()).hexdigest()
keys = ("name", "address", "bytes", "sha256")
same = (pin["uf2_sha256"] == got["uf2_sha256"] and pin["kernel_image_sha256"] == image
        and [{k: r[k] for k in keys} for r in got["regions"]] == pin["regions"])
print("the pin's release file" if same else "DIFFERS from the pin")
sys.exit(0 if same else 1)
PY
fi
(cd "$out" && sha256sum stub/p2nux_m0_stub.bin kernel/Image Image.flash userland/userland.slot "$NAME.uf2" "$NAME.json")
