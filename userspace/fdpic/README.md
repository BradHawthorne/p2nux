# The FDPIC recipe and its gate

Every program for the board is a static ARM FDPIC ELF, built one way and checked before it is packed.

| File | What |
| --- | --- |
| [flags.sh](flags.sh) | the compiler's, the linker's and the strip's flags, one owner for every build script |
| [start.S](start.S), [start.c](start.c), [fixup.h](fixup.h) | the board's own program startup: the entry, the relocation, then `main` |
| [startup.sh](startup.sh) | the C library's startup objects, linked explicitly with `-nostartfiles` (init, until it leaves the C library) |
| [check.py](check.py) | the gate: the ELF's form, its static fixups, and the rule below |
| [tests/test_check.py](tests/test_check.py) | the recipe against GCC's default startup, on programs built here |
| [tests/test_fixup.py](tests/test_fixup.py) | the relocation's contract on the host, under ASan and UBSan |
| [tests/fixprobe.c](tests/fixprobe.c) | the startup's board probe: pointers to strings, data and functions in initialized data (not shipped) |

## The board's own startup

The shell apps link no C library: `start.S` is their entry, and libgcc (GPL-3.0 with the GCC Runtime Library
Exception) supplies only what the compiler calls. Linux's `binfmt_elf_fdpic` loads each segment where it fits and
passes the program a loadmap in r7 (`ELF_FDPIC_PLAT_INIT`, `struct elf32_fdpic_loadmap`), with argc, argv, envp and
the auxiliary vector on the stack. `start.S` finds `.rofixup` from the pc (it is in the read-only segment with the
code, so no fixup names it), `fixup.h` moves each word the list names by its segment's offset and returns the GOT's
address, the list's last entry, and `start.S` puts it in r9, aligns the stack and calls `main(argc, argv, envp)`;
`main`'s return is the exit status. The kernel clears the bss. A program that holds no pointer has no list and no
GOT, and r9 is 0. The contract is the one the gate below checks, and the one uClibc's `crtreloc.c` meets for init.

## Why the startup is linked by hand

Without an MMU, Linux maps a program's read-only segment once and shares it between every process running the
program: `fs/binfmt_elf_fdpic.c` maps it `MAP_PRIVATE` from the file, and `mm/nommu.c` shares a private mapping that
nothing writes. uClibc's static startup (`libc/sysdeps/linux/arm/crtreloc.c`) rewrites, at every exec, each word the
program's `.rofixup` section names, turning the file's addresses into the process's. A fixup that lands in the
shared read-only segment is therefore applied by the first exec, and the second exec reads the first's process
addresses where it expects the file's and rewrites them wrong.

GCC's `crtbeginT.o`, which a default static link brings in, holds the C++, unwind and transactional-memory
registration, whose pointers sit in the read-only text with fixups on them. The board's programs are C and use none
of it, so the recipe leaves GCC's startup files out (`-nostartfiles`) and links uClibc's own: `crt1.o` and
`crtreloc.o` relocate the program and start the C library, `crti.o` and `crtn.o` frame `_init` and `_fini`. A
program that needed C++ constructors, exception unwinding or transactional memory would need this revisited.

| Candidate | Evaluation |
| --- | --- |
| Leave GCC's registration startup out; keep uClibc's | chosen: no fixup in the text, and no registration code nothing uses |
| Move GCC's startup literals to writable data | rebuilds or owns that registration code, with no user for it |
| Give each process a private copy of the text in the kernel | a copy of the text per process, and a change to the mapping policy |

## The gate

`check.py --stack N PROGRAM...` refuses a program that is not the form the kernel and the static startup take (the
FDPIC OS ABI, an ARM `ET_EXEC`, EABI5 soft float, a Thumb entry in an executable segment, no `PT_INTERP` or
`PT_DYNAMIC`, no runtime relocation section), whose stack is not the one its build asked for, whose `.rofixup` and
GOT break the startup's contract, or that has a fixup in a read-only segment. `tests/test_check.py` builds one
program twice, by the recipe and with GCC's default startup files, and models two execs sharing the read-only
segment as the kernel and crtreloc treat it: the recipe's program keeps every read-only byte across 21 execs, and the
default build's first exec rewrites its shared text, which its second then turns into invalid pointers. The gate
passes the first and refuses the second; it also refuses the recipe's program with its writable segment marked
read-only, and with a stack other than the one asked for. These are host models; repeated execs on the board are
the board's gate.
