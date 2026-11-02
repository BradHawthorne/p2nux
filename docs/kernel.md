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

Today the series is empty: the tree is mainline as released (layer 0), and its one identity, `mainline-mps2`, is
mainline's own `mps2_defconfig` for Arm's Cortex-M boards. The RP2350's support arrives as layers, the SoC core
first.

## Build

```bash
B=${P2NUX_BUILD:-~/p2linux-build}; mkdir -p $B
curl -fL -o $B/linux-7.3.1.tar.xz https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.1.tar.xz
echo "fa595aad93734f829c963c2a90ef7c3673224fd7fdae7b49406e397cde2de231  $B/linux-7.3.1.tar.xz" | sha256sum -c
python3 tools/kernel-tree.py create $B/linux-7.3.1-work          # the archive, the layers, the owned files
python3 tools/kernel-tree.py build  $B/linux-7.3.1-work mainline-mps2   # writes $B/out/mainline-mps2/
```

`create` refuses an existing directory and an archive whose sha256 is not the pin's. `build` refuses a tree whose
owned files differ from the repository's (`sync` reinstalls them), refuses a configuration `olddefconfig` would
change, writes nothing inside the repository, and records `RESULT.json`: the repository commit, every input's hash,
the KBUILD pins, the compiler, the warning count and the Image's sha256, compared with the identity's `expect`. A
mismatch exits 2. The tree's own path never reaches an Image: `build` maps it out of any debug information.

`symdiff OUT_A OUT_B --allow J` holds one build's symbols to another's, except what an allow-list names; `ledger`
reports bytes per subsystem.

## Change a layer

Edit upstream files in a tree, then fold the change into the layer it belongs to:

```bash
python3 tools/kernel-layers.py fold $B/linux-7.3.1-work LAYER
python3 tools/kernel-layers.py verify          # every layer applies in order; owned files one layer each
python3 tools/kernel-layers.py create DIR --upto LAYER     # a tree of the layers up to LAYER, to build alone
```

`fold` applies the change at LAYER and replays every later layer on top. A change to lines a later layer writes does
not apply at LAYER and is refused, naming the layer it belongs in; nothing is written unless the whole series ends at
the edited tree. A layer may create only owned files.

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
