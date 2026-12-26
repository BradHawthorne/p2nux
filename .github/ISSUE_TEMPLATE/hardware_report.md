---
name: Hardware / compatibility report
about: Report test results for an HDMI display, USB keyboard/mouse, microSD card, or Fruit Jam setup
labels: hardware
---

## Setup

- Release / UF2 SHA-256: (e.g. `v0.1`, `663b3da7`)
- HDMI display / capture device:
- USB keyboard / mouse (VID:PID if known):
- microSD card (brand, capacity, filesystem):
- ESP32-C6 firmware: (factory NINA / `c6-nic` build `dcfdc180`)

## Results

- Boot to `Press Enter to start a shell.`: [ ] pass  [ ] fail
- Keyboard input in `p2sh`: [ ] pass  [ ] fail
- microSD ext2 mount at `/mnt`: [ ] pass  [ ] fail  [ ] not tested
- Wi-Fi scan / join / `netup wlan0`: [ ] pass  [ ] fail  [ ] not tested
- Cold power cycle: [ ] pass  [ ] fail

## Notes

Include exact errors or observations. Please **do not** post Wi-Fi passphrases, SSIDs, local IP addresses, or chip IDs.
