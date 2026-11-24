# Working rules: p2nux

p2nux is Linux for one board, the Adafruit Fruit Jam (RP2350B, Arm Cortex-M33, no MMU). These rules bind everyone
who changes this repository, people and AI agents alike. [CONTRIBUTING.md](CONTRIBUTING.md) is the short version.

## What the repository is

- **The aim.** Push the RP2350's Cortex-M33 and the ESP32-C6 to their measured limits, to learn the board's real
  capacity, and be as efficient as possible inside them. Other projects' features and programs are references to
  measure against, never replacements for ours, and each feature here matches or exceeds the feature set of its
  references. Lean describes how a feature is built, never fewer features.
- **Why it is public.** It holds p2nux's work, brought in piece by piece from its development tree through a
  sanitation pass, and it is the home of the kernel series that makes the Cortex-M33 maximally useful in mainline
  Linux, not merely kept there: what this work finds the M33 and a no-MMU kernel can do, offered upstream piece by
  piece. It is the project's clean and professional form: every licence question settled, and every piece made to
  Linux's own development conventions (its interfaces, coding style, Kconfig, device-tree bindings and patch
  form), so that other Linux developers find nothing to contend with. The pass adds considerations to the method
  and changes none of it:
  - **for the public:** the repository is made fit for public acceptance;
  - **for upstream:** each layer answers [the checklist](docs/layers.md), and the work is ordered so that whatever
    is offered to mainline has the least chance of rejection.

  What goes upstream puts Linux's interface in front of the same measured implementation the distribution runs.
- **Linux in front, the bare board behind.** Above the system-call boundary it is Linux as a Linux user expects it:
  the usual shell, files, devices and tools, with no learning curve. Linux features that are unusual on a machine
  without an MMU are included wherever the board can carry them. Below the boundary, the code is shaped to the
  RP2350 and the Fruit Jam: it uses the silicon directly and carries no layer for hardware the board does not have.
- **Measured, not specified.** What the board can do is found on the board. A behaviour is driven to its floor and
  its ceiling, both are captured, and the design's cycles and bits are aligned inside them. A datasheet, a
  specification or another project's code says what to try, not what is true here. Until the board has measured
  it, a claim is a hypothesis, and it names the measurement that will settle it.
- **Capacity is used.** A block the board has and nothing uses (a core, a DMA channel, a PIO state machine, a crypto
  block, a timer) is planned into the work. Each new user states what it owns, and shows that every existing gate
  held before and after it arrived.
- **One board.** The distribution targets the Fruit Jam only. Portability never costs it bytes, cycles or
  capacity; a change made for another target shows a measured zero cost on the Fruit Jam, or it is not made. The
  kernel series offered upstream may also carry other RP2350 boards, each with a minimal device tree.
- **Built from this repository alone.** Every input from elsewhere (release archives, other projects' patches and
  configurations) is fetched from its origin and checked by sha256 before use. Nothing is fetched unpinned, and
  nothing that is built reaches outside the repository and its pinned inputs.
- **Assembled in order, behind gates.** The repository grows one piece at a time, each piece entering only after
  its gate passes here. A piece that reproduces earlier work must reproduce it byte for byte before it is improved.

## Rules

1. **Verify before building on a claim.** Treat every document, this one included, as possibly stale. Primary
   evidence, strongest first, is raw board output, then the board's schematic, then the source of the code in
   question or a command run now. A datasheet or another project's code is a hypothesis about the hardware until
   the board measures it. A claim that carries weight cites its evidence.
2. **Strip, repair, sharpen, keep.** Generic mechanism goes, through the configuration or by deletion only: code for
   hardware the board does not have, and layers over a single implementation that neither a user nor the upstream
   series needs. User-visible Linux features stay. Change upstream Linux in only two cases:
   - **repair**, where its assumption is false on this board;
   - **sharpen**, where we know something upstream cannot and have measured it on the board. Record upstream's
     behaviour, so the change can be reversed.

   Otherwise keep upstream's code: its generality is usually compressed experience. Size alone is a tiebreak, never
   a reason.
