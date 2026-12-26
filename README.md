# p2nux

[![CI](https://github.com/BradHawthorne/p2nux/actions/workflows/ci.yml/badge.svg)](https://github.com/BradHawthorne/p2nux/actions/workflows/ci.yml)

**Mainline Linux on the Adafruit Fruit Jam — lean, reproducible, and built down to the bare silicon.**

p2nux is a single-target Linux distribution for the **Adafruit Fruit Jam** (RP2350B, Arm Cortex-M33, no MMU).
Every cycle and every bit is budgeted for this one board: generic abstractions that the Fruit Jam does not need are
stripped out of the back end so the freed SRAM, PSRAM, and flash headroom goes straight to real Linux features —
a 1280×720 HDMI text console, USB keyboard and mouse host, microSD ext2 storage, and Wi-Fi over the on-board
ESP32-C6.

The kernel runs in place (XIP) from flash, userland programs are FDPIC binaries built on p2nux's own startup and C
library, and the release tracks kernel.org Linux release by release.

![p2nux Linux 7.3.9 HDMI console on Fruit Jam](docs/media/boot.png)

*Live HDMI capture of `ttyFJ0` booting Linux 7.3.9 on the Adafruit Fruit Jam.*

| Spec | p2nux v0.1 |
| --- | --- |
| Board | Adafruit Fruit Jam (RP2350B, Cortex-M33, no MMU, 324 MHz) |
| Kernel | Linux 7.3.9 (stable), XIP from flash (`rp2350-input` production build) |
| Memory | 520 KB SRAM, 8 MB PSRAM (`MemTotal` 8,118,272 B; ~6.5 MB free at shell prompt) |
| Flash | 16 MB (boot stub, kernel slot, read-only romfs userland slot) |
| Display | HDMI via HSTX, 1280×720 @ 60 Hz, 4-bit greyscale, 160×45 text console (`ttyFJ0`) |
| Input | USB-A host via PIO: keyboards and mice as `/dev/input/event*` |
| Storage | microSD (4-bit PIO), ext2 checked with `fsck.ext2` and mounted at `/mnt` |
| Wi-Fi | On-board ESP32-C6 (`wlan0`, `/dev/c6ctl`) via `c6-nic` firmware (up to 406 kB/s RX measured with steady HDMI output) |
| Release image | One UF2 file: `p2nux-v0.1.uf2` (5,104,128 B, 9,969 blocks) |
| SHA-256 | `663b3da713b91f90e68e5c68ca3eb9c3bc7aeb7b9f6b7bffaafc4df76f5a72f7` |

## Quick start (1 minute)

You need an **Adafruit Fruit Jam**, a **USB-C cable**, an **HDMI display**, and a **USB keyboard**.

1. Download [`p2nux-v0.1.uf2`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/p2nux-v0.1.uf2) from the
   [v0.1 release](https://github.com/BradHawthorne/p2nux/releases/tag/v0.1) and verify its checksum:

   ```sh
   sha256sum p2nux-v0.1.uf2
   # 663b3da713b91f90e68e5c68ca3eb9c3bc7aeb7b9f6b7bffaafc4df76f5a72f7  p2nux-v0.1.uf2
   ```

2. Hold **BOOTSEL** on the Fruit Jam while plugging it into USB-C. A drive named `RP2350` appears.
3. Copy `p2nux-v0.1.uf2` to the `RP2350` drive. The boot ROM flashes it and reboots into p2nux.
4. On the HDMI display, press **Enter** on the USB keyboard to start `p2sh`.

Optional: verify flash against the UF2 from BOOTSEL with `picotool verify p2nux-v0.1.uf2`.

For SD card setup, Wi-Fi (`c6-nic` firmware), and shell commands, see
[docs/getting-started.md](docs/getting-started.md).

## Features

Each feature has been verified on a Fruit Jam; see [docs/layers.md](docs/layers.md) and
[docs/release.md](docs/release.md) for dates, hashes, and measurements.

| Feature | Details |
| --- | --- |
| Flash boot to `/init` and shell | p2nux boot stub, which measures and records the slot SHA-256 hashes ([boot](docs/boot.md)) |
| One-file UF2 install | Boot stub, XIP kernel, and romfs userland in one drag-and-drop UF2 ([release file](docs/release.md)) |
| HDMI text console | 1280×720 @ 60 Hz over HSTX, 160×45 console ([layer 11](docs/layers.md)) |
| USB host | Keyboards and mice as `/dev/input/event*` ([layer 12](docs/layers.md)) |
| microSD storage | 4-bit PIO driver, ext2 checked and mounted at boot ([layer 08](docs/layers.md)) |
| Wi-Fi (`wlan0`) | Scan, WPA2 join, DHCP, DNS, NTP, and `ping` over ESP32-C6 ([layer 09](docs/layers.md)) |
| Open C6 firmware | `c6-nic` source (Apache-2.0) and reproducible build ([firmware/c6-nic](firmware/c6-nic/README.md)) |
| Steady video under load | HDMI output holds steady under measured Wi-Fi traffic up to 406 kB/s RX ([layer 11](docs/layers.md)) |
| Self-contained userland | `p2sh`, core utilities, pipes, redirection, and network tools on p2nux's own libc ([userland](userspace/README.md)) |
| Production hardening | No USB serial gadget, no `/dev/mem`, no `/dev/port`, no Magic SysRq, no debugfs ([SECURITY.md](SECURITY.md)) |
| Reproducible builds | Byte-for-byte kernel and UF2 rebuild from one command ([kernel](docs/kernel.md), [release file](docs/release.md)) |

## Troubleshooting and recovery

- **BOOTSEL recovery (no software reset in v0.1):** Production builds disable the USB serial console and software
  BOOTSEL reboot (`1200-baud` touch and `reboot bootsel` are off). To reflash or run `picotool verify`, unplug
  USB-C, hold the physical **BOOTSEL** button, and plug back in.
- **microSD card not mounting at `/mnt`:** Use an MBR-partitioned card with an **ext2** partition (FAT32 and exFAT
  are not supported by the v0.1 kernel). The card is checked with `fsck.ext2` once at boot; card-detect hotplug is
  not supported in v0.1, so insert the card before powering on.
- **ESP32-C6 Wi-Fi firmware warning:** Enabling Wi-Fi replaces the Fruit Jam's factory NINA firmware (used by
  CircuitPython and Arduino) on the ESP32-C6 with p2nux's `c6-nic`. Back up the full 4 MB C6 flash first so you
  can restore it anytime. Because Adafruit's passthrough UF2 does not wire DTR/RTS reset lines, every `esptool`
  command needs `--before no-reset --after no-reset`. Full steps:
  [docs/getting-started.md](docs/getting-started.md#wi-fi-firmware-for-the-esp32-c6).
- **No USB serial console:** This is expected on the release UF2. Kernel messages also appear on RP2350 UART0
  (GPIO44 TX, GPIO45 RX, 3,000,000 baud) for debugging with a 3.3 V serial adapter.
- **HDMI shows no picture:** Confirm a standard 1280×720-capable display is connected before powering on. If using a
  capture card, make sure the card has locked onto the 1280×720 60 Hz signal.
- **Out of memory when launching programs:** All RAM is the 8 MB of PSRAM and `/tmp` is a ramfs. Store large files
  on `/mnt` (the microSD card) rather than `/tmp` to avoid fragmenting contiguous blocks.

## Scope of v0.1

v0.1 is the base system: boot, shell, screen, keyboard and mouse, SD card, and Wi-Fi.

- Text console only; a graphical desktop and audio are outside this release.
- Root shell on the HDMI console with no login; no network services run by default.
- Wi-Fi requires flashing `c6-nic` to the ESP32-C6 in a separate, optional step.
- Single-board target: Adafruit Fruit Jam only, by design.

See [docs/known-limitations.md](docs/known-limitations.md) for the full list.

## Build from source

`tools/release-build.sh` rebuilds the boot stub, Linux 7.3.9 XIP kernel, userland, and `p2nux-v0.1.uf2` byte for
byte from pinned upstream archives:

```sh
tools/release-build.sh "$P2NUX_BUILD/release-v0.1"
```

See [docs/release.md](docs/release.md), [docs/toolchain.md](docs/toolchain.md), [docs/kernel.md](docs/kernel.md),
and [docs/boot.md](docs/boot.md) for prerequisites and verification.

## Documentation

| Page | What it covers |
| --- | --- |
| [Getting started](docs/getting-started.md) | downloading, flashing, consoles, SD card, Wi-Fi, and troubleshooting |
| [Release notes](RELEASE_NOTES.md) | what is in v0.1, checksums, test summary, and what is next |
| [Hardware](docs/hardware.md) | Fruit Jam hardware specs and flash/RAM memory map |
| [Architecture](docs/architecture.md) | boot, kernel, memory, devices, and userland |
| [Known limitations](docs/known-limitations.md) | scope and behaviours worth knowing |
| [Release file](docs/release.md) | UF2 layout, reproducible build, and board verification |
| [Boot](docs/boot.md) | the boot stub and handoff to the kernel |
| [Kernel](docs/kernel.md) | kernel inputs, layer series, and build identities |
| [Layers](docs/layers.md) | each kernel layer and its measurements |
| [Toolchain](docs/toolchain.md) | the FDPIC cross toolchain |
| [Userland](userspace/README.md) | `/init`, `p2sh`, core utilities, and network tools |
| [Provenance](docs/provenance.md) | licensing and clean-room provenance checks |

## How this project is made

p2nux is built by one person working with AI coding assistants, which write most of the code, run the tests on the
board and under QEMU, and draft the documentation. The owner sets the goals, reviews the reasoning and test results,
and decides what is published. Commits made with an assistant say so in an `Assisted-by:` trailer.

Every claim here rests on measurements run on the board. Expert human review is the most valuable contribution
anyone who knows these subsystems can give — see [CONTRIBUTING.md](CONTRIBUTING.md) and
[CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Contact

- Bugs, hardware reports, and patches: [GitHub Issues](https://github.com/BradHawthorne/p2nux/issues) and pull requests
- Security reports: [SECURITY.md](SECURITY.md) (private advisory or [brad@aii.gs](mailto:brad@aii.gs))
- General project or conduct contact: Brad Hawthorne ([brad@aii.gs](mailto:brad@aii.gs))

## Licence

**GPL-2.0-only** ([LICENSE](LICENSE)), except [firmware/c6-nic](firmware/c6-nic/README.md), the ESP32-C6's
firmware, a separate work under **Apache-2.0**. Device-tree alternative licence texts and third-party works fetched
by the build keep their own licences ([NOTICES](NOTICES)).

## Trademarks

Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Raspberry Pi and RP2350 are
trademarks of Raspberry Pi Ltd; Adafruit and Fruit Jam are trademarks of Adafruit Industries; Espressif and ESP32
are trademarks of Espressif Systems. p2nux is an independent project, not endorsed by or affiliated with any of them;
the names are used only to describe the hardware it runs on.
