# c6-nic: the ESP32-C6's firmware

<!-- SPDX-License-Identifier: Apache-2.0 -->

The C6 side of the Fruit Jam's Wi-Fi: a frame NIC over the SPI link, to which Linux on the RP2350 is the host
(`fruitjam_c6`, layer 09, [docs/layers.md](../../docs/layers.md)). The C6 runs the Wi-Fi station; Linux runs IPv4.

This directory is a **separate work under Apache-2.0**, ESP-IDF's licence. It links ESP-IDF and Espressif's radio
libraries, which Espressif publishes in binary form only, under Apache-2.0
(`components/esp_wifi/lib` in ESP-IDF). No GPL-2.0-only code of p2nux is linked with it; the two sides meet only
through the link's register map and frame header (`main/nic_core.h`).

| File | What |
| --- | --- |
| `main/nic_core.[ch]` | the pure part: the shared register map and the frame header (host-tested) |
| `main/main.c` | the SPI slave, the link and its frames |
| `main/wifi.[ch]` | the Wi-Fi station: scan, join, leave, status |
| `esp-idf.pin.json` | ESP-IDF's tag and commit, and its compiler |
| `product.pin.json` | the image published with p2nux v0.1: each region's offset, size and SHA-256 |
| `build.sh` | the build: twice in fresh directories, the two byte for byte, and checked against the pin |
| `tests/run.py` | the host tests, under sanitizers and at -O2 |

```bash
python3 firmware/c6-nic/tests/run.py
bash firmware/c6-nic/build.sh $P2NUX_BUILD/c6-nic      # ESP-IDF v5.5.1 under $P2NUX_BUILD/esp (esp-idf.pin.json)
```

The published image (product.pin.json, build `dcfdc180`) was validated on a Fruit Jam's C6 on 2026-11-21: a WPA2
join, a DHCP lease, the clock by NTP, a name looked up and pinged, and 10 joins and leaves. Writing it to the C6 is
described in [docs/getting-started.md](../../docs/getting-started.md#wi-fi-firmware-for-the-esp32-c6). Nothing in
this directory writes the C6, and nothing here writes an eFuse.
