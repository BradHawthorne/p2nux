# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
# init's, until it leaves the C library (the shell apps start from start.S and link none: README.md).
# Source after setting cross to the FDPIC compiler's prefix. The C library's own startup only: uClibc's crt1.o and
# crtreloc.o relocate the program and start libc, crti.o and crtn.o frame _init and _fini. GCC's crtbeginT.o and
# crtend.o are left out (-nostartfiles): their C++, unwind and transactional-memory registration puts pointers that
# crtreloc rewrites into the read-only text, which a no-MMU kernel shares between every process running the program
# (README.md).
fdpic_crt1=$("${cross}gcc" -print-file-name=crt1.o)
fdpic_crtreloc=$("${cross}gcc" -print-file-name=crtreloc.o)
fdpic_crti=$("${cross}gcc" -print-file-name=crti.o)
fdpic_crtn=$("${cross}gcc" -print-file-name=crtn.o)
for fdpic_crt in "$fdpic_crt1" "$fdpic_crtreloc" "$fdpic_crti" "$fdpic_crtn"; do
    [ -f "$fdpic_crt" ] || { echo "Missing FDPIC startup object: $fdpic_crt" >&2; exit 2; }
done
