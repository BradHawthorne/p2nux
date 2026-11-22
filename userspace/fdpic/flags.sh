# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# The flags every FDPIC program for the board is built with: one owner for every build script. Source it once
# cross is set, and link each program the one way, on the board's startup (start.S, start.c) and, for a program on
# the C library's interfaces, the board's libc (../libc/flags.sh: $libc_cflags, $libc_a):
#     "${cross}gcc" $fdpic_cflags [its own] $fdpic_ldflags -Wl,-z,stack-size=N \
#         -nostdlib start.o start_c.o SOURCES [$libc_a] -lgcc -o PROGRAM
#     "${cross}strip" $fdpic_strip PROGRAM
#     python3 userspace/fdpic/check.py --stack N PROGRAM
# C11 at -Os, every warning an error; the Cortex-M33 in Thumb with soft float, FDPIC, static; each function and object
# in a section of its own, so the link keeps only what is reached; no frame pointer and no unwind tables (C, no
# exceptions); a static link that is not PIE, with no build ID, no interpreter and no executable stack. The stack a
# program asks for is its own: without an MMU nothing grows it, so -z stack-size is what the kernel gives.
fdpic_cflags="-std=c11 -Os -Wall -Wextra -Werror -mcpu=cortex-m33 -mthumb -mfloat-abi=soft -mfdpic -static
    -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables"
fdpic_ldflags="-Wl,-no-pie,--gc-sections,--build-id=none,--no-dynamic-linker,-z,noexecstack"
fdpic_strip=--strip-unneeded
