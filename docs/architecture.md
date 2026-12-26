# Architecture

An overview of how p2nux is put together. The detailed pages are linked from each section.

## Design philosophy

- **A min-max thought experiment.** p2nux asks how much Linux on the RP2350's Cortex-M33 can be optimized: the
  leanest use of every cycle and every bit, pushing the Cortex-M33 and the ESP32-C6 to their measured limits and
  being as efficient as possible within them. The capacity this frees is headroom for capabilities, such as the
  display, Wi-Fi and the shell, that this class of chip would not otherwise have to spare. Lean describes how a
  feature is built, never fewer features: each feature matches or exceeds the feature set of its references.
- **One target.** p2nux supports the Fruit Jam only. Code that exists to serve other boards, buses or chips is
  distilled out of the back end, and what remains is written for this board's hardware. A Linux user still finds
  the usual front: processes, files, signals, terminals and networking.
- **Distil and own.** Linux is pinned and patched, never vendored. Where p2nux's code meets another project's, it
  is distilled: the facts and the arithmetic come from primary sources, and the code is written here
  ([../AGENTS.md](../AGENTS.md), [provenance.md](provenance.md)).
- **Own fixes for what it relies on.** p2nux supports its own builds of the no-MMU parts of Linux it relies on. A
  fix the pinned kernel needs is carried in p2nux's layers until a pinned release has it ([layers.md](layers.md)).
- **Constants over discovery.** With one board, hardware values such as pins and clocks are fixed, and the drivers
  are written to them; the SD driver, for one, derives its bit timing from the system clock and refuses any clock
  other than 324 MHz ([layers.md](layers.md), layer 08).
- **Measured on the board.** Every claim rests on tests run on the Fruit Jam, before and after each change, and
  every kernel identity the pin supports builds byte for byte the same from any fresh tree.

## The machine

The Fruit Jam's RP2350B has two Cortex-M33 cores, no MMU, 520 KB of SRAM, 8 MB of PSRAM and 16 MB of flash. Linux
runs on one core. All of its RAM is the PSRAM; the flash holds code and the root filesystem, read in place through
the chip's XIP cache. The board has no hardware USB host, SD host or display controller that Linux can use, so
p2nux drives the SD card and the USB host with the RP2350's PIO state machines and the display with its HSTX port.
See [hardware.md](hardware.md).

## Boot

1. The RP2350 boot ROM starts p2nux's **boot stub** from flash.
2. The stub sets the clocks (324 MHz) and PSRAM, measures the kernel and userland slots, and jumps to the kernel,
   which runs in place from its slot.
3. The kernel mounts the userland's romfs, read in place from its slot, as its root and starts `/init`.
4. `/init` mounts `/dev`, `/proc` and `/tmp`, checks and mounts the SD card's ext2 partition at `/mnt` when there is
   one, and starts a root shell on the screen (and, in a development build, on the USB serial console).

Details: [boot.md](boot.md).

## The kernel

Every kernel is a pinned kernel.org archive, plus an ordered series of patches (the **layers**), plus the files this
repository installs whole, configured by a build **identity**. A tree is made fresh from those inputs, and each
identity the pin supports builds byte for byte the same from any fresh tree.

The layers add, in order, no-MMU fixes, the RP2350 SoC core and its USB device controller, Cortex-M fault handling,
the SD card, the ESP32-C6 as `wlan0`, the development switches, the display and its console, and the USB host.
p2nux follows mainline Linux release by release and carries the Cortex-M, no-MMU and FDPIC support it needs as
layers. Details: [kernel.md](kernel.md), [layers.md](layers.md).

Two kinds of build: **production**, hardened, the kind released, and **development**, instrumented for a bench.

## Memory and processes

With no MMU, every process shares one physical address space. Programs are **FDPIC** binaries, so read-only code
can be shared while each process has its own data. A program is started into one contiguous block of memory.

## Devices

| Device | Front to Linux |
| --- | --- |
| Display (HSTX) | console and tty `ttyFJ0`, 160x45 cells |
| USB host (PIO) | input devices and evdev, `/dev/input/event*`; keyboards type into `ttyFJ0` |
| USB device controller | development builds: serial console `ttyGS0` (mainline `g_serial`); the release build has no USB device function |
| microSD (PIO) | block device `/dev/fjsd` and its partitions |
| ESP32-C6 (PIO SPI link) | network interface `wlan0`, control device `/dev/c6ctl` |

## The userland

`/init`, the shell `p2sh` and its tools, and the network tools `wifi`, `netup` and `ping` are packed as a romfs in
the userland's flash slot. Every program is built on the board's own startup and C library. The root is read-only;
`/tmp` is a ramfs, and the SD card holds files that survive a power cycle. Details:
[../userspace/README.md](../userspace/README.md).

## The release file

A release is one UF2 holding the stub, the kernel slot and the userland slot, with a manifest of each region's
SHA-256, built by one command from one checkout. The ESP32-C6's firmware, c6-nic, is a separate download with its
own reproducible build. Details: [release.md](release.md), [../firmware/c6-nic/README.md](../firmware/c6-nic/README.md).
