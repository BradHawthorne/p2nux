# p2nux v0.1 release notes

*A small Christmas present for anyone who ever wanted mainline Linux on a microcontroller: p2nux v0.1 for the
Adafruit Fruit Jam.*

## Download

- **Release image:** [`p2nux-v0.1.uf2`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/p2nux-v0.1.uf2)
  (**5,104,128 bytes**, 9,969 UF2 blocks)
- **UF2 SHA-256:** `663b3da713b91f90e68e5c68ca3eb9c3bc7aeb7b9f6b7bffaafc4df76f5a72f7`
- **Kernel:** Linux 7.3.9 (stable) with p2nux's layers (`rp2350-input` production build)
  - Kernel slot (`Image.flash`) SHA-256: `777317aea74a93c8f55bba87cb3fd842b960b1c65c724084d9bb79185e324d07` (2,381,088 B)
  - Kernel `Image` SHA-256: `1ef42fa1a80ffb0955bf51dd78fa50141dea520d2ebe1238ad69f90949ce5643` (2,381,084 B)
- **Boot stub** SHA-256: `2115a5a6e26410ca618889053fe228d6ca57c1acb32cd0ea7272bfeb96352cd0` (52,736 B)
- **Userland slot** SHA-256: `06e13aa5a9324cce891e209f36d6c9faee04500b2b061f410acd86b471e7c114` (117,764 B)
- **Optional ESP32-C6 Wi-Fi firmware** (`c6-nic` build `dcfdc180`, separate download):
  `c6-nic.bin` SHA-256 `eff5292d56c877156fb820e3bbc7a956f123b1c1447de9138874fa84d3b2d2a7`, with its bootloader and
  partition table ([firmware/c6-nic/product.pin.json](firmware/c6-nic/product.pin.json))
- **Source:** tag `v0.1` in [BradHawthorne/p2nux](https://github.com/BradHawthorne/p2nux) (exact release manifest:
  [release/p2nux-v0.1.pin.json](release/p2nux-v0.1.pin.json))

Also published alongside the UF2: `p2nux-v0.1.json` (manifest), `THIRD-PARTY-LICENSES.txt`, and the `c6-nic`
flash bundle (`bootloader.bin`, `partition-table.bin`, `c6-nic.bin`, `SHA256SUMS`).

## What is in v0.1

- Boot from flash through p2nux's boot stub, which measures and records the slot SHA-256 hashes; Linux runs in place (XIP) from flash.
- HDMI output from HSTX: 1280×720 at 60 Hz, 160×45 text console (`ttyFJ0`).
- USB-A host behind the board's hub: USB keyboards and mice as Linux input devices (`/dev/input/event*`).
- microSD card block device (`/dev/fjsd`); its ext2 partition is checked with `fsck.ext2` and mounted at `/mnt`.
- Wi-Fi through the on-board ESP32-C6 as `wlan0`: scan, WPA2 join, DHCP, DNS, NTP, and `ping`.
- Display holds its picture under Wi-Fi traffic (measured up to 406 kB/s received).
- `p2sh` shell and core utilities built as FDPIC binaries on p2nux's own startup and C library.
- Reproducible builds: `tools/release-build.sh` rebuilds `p2nux-v0.1.uf2` byte for byte, and
  `firmware/c6-nic/build.sh` rebuilds `c6-nic` byte for byte ([docs/release.md](docs/release.md)).
- Production hardening: no USB serial gadget, no `/dev/mem`, no `/dev/port`, no Magic SysRq, and no debugfs
  ([SECURITY.md](SECURITY.md)).
- `udelay` timing loops placed in SRAM (layer 04, 168 B) for stable microsecond delays under XIP.

## Hardware verification (2026-12-17)

The exact release artifact `p2nux-v0.1.uf2` (`663b3da7…`) was verified on an Adafruit Fruit Jam:

- Full 16 MB flash erase (`picotool erase`), then drag-and-drop copy to the `RP2350` BOOTSEL drive.
- Clean boot to HDMI console (`Press Enter to start a shell.` → `p2nux: Linux 7.3.9 on the Fruit Jam (ttyFJ0)` →
  `p2sh ready`).
- Production USB-C state confirmed: no USB serial gadget (`0525:a4a7`) and no BOOTSEL device after boot.
- USB keyboard smoke test passed: `uname -a` (`Linux p2nux 7.3.9 #1 PREEMPT p2nux profile build armv7ml`), `free`
  (`MemTotal` 8,118,272 B, `MemFree` 6,656,000 B), and `wifi scan count=6`.
- Cold power cycle passed.
- `picotool verify p2nux-v0.1.uf2` passed across all three flash regions (stub, image, userland).

The optional `c6-nic` flashing route was also verified on hardware (2026-12-16), confirming that Adafruit's
passthrough UF2 requires `--before no-reset --after no-reset` on every `esptool` command
([docs/getting-started.md](docs/getting-started.md#wi-fi-firmware-for-the-esp32-c6)).

## Known limitations

- Text console only; no graphical desktop and no audio in this release.
- Wi-Fi requires flashing p2nux's `c6-nic` firmware to the ESP32-C6 in a separate, optional step (replaces the
  factory NINA firmware; back up first).
- No first-boot wizard; Wi-Fi is joined from the shell.
- Root shell with no login on the HDMI console; no USB serial console in the release build.
- 8 MB of PSRAM total. Large files in `/tmp` (ramfs) can fragment free memory; keep large files on `/mnt`.
- Ctrl-C does not interrupt a running `p2sh` loop; `test ! EXPR` and `! command` are wrong or missing.

See [docs/known-limitations.md](docs/known-limitations.md).

## What is next (v0.2)

v0.1 stays on the board-verified **Linux 7.3.9** pin. **Linux 7.3.11 (stable)** and **Linux 7.4 (mainline)** are
tracked for **v0.2**, along with an expanded shell userland.

## Licence and contact

**GPL-2.0-only** ([LICENSE](LICENSE)); the ESP32-C6's firmware, `firmware/c6-nic`, is a separate work under
**Apache-2.0**. Third-party works and device-tree alternative licence texts: [NOTICES](NOTICES), and
`THIRD-PARTY-LICENSES.txt` beside the UF2.

Contact: Brad Hawthorne ([brad@aii.gs](mailto:brad@aii.gs)) or
[GitHub Issues](https://github.com/BradHawthorne/p2nux/issues).
