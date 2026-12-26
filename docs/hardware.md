# Hardware

p2nux supports one board, the Adafruit Fruit Jam.

| Part | On the Fruit Jam | In p2nux v0.1 |
| --- | --- | --- |
| Processor | RP2350B, two Arm Cortex-M33 cores | Linux runs on one core; the other stays parked in the boot ROM |
| SRAM | 520 KB | the display's plane and driver buffers, among other uses |
| PSRAM | 8 MB, on the QMI bus | all of Linux's RAM |
| Flash | 16 MB | boot stub, kernel (run in place) and userland, each in its own slot |
| Display | HDMI from the HSTX port | 1280x720 at 60 Hz, 4-bit grey, a 160x45 text console |
| USB device | USB-C port | power, and BOOTSEL for flashing; a serial console (`ttyGS0`) in development builds only |
| USB host | USB-A ports behind a hub, driven by PIO | keyboards and mice as `/dev/input/event*` |
| Storage | microSD slot, 4-bit, driven by PIO | `/dev/fjsd` and its partitions |
| Wi-Fi | ESP32-C6 coprocessor on an SPI link | `wlan0` and `/dev/c6ctl`, with c6-nic firmware on the C6 ([firmware/c6-nic](../firmware/c6-nic/README.md)) |
| Audio | TLV320DAC3100 codec | not in this release |
| Clock | 324 MHz system clock, core regulator at 1.30 V (set by the boot stub) | |

## Memory map, as the boot stub lays it out

| Address | What |
| --- | --- |
| 0x10000000 | boot stub |
| 0x10100000 | kernel slot: a length word, then the kernel, run in place |
| 0x10900000 | userland slot: a length word, then the romfs root |
| 0x11000000 | PSRAM: Linux's RAM |

See [boot.md](boot.md) for the handoff from the stub to the kernel, and [architecture.md](architecture.md) for how
the pieces fit.
