# The kernel

Every kernel this repository builds is the pinned kernel.org archive, plus an ordered series of patches (the
layers), plus files the repository installs whole (the owned files), configured by an identity. Nothing else about a
tree counts: a tree is made fresh from those inputs, and a build of an identity is byte for byte the same from any
fresh tree on any host with the pinned toolchain.

| Input | What |
| --- | --- |
| [kernel/tree/linux-7.3.1.pin.json](../kernel/tree/linux-7.3.1.pin.json) | the archive (Linux 7.3.1, its kernel.org sha256) and the cross toolchain ([toolchain.md](toolchain.md)) |
| [kernel/layers/series.json](../kernel/layers/series.json) | the layers in order, each `kernel/layers/<name>.patch` and the owned files it installs |
| [kernel/tree/owned-files.json](../kernel/tree/owned-files.json) | the owned files: repository path, tree path, mode |
| [kernel/identities/](../kernel/identities/) | one `<name>.json` and `<name>.config` per build: the configuration, the KBUILD pins, the expected hash |

The series holds layer 1 today ([layers.md](layers.md)): two mainline no-MMU fixes (01-02), the RP2350 SoC core (03)
and its USB device controller, the console (04). Each identity names the layers it is built on (`upto`; absent, the
whole series), and `build` refuses a tree of other layers:

| Identity | Layers | What |
| --- | --- | --- |
| `mainline-mps2` | 0: none | mainline as released, with its own `mps2_defconfig` for Arm's Cortex-M boards |
| `rp2350-layer1` | 01-04 | the Fruit Jam's xipImage, read in place from flash |

## Build

```bash
B=${P2NUX_BUILD:-~/p2linux-build}; mkdir -p $B
curl -fL -o $B/linux-7.3.1.tar.xz https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.1.tar.xz
echo "fa595aad93734f829c963c2a90ef7c3673224fd7fdae7b49406e397cde2de231  $B/linux-7.3.1.tar.xz" | sha256sum -c
python3 tools/kernel-tree.py create $B/linux-7.3.1-work          # the archive, the layers, the owned files
python3 tools/kernel-tree.py build  $B/linux-7.3.1-work rp2350-layer1   # a new $B/out/rp2350-layer1/<UTC time>/
python3 tools/kernel-tree.py create $B/linux-7.3.1-l0 --upto 0   # layer 0: the archive alone
python3 tools/kernel-tree.py build  $B/linux-7.3.1-l0 mainline-mps2
```

`create` refuses an existing directory, a directory inside the repository, and an archive whose sha256 is not the
pin's. It records what it made the tree from (`.p2nux-tree`) and the sha256 of every upstream file
(`.p2nux-manifest`). Every path an owned file is written, removed or read through is checked first: none may leave
its tree or the repository.

`build` refuses:
- a tree `create` did not make, or one whose recorded inputs are no longer the repository's;
- an upstream file that differs from what `create` recorded (fold the edit into a layer and make a new tree;
  `--dev-tree` builds it anyway, records the changed files, and never counts as a match);
- owned files that differ from the repository's (`sync` reinstalls them);
- a toolchain whose version lines are not the pin's, and a configuration `olddefconfig` would change.

Each run writes a new directory, never an existing one (`--out` must be absent or empty). Its `RESULT.json` says
whether it built, and if not, the stage at which it stopped. A run that built also records the repository commit and
its uncommitted changes, every input's hash, the builder's own hash, the toolchain's binaries' hashes, the KBUILD
pins, the warning count and the Image's sha256, compared with the identity's `expect`. A mismatch exits 2. The
tree's own path never reaches an Image: `build` maps it out of any debug information. A file added to a tree after
`create` is not seen. It reaches a build only through a recorded file (a Makefile, a Kconfig, an `#include`), or
by shadowing a header.

`symdiff OUT_A OUT_B --allow J` holds one build's symbols to another's, except what an allow-list names. It
compares names, types and sizes, not instructions, and refuses an empty or malformed symbol list. `ledger` reports
bytes per subsystem.

## Change a layer

Edit upstream files in a tree, then fold the change into the layer it belongs to:

```bash
python3 tools/kernel-layers.py fold $B/linux-7.3.1-work LAYER
python3 tools/kernel-layers.py verify          # every layer applies in order; owned files one layer each
python3 tools/kernel-layers.py create DIR --upto LAYER     # a tree of the layers up to LAYER, to build alone
```

`fold` applies the change at LAYER and replays every later layer on top. A change to lines a later layer writes does
not apply at LAYER and is refused, naming the layer it belongs in; nothing is written unless the whole series ends at
the edited tree. A layer may create only owned files, and carries contents only: a mode or symlink change is
refused. The archive is checked against the pin before any of these extract it; `--pristine DIR` takes DIR as given.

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
