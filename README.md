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

On Linux 7.3.5 the whole series' Image (`rp2350-faults`, `994a2f88`) booted the Fruit Jam to a shell on 2026-11-21,
with the boot stub and userland of the project's lab bench: `/dev` and `/proc` list in full, the boot log has no
warning, error or BUG, and a private mmap of `/proc/maps` fails with ENODEV where the lab kernel without layer 07
deadlocked. The layer-1-only Image on 7.3.5 has not run on the board.

Next: the boot stub, a shell userland and the flashing tools, so that layer 1 boots on the board from this
repository alone.

## Licence

GPL-2.0-only ([LICENSE](LICENSE)). Third-party works the build fetches keep their own licences ([NOTICES](NOTICES)).
How the tree is kept to one licence: [docs/provenance.md](docs/provenance.md).

## Trademarks

Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Raspberry Pi and RP2350 are
trademarks of Raspberry Pi Ltd; Adafruit and Fruit Jam are trademarks of Adafruit Industries; Espressif and ESP32
are trademarks of Espressif Systems. p2nux is an independent project, not endorsed by or affiliated with any of them;
the names are used only to describe the hardware it runs on.
