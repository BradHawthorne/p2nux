# The release file

A release is one UF2 file. A user holds BOOTSEL, plugs the Fruit Jam in, and copies the file to the drive that
appears (`RP2350`); the boot ROM writes it to flash and starts it. The file holds three regions, at the addresses the
boot stub reads ([boot.md](boot.md), `boot/stub/boot_map.h`):

| region | address | what | made by |
| --- | --- | --- | --- |
| stub | 0x10000000 | the production boot stub (`P2NUX_WATCHDOG_BOOTSEL` off, the build date pinned) | `boot/stub`, the pico-sdk build in [boot.md](boot.md) |
| image | 0x10100000 | the kernel's slot: a length word with `P2NUX_IMAGE_IN_PLACE`, then the `rp2350-input` xipImage, run where it is | `tools/kernel-tree.py`, then `tools/pack-image-flash.py --in-place` |
| userland | 0x10900000 | the userland's slot: a length word, then the romfs | `userspace/build.sh` ([userspace/README.md](../userspace/README.md)) |

The kernel is `rp2350-input`, the production build of the whole series: the display and its console, the USB host
with keyboards and mice, the SD card and Wi-Fi ([kernel.md](kernel.md)). It has no USB device function, so the
console is the screen ([../SECURITY.md](../SECURITY.md)).

`tools/release.py build` checks each input as the boot ROM and the stub will read it, writes the UF2 with
`tools/uf2.py`, reads the file back, and checks every region against its input. A manifest beside it records each
region's address, length, SHA-256 and input file name (never a path), and the file's own. The kernel's and the
userland's digests are the ones the stub measures at every boot (`image_hash.c`). `tools/release.py check` repeats
the read-back for a file and its manifest.

## Building it

One command builds every region from the checkout it runs in, and nothing else: the stub, a fresh kernel tree and its
build, the userland, then the UF2 and its manifest. The kernel must match `rp2350-input`'s expected hash, or it stops.

```bash
tools/release-build.sh $P2NUX_BUILD/release-v0.1      # a new directory, outside the repository
```

It needs what [toolchain.md](toolchain.md), [kernel.md](kernel.md) and [boot.md](boot.md) fetch into
`$P2NUX_BUILD`: the cross toolchain, the pinned kernel archive, pico-sdk 2.1.1, picotool 2.1.1 and the Arm GNU
Toolchain 14.2.Rel1. It writes `SOURCE` (the commit, whether the checkout had changes, and the tree id of its
files), `THIRD-PARTY-LICENSES.txt` (the licence texts of the stub's pico-sdk, TinyUSB, newlib and libgcc parts,
[../NOTICES](../NOTICES)), and prints every file's SHA-256.

After a copy, `picotool verify p2nux-v0.1.uf2` from BOOTSEL compares the flash with every byte of the file. The
production build has no software way back to BOOTSEL: that takes the board's BOOTSEL button.

## v0.1

Built 2026-12-16 by `tools/release-build.sh` on Linux 7.3.9, twice, the same bytes each time:

| file | SHA-256 | bytes |
| --- | --- | --- |
| `p2nux-v0.1.uf2` | `663b3da713b91f90e68e5c68ca3eb9c3bc7aeb7b9f6b7bffaafc4df76f5a72f7` | 5,104,128 (9,969 blocks) |
| stub region | `2115a5a6e26410ca618889053fe228d6ca57c1acb32cd0ea7272bfeb96352cd0` | 52,736 |
| image region (`Image.flash`) | `777317aea74a93c8f55bba87cb3fd842b960b1c65c724084d9bb79185e324d07` | 2,381,088 |
| the `rp2350-input` Image in it | `1ef42fa1a80ffb0955bf51dd78fa50141dea520d2ebe1238ad69f90949ce5643` | 2,381,084 |
| userland region | `06e13aa5a9324cce891e209f36d6c9faee04500b2b061f410acd86b471e7c114` | 117,764 |

### Verified on the Fruit Jam (2026-12-17)

The release UF2 above (`663b3da7…`) was run on the Adafruit Fruit Jam on 2026-12-17:

- The full 16 MB flash was erased with `picotool erase` before flashing.
- `p2nux-v0.1.uf2` was copied to the `RP2350` BOOTSEL drive (drag-and-drop route); the board left BOOTSEL and booted.
- Production USB-C state confirmed: no USB serial gadget (`0525:a4a7`) and no BOOTSEL device (`2e8a:000f`) after boot.
- HDMI output showed the boot prompt and shell (`Press Enter to start a shell.`,
  `p2nux: Linux 7.3.9 on the Fruit Jam (ttyFJ0)`, `p2sh ready`).
- USB keyboard smoke test passed: `uname -a` (`Linux p2nux 7.3.9 #1 PREEMPT p2nux profile build armv7ml`), `free`
  (`MemTotal` 8,118,272 bytes, `MemFree` 6,656,000 bytes), and `wifi scan count=6`.
- Cold power cycle passed.
- From BOOTSEL (via the button), `picotool verify p2nux-v0.1.uf2` exited 0 with all three regions `OK`.

Prior to that run (2026-12-16):

- The `rp2350-input-dev` counterpart was tested on the board with SD ext2 mount, shell smoke, Wi-Fi join, DHCP,
  NTP, and `ping`.
- The public `c6-nic` flashing route was exercised on the board through Adafruit's passthrough UF2, confirming the
  required `--before no-reset --after no-reset` flags for `esptool`
  ([getting-started.md](getting-started.md#wi-fi-firmware-for-the-esp32-c6)).

`udelay` note: on Linux 7.3.9, layer 04 places `udelay`'s timer loop in SRAM (168 B of a 14 KiB span;
`__timer_udelay` and `__timer_const_udelay` confirmed in `.sram.text`). The reference 7.3.9 build measured
1,002–1,004 us for a 1,000 us delay (4/4, within the 1,010 us bound). The production image omits `/proc/fjperf`, so
that timing is reference-measured.

## Earlier: 7.3.5, 2026-11-23

The one-file UF2 was first run on the Fruit Jam on 2026-11-23, from this repository at `33bb783`, with Linux 7.3.5:
- the stub `ba2c6bf5`, rebuilt the same as the one run on 2026-11-21;
- the Image `4c92f6d8`, the `rp2350-wifi` pin, in a slot with `P2NUX_IMAGE_IN_PLACE` (`49c83875`); earlier board runs
  of this Image used a slot without it, which the stub copies to PSRAM first;
- the userland slot `01a82e46`, rebuilt the same as the one run on 2026-11-22.

The UF2 was `bf2c24ef`, 10,052 blocks. The flash was first erased whole with `picotool erase -a`, as a board with
nothing of ours would be. The file was then copied to the ROM's drive (`UF2 Bootloader v1.1`, no RP2350-E10 block),
which took 43 s. The kernel's console answered 47 s after the copy began. Then:
- the shell suite ran: files, links, modes and owners, jobs and signals, the card mounted and written, a read past
  30 GB on the card;
- its output matched the 2026-11-22 run except for PIDs, an mtime and a kernel thread's name;
- the kernel log had no warning, error, BUG or failure, and `wlan0` came up on the C6's c6-nic;
- `reboot` came back through the stub to the same image;
- from BOOTSEL (the button), `picotool verify` of the file passed.

Not run on that file: a power cycle, and Wi-Fi joined.
