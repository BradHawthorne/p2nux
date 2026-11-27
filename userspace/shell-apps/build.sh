#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# The shell apps, freestanding over tinyio and the board's own FDPIC startup (../fdpic/start.S), into OUT/bin:
#     OUT=DIR [CROSS_COMPILE=PREFIX] userspace/shell-apps/build.sh
# Each is linked with a 4 KiB stack and no C library (libgcc alone), stripped and checked (../fdpic/check.py).
set -eu
export LC_ALL=C
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
P2NUX_BUILD=${P2NUX_BUILD:-$HOME/p2linux-build}
cross=${CROSS_COMPILE:-$P2NUX_BUILD/toolchain/bin/arm-uclinuxfdpiceabi-}
out=${OUT:?set OUT to a build directory outside the repository}
command -v "${cross}gcc" >/dev/null 2>&1 ||
    { echo "no FDPIC cross compiler at ${cross}gcc (toolchain/build.sh)" >&2; exit 2; }
. "$here/../fdpic/flags.sh"
APPS="head tail wc hexdump clear uname cksum sha256sum reboot grep typekeys"
NET_APPS="wifi netup ping"     # the network's: tinynet, the memory functions and the resolver, at an 8 KiB stack
mkdir -p "$out/bin" "$out/obj"
cflags="$fdpic_cflags -ffreestanding -fno-builtin -ffile-prefix-map=$here=."
# shellcheck disable=SC2086 # the flag lists are word lists by design
"${cross}gcc" $cflags -c "$here/tinyio.c" -o "$out/obj/tinyio.o"
# shellcheck disable=SC2086
"${cross}gcc" $cflags -c "$here/tinyio_sys.c" -o "$out/obj/tinyio_sys.o"
for f in tinynet tinynet_sys resolve; do
    # shellcheck disable=SC2086
    "${cross}gcc" $cflags -c "$here/$f.c" -o "$out/obj/$f.o"
done
# the loops would otherwise be recognized as memcpy and memset, and compiled into calls to themselves
# shellcheck disable=SC2086
"${cross}gcc" $cflags -fno-tree-loop-distribute-patterns -c "$here/tinymem.c" -o "$out/obj/tinymem.o"
# shellcheck disable=SC2086
"${cross}gcc" $cflags -c "$here/../fdpic/start.S" -o "$out/obj/start.o"
# shellcheck disable=SC2086
"${cross}gcc" $cflags -c "$here/../fdpic/start.c" -o "$out/obj/start_c.o"
programs=
for app in $APPS; do
    # shellcheck disable=SC2086
    "${cross}gcc" $cflags -c "$here/$app.c" -o "$out/obj/$app.o"
    # shellcheck disable=SC2086
    "${cross}gcc" $cflags $fdpic_ldflags -Wl,-z,stack-size=4096 -nostdlib \
        "$out/obj/start.o" "$out/obj/start_c.o" "$out/obj/$app.o" "$out/obj/tinyio.o" "$out/obj/tinyio_sys.o" \
        -lgcc -o "$out/bin/$app"
    "${cross}strip" $fdpic_strip "$out/bin/$app"
    programs="$programs $out/bin/$app"
done
net=
for app in $NET_APPS; do
    # shellcheck disable=SC2086
    "${cross}gcc" $cflags -c "$here/$app.c" -o "$out/obj/$app.o"
    # shellcheck disable=SC2086
    "${cross}gcc" $cflags $fdpic_ldflags -Wl,-z,stack-size=8192 -nostdlib \
        "$out/obj/start.o" "$out/obj/start_c.o" "$out/obj/$app.o" "$out/obj/resolve.o" "$out/obj/tinynet.o" \
        "$out/obj/tinynet_sys.o" "$out/obj/tinymem.o" "$out/obj/tinyio.o" "$out/obj/tinyio_sys.o" \
        -lgcc -o "$out/bin/$app"
    "${cross}strip" $fdpic_strip "$out/bin/$app"
    net="$net $out/bin/$app"
done
# shellcheck disable=SC2086
python3 "$here/../fdpic/check.py" --stack 4096 $programs --stack 8192 $net > "$out/shell-apps.check.json" ||
    { cat "$out/shell-apps.check.json" >&2; exit 1; }
