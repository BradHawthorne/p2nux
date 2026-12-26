# The kernel

Every kernel this repository builds is the pinned kernel.org archive, plus an ordered series of patches (the
layers), plus files the repository installs whole (the owned files), configured by an identity. Nothing else about a
tree counts: a tree is made fresh from those inputs, and a build of an identity is byte for byte the same from any
fresh tree on any host with the pinned toolchain.

| Input | What |
| --- | --- |
| [kernel/tree/linux-7.3.9.pin.json](../kernel/tree/linux-7.3.9.pin.json) | the archive (Linux 7.3.9, its kernel.org sha256) and the cross toolchain ([toolchain.md](toolchain.md)) |
| [kernel/layers/series.json](../kernel/layers/series.json) | the layers in order, each `kernel/layers/<name>.patch` and the owned files it installs |
| [kernel/tree/owned-files.json](../kernel/tree/owned-files.json) | the owned files: repository path, tree path, mode |
| [kernel/identities/](../kernel/identities/) | one `<name>.json` and `<name>.config` per build: the configuration, the KBUILD pins, the expected hash |

The series holds layer 1 ([layers.md](layers.md)): two mainline no-MMU fixes (01-02), a mainline fix to the XIP
kernel's `_etext` (03), the RP2350 SoC core (04) and its USB device controller, the console (05); then the v7-M
faults (06), a backported no-MMU procfs fix (07), the Fruit Jam's SD card slot (08) and its ESP32-C6 as `wlan0` (09).
Each identity names the layers it is built on
(`upto`; absent, the whole series), and `build` refuses a tree of other layers:

| Identity | Layers | What |
| --- | --- | --- |
| `mainline-mps2` | 0: none | mainline as released, with its own `mps2_defconfig` for Arm's Cortex-M boards; unsupported on 7.3.9, which does not link for NOMMU as released, so `build` refuses it with that reason |
| `rp2350-layer1` | 01-05 | the Fruit Jam's xipImage, read in place from flash |
| `rp2350-faults` | 01-07 | the same, with user faults as signals and a kernel stack overflow as a panic, and a backported no-MMU procfs fix |
| `rp2350-sd` | 01-08 | the same, with the SD card slot as `/dev/fjsd` and its partitions |
| `rp2350-wifi` | 01-09 | the same, with IPv4 networking and the ESP32-C6, running c6-nic, as `wlan0` and `/dev/c6ctl` |
| `rp2350-wifi-dev` | 01-10 | the development build of `rp2350-wifi`: `FRUITJAM_DEV` on (layer 10), open and instrumented for a bench; never released |
| `rp2350-display` | 01-11 | `rp2350-wifi` with the display and its console, `ttyFJ0` (layer 11) |
| `rp2350-display-dev` | 01-11 | the development build of `rp2350-display`; never released |
| `rp2350-input` | 01-12 | `rp2350-display` with the USB host: keyboards type into `ttyFJ0`, keyboards and mice are `/dev/input/event*` (layer 12) |
| `rp2350-input-dev` | 01-12 | the development build of `rp2350-input`, with a virtual keyboard for `typekeys`; never released |

## The pin and the submission base

The pin is the current stable release, so the board runs what users run. A patch offered upstream is not made
against the pin: mainline takes new work and fixes on the receiving maintainer's tree (the mm tree's `mm-unstable`
for `mm/`, tip for irqchip and timers, the soc tree for platforms, `usb-next` for gadget drivers), and stable takes a
fix only after it is in mainline, through its `Fixes:` and `Cc: stable` tags. So each upstream patch is the layer
rebased onto that tree at the time it is sent, built and checked there, with `base-commit:` naming it; the layer in
this repository stays on the pin. The stable kernels that carry a fix later are where the layer is dropped from the
series. p2nux supports its own builds of the no-MMU parts it relies on: a fix the pinned release needs is carried in
a layer, whether or not it is sent anywhere, until a pinned release has it. Layer 01's move of `mmdrop_async()`,
which 7.3.9 needs on NOMMU, is one ([layers.md](layers.md)).

## Build

The host is Linux with the cross toolchain ([toolchain.md](toolchain.md)), whose apt line also brings what the kernel
build runs on the host: gcc and make (build-essential), flex and bison. The build needs as well bc, perl, tar and xz
(xz-utils), the tools need python3 (the standard library only) and git, and the archive is fetched with curl.
Measured with host gcc 13.3.0, make 4.3, flex 2.6.4, bison 3.8.2, bc 1.07.1, perl 5.38.2, tar 1.35, xz 5.4.5,
git 2.43.0 and Python 3.12.3 (Ubuntu 24.04). No identity builds modules, an initramfs or BTF, so neither openssl,
cpio nor pahole is needed.

