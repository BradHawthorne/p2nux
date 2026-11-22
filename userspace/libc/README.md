# The board's C library

The C library's interfaces for the programs that are written to them (`/init`, the shell and its applets): POSIX's
names and headers, and behind them Linux's system calls on 32-bit Arm, with no other C library. Each structure the
kernel fills or reads is the kernel's own layout, passed through as it is: `struct stat` is the kernel's `stat64`,
`struct statfs` its `statfs64`, `struct dirent` its `linux_dirent64`, `struct sigaction` and `sigset_t` the
`rt_sigaction` call's, `struct termios` the one `TCGETS` takes, `struct timespec` the time64 calls'. The system call
numbers and the constants that are pure come from Linux's UAPI headers, which `build.sh` links in alone; the rest is
here.

| File | What |
| --- | --- |
| [include/](include) | the headers: only what the userland includes, each saying where its layout comes from |
| [sys.h](sys.h), [syscalls.c](syscalls.c), [sys.S](sys.S) | the system calls; `vfork` and `syscall` in assembly |
| [string.c](string.c), [stdlib.c](stdlib.c) | the string functions, `getenv`, `strtoull` and `strtoul` |
| [malloc.c](malloc.c) | one anonymous mapping an allocation: no MMU, no `brk` |
| [dirent.c](dirent.c), [ent.c](ent.c), [ent.h](ent.h) | directories by `getdents64`; `/etc/passwd` and `/etc/group` |
| [term.c](term.c), [data.c](data.c) | the terminal over its ioctls, the signal sets; `errno` and `environ` |
| [build.sh](build.sh), [flags.sh](flags.sh) | `libc.a` and the UAPI links; the include path and link a program uses |
| [tests/test_libc.py](tests/test_libc.py) | against glibc on the host, and against the kernel's headers |

## Choices

- **One process, one thread.** `errno` is a global, and nothing locks. A `vfork` child shares it with its parent
  until it execs, as it shares everything else.
- **Large files.** Every `open` adds `O_LARGEFILE`, `off_t` is 64 bits, and the offset calls are the 64-bit ones
  (`_llseek`, `pread64`, `pwrite64`, `ftruncate64`): a 32-bit machine's kernel refuses a file over 2 GiB to an
  open without it.
- **Time.** `time_t` is 64 bits and the clocks are the time64 calls, so the dates go past 2038.
- **Signals.** `sigaction` passes no restorer: the kernel returns from a handler through the code it writes in the
  signal's frame on the stack, as it does for any program without one.
- **Memory.** No MMU and no `brk`: `malloc` maps each allocation by itself, its size in the 8 bytes before it, and
  `free` unmaps it. This is the scheme the C library before it used here, so the userland's memory use did not move;
  `realloc` keeps a block that already holds the new size.
- **Accounts.** `getpwnam` and the others read the file from the start at each call, a line at a time into a
  256-byte buffer of their own, so the files may be any length; the result lasts until that function's next call.
- **No stdio.** The userland writes with `write(2)`; `stdio.h` declares only `rename`.

`tests/test_libc.py` runs the string, number and environment functions beside glibc's on the host, under prefixed
names; compiles every structure and constant above against Linux's UAPI headers alone and compares the two (where
the kernel's definition is not UAPI the value is pinned, its source named); and checks that `/init` links nothing
of the toolchain's own C library.