3. **One licence.** Everything this repository authors is GPL-2.0-only, and the aim is that everything it ships is
   too. Each source file (code, scripts, build files) starts with an `SPDX-License-Identifier: GPL-2.0-only` line
   and its author's copyright; documentation and data files, the kernel configurations among them, are covered by
   LICENSE. One exception, so that device-tree files can go upstream and be reused by other projects: a DT binding
   is `(GPL-2.0-only OR BSD-2-Clause)`, as Linux's `Documentation/devicetree/bindings/submitting-patches.rst`
   requires, and a `.dts`/`.dtsi` is `(GPL-2.0-only OR MIT)`; every line of them is ours, as dual licensing needs.
   Other people's work, under any licence, is an input pinned by hash and is never copied into the tree.
   Linux itself, the C library and the compiler's runtime are the platform the repository builds on. Any other
   project's program is a test input, never part of an image the repository builds.
   Where our code meets theirs, it is distilled: the facts and the arithmetic from primary sources, the code written
   here ([docs/provenance.md](docs/provenance.md)). The kernel changes are patches to GPL-2.0 Linux, carried as
   files of this repository.
4. **Evidence is immutable.** A gate's result is written by its tool: the raw bytes received, the hashes of what
   was tested, the source commit. A hand-written result is a claim, not evidence. A recorded result is never edited;
   a new measurement is a new record.
5. **Build outside the repository.** Builds, downloads and caches live under `$P2NUX_BUILD` (default
   `~/p2linux-build`). Clean up after every step: no stray files, no stale build trees, no leftover scaffolding.
   A result's document matters more than its raw archive. Nothing secret enters the repository, a capture or a
   log: no credential or key, no network name or address, no device identifier; `tools/ip-check.py` scans for them.
6. **One step at a time.** Work one item: implement it, gate it, commit it with its documentation, then the next.
   Every commit leaves the repository coherent for whoever takes over.
7. **Who wrote it.** Every commit carries its author's `Signed-off-by:`, the Developer Certificate of Origin, and
   only a person signs off. An AI agent shows the person the commit and adds that line only on the person's explicit
   OK for that commit. AI assistance is disclosed in each commit with `Assisted-by: AGENT:MODEL`, naming the agent
   and the model that ran. `tools/git-hooks/commit-msg` refuses a commit without the sign-off. A series sent to Linux follows the
   kernel's process documents instead: it carries none of this repository's trailers, only its human author's
   `Signed-off-by:`, and its cover letter states the tools used, how they were directed, what they wrote and how
   the series was tested.
8. **Technical only.** No political, social, religious or advocacy content anywhere in the project, and no opinions
   about people, vendors or communities. Disagreements are engineering questions, settled by measurement.
9. **The owner decides** product scope, licences, and anything irreversible or public, a push to this repository
   included. Ask when a rule leaves a gap.

## Where things are

| Path | What |
| --- | --- |
| [toolchain/](toolchain/build.sh) | the FDPIC cross toolchain's recipe ([docs/toolchain.md](docs/toolchain.md)) |
| [tools/git-hooks/](tools/git-hooks/commit-msg) | the commit-msg hook (rule 7) |
| [kernel/](kernel/layers/series.json) | the kernel's inputs: the pin, the layers, the owned files, the identities ([docs/kernel.md](docs/kernel.md)) |
| [boot/stub/](boot/stub/CMakeLists.txt) | the boot stub the boot ROM starts from flash ([docs/boot.md](docs/boot.md)) |
| [userspace/](userspace/README.md) | the userland the kernel boots to: `/init` and its shell, the shell apps and the network's tools, the board's C library, the FDPIC recipe and gate; `tools/userland.py` packs its flash slot |
| [tools/](tools/) | `kernel-tree.py` and `kernel-layers.py` (the kernel), `stub-build.py` and `firstlight.py` (the stub), `userland.py`, `romfs.py`, `uf2.py`, `pack-image-flash.py` and `release.py` (the images), `ip-check.py` (rules 3 and 5), `test-all.py` (every host test) |

Before each commit: `python3 tools/ip-check.py` and `python3 tools/test-all.py`.
