# The release file

A release is one UF2 file. A user holds BOOTSEL, plugs the Fruit Jam in, and copies the file to the drive that
appears (`RP2350`); the boot ROM writes it to flash and starts it. The file holds three regions, at the addresses the
boot stub reads ([boot.md](boot.md), `boot/stub/boot_map.h`):

| region | address | what | made by |
| --- | --- | --- | --- |
| stub | 0x10000000 | the production boot stub (`P2NUX_WATCHDOG_BOOTSEL` off) | `boot/stub`, the pico-sdk build in [boot.md](boot.md) |
| image | 0x10100000 | the kernel's slot: a length word with `P2NUX_IMAGE_IN_PLACE`, then the `rp2350-wifi` xipImage, run where it is | `tools/kernel-tree.py`, then `tools/pack-image-flash.py --in-place` |
| userland | 0x10900000 | the userland's slot: a length word, then the romfs | `userspace/build.sh` ([userspace/README.md](../userspace/README.md)) |

`tools/release.py build` checks each input as the boot ROM and the stub will read it, writes the UF2 with
`tools/uf2.py`, reads the file back, and checks every region against its input. A manifest beside it records each
region's address, length and SHA-256, and the file's own. The kernel's and the userland's digests are the ones the stub
measures at every boot (`image_hash.c`). `tools/release.py check` repeats the read-back for a file and its manifest.

```bash
B=${P2NUX_BUILD:-~/p2linux-build}
python3 tools/kernel-tree.py build $B/linux-7.3.5-work rp2350-wifi    # a new $B/out/rp2350-wifi/<UTC time>/
python3 tools/pack-image-flash.py $B/out/rp2350-wifi/<UTC time>/Image -o $B/release/Image.flash --in-place
python3 tools/release.py build $B/release/p2nux.uf2 --stub $B/stub/prod/p2nux_m0_stub.bin \
    --image $B/release/Image.flash --userland $B/userland/userland.slot
```

After a copy, `picotool verify p2nux.uf2` from BOOTSEL compares the flash with every byte of the file. The production
build has no software way back to BOOTSEL: that takes the board's BOOTSEL button.

## On the board

2026-11-23, Fruit Jam. The inputs, from this repository at `33bb783`:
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

Not run on this file: a power cycle, and Wi-Fi joined (R1's later steps).
