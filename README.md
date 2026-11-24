# p2nux

Linux for the Adafruit Fruit Jam: an RP2350B (two Arm Cortex-M33 cores, no MMU) with 520 KB of SRAM, 8 MB of PSRAM
and 16 MB of flash, HDMI from the chip's HSTX port, a USB host port behind a hub, a microSD slot, and an ESP32-C6
coprocessor for Wi-Fi.

The goal is to push the RP2350's Cortex-M33 cores and the ESP32-C6 to their measured limits, and to be as efficient
as possible within them. That means a Linux system a Linux user knows without learning anything new, running
directly on the board's hardware, and a Cortex-M33 made maximally useful in mainline Linux, not merely kept there.

## Status

This repository is being assembled one piece at a time, each piece entering only after it passes its test here
([AGENTS.md](AGENTS.md)). Today it holds:

- **The cross toolchain** ([docs/toolchain.md](docs/toolchain.md)): GCC 16.1.0, binutils 2.46.0 and uClibc-ng
  1.0.57 for `arm-uclinuxfdpiceabi`, built from their release archives by `toolchain/build.sh`.
- **The kernel's build** ([docs/kernel.md](docs/kernel.md)): Linux 7.3.5 from its pinned archive, an ordered series
  of patches, and identities built byte for byte from any fresh tree.
- **Layer 1** ([docs/layers.md](docs/layers.md)): two mainline no-MMU fixes, a mainline fix to the XIP kernel's
  `_etext`, the RP2350 SoC core, and its USB device controller as the console. The USB device controller has known
  defects, listed there.
- **Layer 06** ([docs/layers.md](docs/layers.md)): ARMv7-M and ARMv8-M Mainline faults, so a user program's fault is
  its own signal and a kernel stack overflow a panic, where mainline stops the machine.
- **Layer 07**: a backport of Christian Brauner's fix that stops a private mmap of a procfs file deadlocking a no-MMU
  kernel's memory map, carried until the pinned stable release has it.
- **Layer 08**: the Fruit Jam's microSD slot as a block device, `/dev/fjsd` and its partitions.
- **Layer 09**: the ESP32-C6, running this project's c6-nic firmware, as `wlan0`, with IPv4 networking.
- **Two builds of the kernel** ([docs/kernel.md](docs/kernel.md)): production, hardened, the only kind released, and
  development (`CONFIG_FRUITJAM_DEV`, identity `rp2350-wifi-dev`), open and instrumented for a developer's bench:
  `reboot bootsel`, a host's 1200-baud touch to BOOTSEL, an open debugger.
- **The boot stub** ([docs/boot.md](docs/boot.md)): `boot/stub`, which the boot ROM starts from flash; it brings the
  board up and jumps to the kernel, which runs in place.
- **The userland** ([userspace/README.md](userspace/README.md)): `/init` and its shell, the shell apps, and `wifi`,
  `netup` and `ping`, packed as a romfs into the userland's flash slot. Every program is built on the board's own
  startup and C library (`userspace/libc`); none links uClibc-ng.
- **The flashing tools**: `tools/uf2.py` and `tools/pack-image-flash.py`, for the stub, the Image and the slot,
  and `tools/release.py`, which puts all three in one UF2 for the BOOTSEL drive ([docs/release.md](docs/release.md)).

On 2026-11-22 the board booted from this repository alone: its boot stub, the `rp2350-wifi` Image (`3d35f7d3`) and
its userland. The checks covered files, accounts, jobs and signals, and the card (checked and mounted at boot, read
past 2 GiB). On 2026-11-21 the same Image joined a WPA2 network, took a DHCP lease and answered pings by address and
by name (with test builds of the network tools, since rebuilt here on the board's own C library and run again on
2026-11-22). The development build `rp2350-wifi-dev` ran the same day and reached BOOTSEL from `reboot bootsel` in
1 s. The layer-1-only Image on 7.3.5 has not run on the board.

Next: the first release, a production build of the base shell and Wi-Fi in one UF2, set up on first boot.

## How this project is made

p2nux is built by one person working with an AI coding assistant (Claude, from Anthropic). The assistant writes
most of the code, runs the tests on the board and under QEMU, and drafts the documentation. The owner sets the
goals, reviews the reasoning and the test results, and decides what is published. Commits made with the assistant
say so in an `Assisted-by:` trailer.

We are plain about what that means. So far, no human expert has reviewed most of this code. Every claim here
rests on tests run on the board, before and after each change. But passing tests is not the same as review by
someone who knows the subsystem.

So the project runs in two steps:

1. **Make it work at all.** A Linux system that boots and runs on the Fruit Jam, tested on the hardware, released
   as one image.
2. **Human review and refinement.** As the project gains users and peers, we want people who know these parts of
   Linux to review the code, question it and improve it. Patches sent to mainline Linux follow the kernel's own
   rules for AI-assisted work. We keep them small and send reports where an expert can write a better fix.

If you know this area, review is the most useful thing you can give. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Licence

GPL-2.0-only ([LICENSE](LICENSE)). Third-party works the build fetches keep their own licences ([NOTICES](NOTICES)).
How the tree is kept to one licence: [docs/provenance.md](docs/provenance.md).

## Trademarks

Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Raspberry Pi and RP2350 are
trademarks of Raspberry Pi Ltd; Adafruit and Fruit Jam are trademarks of Adafruit Industries; Espressif and ESP32
are trademarks of Espressif Systems. p2nux is an independent project, not endorsed by or affiliated with any of them;
the names are used only to describe the hardware it runs on.
