#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# /init, the board's PID 1 and shell, from p2sh.c and parser.c, into OUT:
#     OUT=DIR [CROSS_COMPILE=PREFIX] [P2SH_CARD_TRIES=N] userspace/fruitjam/build.sh
# Then its stack's bound is held (stack_bound.py) and the stripped program checked (../fdpic/check.py).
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
# the board's own libc and startup (../libc, ../fdpic): no other C library is linked or its headers seen
libc_dir=$(CDPATH= cd -- "$here/../libc" && pwd) libc_out=$out/libc
OUT="$libc_out" sh "$libc_dir/build.sh"
. "$libc_dir/flags.sh"
"${cross}gcc" $fdpic_cflags -c "$here/../fdpic/start.S" -o "$out/start.o"
"${cross}gcc" $fdpic_cflags -c "$here/../fdpic/start.c" -o "$out/start_c.o"
# The card's wait (p2sh.c, P2SH_CARD_TRIES): 50 tries unless the build says otherwise
card=${P2SH_CARD_TRIES:+-DP2SH_CARD_TRIES=$P2SH_CARD_TRIES}
# Project paths have no whitespace. The build directory is the working directory, so the .ci files gcc writes beside
# the output are named for it alone; -ffile-prefix-map keeps the checkout's path out of the program.
cd "$out"
# shellcheck disable=SC2086 # the flag lists are word lists by design
"${cross}gcc" $fdpic_cflags $libc_cflags $card -fstack-usage -fcallgraph-info=su -ffile-prefix-map="$here"=. \
    $fdpic_ldflags -Wl,-z,stack-size=8192 -Wl,-Map,"$out/init.map" \
    -nostdlib "$out/start.o" "$out/start_c.o" "$here/p2sh.c" "$here/parser.c" "$libc_a" -lgcc \
    -o "$out/init"
# Every shell and applet runs on those 8 KiB. The deepest path the call graph allows stays under 6 KiB: the rest holds
# the argument and environment block and a signal frame. Each --bound is a recursion the code caps: P2SH_NEST compound
# commands and calls under the top list, $(( )) nested five deep, the star-star walk eight directories; _exit and
# abort reach each other once. A $(command) recurses into no parser - its shell is another process - and its path is
# reported (p2sh_subst). fsck_leaf's directory callback is fsck_on_dir while checking and fsck_on_fix_entry while a
# repair rewrites a directory entry.
"${cross}objdump" -d -t --no-show-raw-insn "$out/init" > "$out/init.objdump"
python3 "$here/stack_bound.py" --limit 6144 --bound exec_list=11 --bound dollar=5 --bound glob_walk=8 --bound _exit=2 \
    --via arith_eval --via glob_walk --via p2sh_subst --indirect fsck_leaf=fsck_on_dir,fsck_on_fix_entry \
    "$out"/init-*.ci "$out/init.objdump" > "$out/init.stack.txt" ||
    { cat "$out/init.stack.txt" >&2; echo "init: stack bound not met" >&2; exit 1; }
"${cross}strip" $fdpic_strip "$out/init"
python3 "$here/../fdpic/check.py" --stack 8192 "$out/init" > "$out/init.check.json" ||
    { cat "$out/init.check.json" >&2; exit 1; }
