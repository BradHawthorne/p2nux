# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# Sourced with $cross set, $libc_dir this directory and $libc_out the directory build.sh built into: the include path
# of a program built on this libc, and its archive. Only these headers, the UAPI links build.sh makes in
# $libc_out/uapi, and the compiler's own (stddef.h, stdarg.h, stdint-gcc.h) are seen: -nostdinc drops the
# toolchain's C library headers. A program links with -nostdlib, the startup first (../fdpic/start.S, start.c),
# then its objects, then $libc_a and -lgcc.
libc_gcc_include=$("${cross}gcc" -print-file-name=include)
libc_target_include=$(CDPATH= cd -- "$(dirname -- "$("${cross}gcc" -print-libgcc-file-name)")/../../../../arm-uclinuxfdpiceabi/include" && pwd)
libc_cflags="-nostdinc -isystem $libc_dir/include -isystem $libc_out/uapi -isystem $libc_gcc_include"
libc_a=$libc_out/libc.a
