#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# The board's C library: OUT/libc.a and OUT/uapi, the Linux UAPI headers alone (linux/, asm/, asm-generic/ from the
# cross toolchain's include directory, as links), so a program built on these headers sees no other C library's.
#     OUT=DIR userspace/libc/build.sh
# Then a program compiles with $libc_cflags and links $libc_a (flags.sh, which says how). CROSS_COMPILE as the other
# scripts.
set -eu
export LC_ALL=C
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
P2NUX_BUILD=${P2NUX_BUILD:-$HOME/p2linux-build}
cross=${CROSS_COMPILE:-$P2NUX_BUILD/toolchain/bin/arm-uclinuxfdpiceabi-}
out=${OUT:?set OUT to a build directory outside the repository}
command -v "${cross}gcc" >/dev/null 2>&1 ||
    { echo "no FDPIC cross compiler at ${cross}gcc (toolchain/build.sh)" >&2; exit 2; }
. "$here/../fdpic/flags.sh"
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
libc_dir=$here libc_out=$out
. "$here/flags.sh"
rm -rf "$out/uapi" "$out/obj" "$out/libc.a"
mkdir -p "$out/uapi" "$out/obj"
for d in linux asm asm-generic; do
    [ -d "$libc_target_include/$d" ] || { echo "no UAPI headers at $libc_target_include/$d" >&2; exit 2; }
    ln -s "$libc_target_include/$d" "$out/uapi/$d"
done
for f in syscalls string malloc stdlib dirent ent term data; do
    "${cross}gcc" $fdpic_cflags $libc_cflags -ffreestanding -fno-tree-loop-distribute-patterns \
        -ffile-prefix-map="$here"=. -c "$here/$f.c" -o "$out/obj/$f.o"
done
"${cross}gcc" $fdpic_cflags $libc_cflags -c "$here/sys.S" -o "$out/obj/sys.o"
"${cross}ar" rcD "$out/libc.a" "$out"/obj/*.o
"${cross}ranlib" -D "$out/libc.a"
