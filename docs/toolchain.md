# The cross toolchain

The kernel and the userland are built with an FDPIC cross toolchain for `arm-uclinuxfdpiceabi`: GCC 16.1.0
(C only), binutils 2.46.0, the Linux 7.0 UAPI headers and uClibc-ng 1.0.57. FDPIC lets programs share their read-only
code without an MMU, each with its own data. The toolchain is built with uClibc-ng, but no program of the userland
links it: every one starts on the board's own startup, and `/init` is built on the board's own C library
([../userspace/README.md](../userspace/README.md)).

## Build it

On a Linux host (measured on Ubuntu 24.04, x86-64, host GCC 13.3):

```bash
sudo apt-get install -y build-essential flex bison gawk texinfo zlib1g-dev curl bc xz-utils git python3
toolchain/build.sh --paths             # the paths it will use, checked; nothing fetched or built
toolchain/build.sh                     # about 9 minutes with 32 jobs; installs into $P2NUX_BUILD/toolchain
```

`$P2NUX_BUILD` defaults to `~/p2linux-build`. A first argument chooses another install prefix, which must be outside
the repository. Each of its paths (the workspace, the prefix, the sources, the work directory) is refused when it is
the repository, lies inside it, or holds it, so a clone of the repository inside `$P2NUX_BUILD` is refused; the kernel
tools refuse the same workspace (`tools/bench/paths.py`), and a tree or a run directory that holds the repository. Sources are cached in `$P2NUX_BUILD/sources`, the build runs in `$P2NUX_BUILD/toolchain-build`
(emptied at the start, about 6.6 GB at the end; delete it afterwards), and the tools are
`$P2NUX_BUILD/toolchain/bin/arm-uclinuxfdpiceabi-*`. bc, xz-utils, git and python3 are not the toolchain's: the
kernel build and the tools need them ([kernel.md](kernel.md)). The last lines name the versions:

```
toolchain: done: arm-uclinuxfdpiceabi-gcc (GCC) 16.1.0; GNU ld (GNU Binutils) 2.46.0.20260210
```

## Its inputs

Each is fetched from its origin and checked by sha256 before it is used; the sums are in `toolchain/build.sh`.

| Input | From |
| --- | --- |
| binutils 2.46.0, GCC 16.1.0 | ftp.gnu.org; GCC's prerequisites (GMP, MPFR, MPC, ISL, gettext) by GCC's own `contrib/download_prerequisites`, which checks its sha512 sums |
| Linux 7.0, for its UAPI headers | cdn.kernel.org |
| uClibc-ng 1.0.57 | its release tag on GitHub |
| A binutils revert, the uClibc-ng configuration, two uClibc-ng loader patches | [jserv/cortexm-linux](https://github.com/jserv/cortexm-linux) at commit `ca26c0a` |

The recipe's stages and options are those of cortexm-linux's `build.sh` at `ca26c0a`, which built the toolchain this
project was first developed with. It keeps building the same code:

- **The binutils revert.** binutils 2.46 includes upstream commit `31ed3a9d6914` ("arm: Do not insert stubs needing
  Arm code on Thumb-only cores", 2024). cortexm-linux reverts it, with its hunks rebased onto 2.46; upstream's own
  patch no longer reverses there.
- **The loader patches.** They change uClibc-ng's FDPIC dynamic loader, and with it headers that libc's static
  start-up code includes. A toolchain built without them links every static program on uClibc-ng with 40 bytes less
  `.bss`; the userland links none, so they are kept to build the same toolchain.

When this recipe was written (2026-11-01) its toolchain was measured against cortexm-linux's own, building the same
kernel and userland: the outputs were identical byte for byte. That comparison is not reproducible from this
repository alone. What is: with this toolchain, `tools/kernel-tree.py build` gives each identity the Image hash its
`expect` records, and refuses a toolchain whose version lines differ from the pin's ([kernel.md](kernel.md)). A
change to the recipe is measured that way: the same Images, or a stated reason for each difference.
