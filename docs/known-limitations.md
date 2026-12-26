# Known limitations

v0.1 is the base system: boot, shell, screen, keyboard and mouse, SD card and Wi-Fi. This page lists what is outside
that scope and the behaviours worth knowing.

## Scope of v0.1

- **Display:** a text console on HDMI. No graphical desktop in this release.
- **Audio:** not in this release.
- **Boards:** the Adafruit Fruit Jam only, by design.
- **Cores:** Linux uses one of the RP2350's two cores.

## Wi-Fi

- Wi-Fi needs p2nux's c6-nic firmware on the ESP32-C6, published with v0.1 and written to the C6 in a separate,
  optional step ([getting-started.md](getting-started.md#wi-fi-firmware-for-the-esp32-c6)). A C6 running other
  firmware, such as the Fruit Jam's factory firmware, gets no `wlan0`. c6-nic links Espressif's radio libraries,
  published in binary form only.
- There is no first-boot setup. Wi-Fi is joined from the shell with `wifi join` ([getting-started.md](getting-started.md)).

## Access

- The screen's console starts a root shell with no login ([../SECURITY.md](../SECURITY.md)).
- No memory protection between programs: the RP2350 has no MMU, and v0.1 does not use its MPU.

## Memory

- All RAM is the 8 MB of PSRAM, and a program starts into one contiguous block.
- Large files kept in `/tmp`, a ramfs, cannot be reclaimed and can split free memory into smaller blocks, so a large
  program can fail to start with memory still free. Keep large files on the SD card.

## Shell

- Ctrl-C does not interrupt a running `p2sh` loop.
- `test ! EXPR` and `! command` are wrong or missing.

## USB-C

- The release build has no USB serial console: USB-C powers the board and reaches the boot ROM's BOOTSEL drive.
  The development builds' USB serial console has known defects, listed in
  [layers.md](layers.md#known-defects-in-05-rp2350-udc).