```bash
B=${P2NUX_BUILD:-~/p2linux-build}; mkdir -p $B
curl -fL -o $B/linux-7.3.9.tar.xz https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.9.tar.xz
echo "0b4e36affa68dcfe85fee4575e1760060fbf5d47b1794d63f9509c1a5dcc34ae  $B/linux-7.3.9.tar.xz" | sha256sum -c
python3 tools/kernel-tree.py create $B/linux-7.3.9-work          # the archive, every layer, the owned files
python3 tools/kernel-tree.py build  $B/linux-7.3.9-work rp2350-faults   # a new $B/out/rp2350-faults/<UTC time>/
python3 tools/kernel-tree.py create $B/linux-7.3.9-l1 --upto 05-rp2350-udc   # layer 1 alone
python3 tools/kernel-tree.py build  $B/linux-7.3.9-l1 rp2350-layer1
```

`create` refuses an existing directory, a directory inside the repository or holding it, and an archive whose sha256 is not the
pin's; a missing archive is refused with the line that fetches it. It records what it made the tree from
(`.p2nux-tree`) and the sha256 of every upstream file (`.p2nux-manifest`). Every path an owned file is written,
removed or read through is checked first: none may leave its tree or the repository. Every row of owned-files.json is
checked, whatever `--upto` keeps, its mode is 0644 or 0755, and every owned file the series names has a row. Every
input is read before the directory is made, and a `create` that fails after that removes the directory it made.

`build` refuses:
- a tree `create` did not make, or one whose recorded inputs are no longer the repository's;
- an upstream file that differs from what `create` recorded (fold the edit into a layer and make a new tree;
  `--dev-tree` builds it anyway, records the changed files, and never counts as a match);
- owned files that differ from the repository's (`sync` reinstalls them);
- a toolchain whose version lines are not the pin's, and a configuration `olddefconfig` would change;
- an identity whose `config` is not a plain repository path; it is read from the identity's pinned commit when it
  names one (`tree_commit`), else from the working tree;
- an identity with no expected hash, unless `--no-expect` is given for a first measurement, and then a tree that was
  built before: only a fresh tree's Image may become an identity's `expect`.

Each run writes a new directory, never an existing one (`--out` must be absent or empty). Its `RESULT.json` says
whether it built, and if not, the stage at which it stopped. A run that built also records the repository commit and
its uncommitted changes, every input's hash, the builder's own hash, the toolchain's binaries' hashes, the KBUILD
pins, the warning count and the Image's sha256, compared with the identity's `expect`. A mismatch exits 2. Every run
records `tree_fresh`, whether the tree had never been built (none of a build's outputs in it); a run on a built tree
warns that its hash is no evidence for an `expect`. The
tree's own path never reaches an Image: `build` maps it out of any debug information. A file added to a tree after
`create` is not seen. It reaches a build only through a recorded file (a Makefile, a Kconfig, an `#include`), or
by shadowing a header.

`symdiff OUT_A OUT_B --allow J` holds one build's symbols to another's, except what an allow-list names. It
compares names, types and sizes, not instructions, and refuses an empty or malformed symbol list. `ledger` reports
bytes per subsystem.

## Change a layer

Edit upstream files in a tree, then fold the change into the layer it belongs to:

```bash
python3 tools/kernel-layers.py fold $B/linux-7.3.9-work LAYER
python3 tools/kernel-layers.py verify          # every layer applies in order; owned files one layer each
python3 tools/kernel-layers.py create DIR --upto LAYER     # a tree of the layers up to LAYER, to build alone
```

`fold` reads a tree `create` made from the working tree, of the whole series, with the layers as they are now: it
takes the tree as the series' wanted end, so a tree of fewer layers, or one made before the layers last changed, would
fold the difference back out of them, and is refused. After a fold the tree's records are written again, since the
tree is then what `create` makes from the new series: `build` takes it, and a second fold from it is checked against
the new layers. The refreshed manifest holds the archive's files only, as `create`'s does, so a tree built before the
fold does not record its build outputs as upstream files.

`fold` applies the change at LAYER and replays every later layer on top. A change to lines a later layer writes does
not apply at LAYER and is refused, naming the layer it belongs in (the first later one it applies on); nothing is
written unless the whole series ends at the edited tree. A layer may create only owned files, and carries contents
only: a mode or symlink change is refused, and so is a file in the tree that is neither upstream's nor owned and that
Linux's `.gitignore` files do not name, since fold would drop it without a word. Make a new file owned. A built
tree adds none: Linux ignores every file a build writes. The archive is checked against the pin before any of these
extract it; `--pristine DIR` takes DIR as given, and refuses one that is not a directory.

## Move to a new kernel release

```bash
P=$B/linux-V-pristine; W=$B/linux-V-rebase
mkdir $P && tar -xf $B/linux-V.tar.xz --strip-components=1 -C $P
python3 tools/kernel-layers.py rebase $P $W          # W: a git repository of the series' files only
python3 tools/kernel-layers.py rebase --continue $W  # after resolving a conflict, until every layer is on V
```

`rebase` replays each layer onto the new release as a three-way merge, so context that only moved goes with it and
nothing is taken by fuzz. A conflict stops it inside the layer it belongs to. When every layer is on the new release,
the patches are rewritten; then the pin moves to the new archive and every identity is rebuilt and measured.
