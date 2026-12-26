# Getting started

Download the board image [`p2nux-v0.1.uf2`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/p2nux-v0.1.uf2)
from the [v0.1 release page](https://github.com/BradHawthorne/p2nux/releases/tag/v0.1), or build it from
source ([release.md](release.md)).

Expected SHA-256:
`663b3da713b91f90e68e5c68ca3eb9c3bc7aeb7b9f6b7bffaafc4df76f5a72f7`

Check it on Linux with `sha256sum p2nux-v0.1.uf2`, on macOS with `shasum -a 256 p2nux-v0.1.uf2`, or in Windows
PowerShell with `Get-FileHash p2nux-v0.1.uf2 -Algorithm SHA256` (PowerShell prints the hash in upper case).

## What you need

- An Adafruit Fruit Jam (RP2350B).
- A USB-C cable to a computer.
- For the screen: an HDMI display and cable, and a USB keyboard.
- Optional: a microSD card with an ext2 partition, for files that survive a power cycle, and a Wi-Fi network.

## Flash

1. Hold the board's **BOOTSEL** button and plug the USB-C cable in. A drive named `RP2350` appears.
2. Copy `p2nux-v0.1.uf2` to that drive. The boot ROM writes it to flash and starts it.
3. The board boots p2nux. On a display, the boot log appears and ends with `Press Enter to start a shell.`

The production build has no software way back to BOOTSEL. To flash again, unplug USB-C, hold the **BOOTSEL** button,
and plug back in.

To check the flash against the file, put the board in BOOTSEL again and run `picotool verify p2nux-v0.1.uf2`.

## The console

The console is the screen (`ttyFJ0`): press Enter on the USB keyboard to start a shell. The shell is root's, with no
login ([../SECURITY.md](../SECURITY.md)). The release build has no USB serial console; the kernel's messages also go
to the RP2350's UART0 (GPIO44 TX, GPIO45 RX, 3,000,000 baud) for anyone with a 3.3 V serial adapter.

## Commands

Every command in `/bin` is part of v0.1's userland ([userspace/README.md](../userspace/README.md)). Most are links to
`/init`, which runs the command its name says; the shell apps and the network tools are separate programs.

| Commands | What they do |
| --- | --- |
| `sh` | the shell, `p2sh`; its builtins are `cd`, `export`, `history`, `jobs`, `fg`, `bg`, `read` and `exit` |
| `ls`, `cat`, `cp`, `mv`, `rm`, `rmdir`, `ln`, `mkdir`, `touch`, `stat` | list, read, copy, move, remove and link files, make and remove directories (`rm` removes files, `rmdir` an empty directory), and show a file's status |
| `head`, `tail`, `wc`, `grep`, `cmp`, `cksum`, `sha256sum`, `hexdump` | show, count, search, compare, checksum and dump file contents |
| `echo`, `pwd`, `clear`, `sleep`, `true`, `false`, `test`, `[` | print text, show the directory, clear the screen, wait, and test conditions |
| `ps`, `free`, `dmesg`, `uname`, `id`, `whoami`, `date`, `issue` | processes, free memory, the kernel log, system and user identity, the clock, and `/etc/issue` |
| `kill`, `dd`, `chmod`, `chown`, `chgrp` | signal processes, copy blocks, and change permissions and ownership |
| `df`, `du`, `mount`, `umount`, `sync`, `mkfs.ext2`, `fsck.ext2` | disk space, mounts, flushing writes, and making or checking an ext2 filesystem |
| `reboot`, `halt`, `poweroff`, `shutdown` | restart or stop the board through `/init` |
| `wifi`, `netup`, `ping` | scan, join, leave and show Wi-Fi; DHCP, DNS and NTP; test reachability |
| `typekeys` | types text on a virtual keyboard, for tests with no one at the board |

## Files

The root filesystem is a read-only romfs in flash. `/tmp` is in RAM and is where programs write; it is lost at
reboot. An ext2 partition on the microSD card is checked with `fsck.ext2` and mounted at `/mnt` at boot; `/home`
points to `/mnt/home`. Keep large files on the card rather than in `/tmp`
([known-limitations.md](known-limitations.md)).

Format an SD card partition as ext2 on a Linux host (replace `/dev/sdXN` with the card's partition — double-check the
device name so you do not erase the wrong disk):

```sh
sudo mkfs.ext2 -b 4096 -O ^resize_inode,^dir_index -N 65536 -L p2nux /dev/sdXN
```

These options keep the card within what the board's `fsck.ext2` checks in its memory: `-b 4096` sets 4 KiB blocks, `^resize_inode,^dir_index` leaves out the resize inode and hashed directories, and `-N 65536` fixes the inode count. `mkfs.ext2` on the board itself writes this layout and refuses a card over 16 GiB. `fsck.ext2` also checks a card formatted with Linux's default `mkfs.ext2`, which turns on `resize_inode`; on a default-format card over about 5 GB, though, a full check needs more than the board's 8 MB of RAM, so the options above are recommended.

## Wi-Fi

Wi-Fi uses the on-board ESP32-C6 running p2nux's c6-nic firmware. If the C6 runs other firmware, such as the
Fruit Jam's factory firmware, `wlan0` is not registered: write c6-nic first (below).

1. See what is in range:

   ```sh
   wifi scan
   ```

2. Write the network's details to a file. The root filesystem is read-only, so put it on the SD card (or in `/tmp`,
   which is lost at reboot). The file holds the network name on the first line, the passphrase on the second, and
   optionally `any`, `wpa2` or `wpa3` on the third:

   ```sh
   echo 'NETWORK_NAME' > /mnt/wifi.psk
   echo 'PASSPHRASE' >> /mnt/wifi.psk
   chmod 600 /mnt/wifi.psk
   ```

   The file must be root's and mode 0600, or `wifi join` refuses it. Do not put your passphrase in a file you share
   or commit.

3. Join, get an address, and test:

   ```sh
   wifi join /mnt/wifi.psk
   netup wlan0
   wifi status
   ping example.com 4
   ```

   `netup` also sets the clock from NTP. `netup -r` stays running to renew the lease. `wifi leave` drops the link.

## Wi-Fi firmware for the ESP32-C6

c6-nic is published with v0.1 as three files and their SHA-256 sums:
[`bootloader.bin`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/bootloader.bin), [`partition-table.bin`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/partition-table.bin) and
[`c6-nic.bin`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/c6-nic.bin), with [`SHA256SUMS`](https://github.com/BradHawthorne/p2nux/releases/download/v0.1/SHA256SUMS). They are built from [firmware/c6-nic](../firmware/c6-nic/README.md), whose `product.pin.json` holds the same
hashes. It replaces the C6's factory firmware (Adafruit's NINA firmware), which Arduino and CircuitPython programs
use; **keep a backup to put it back**. This step writes the C6's flash only, never the RP2350's eFuses or the C6's.

1. Check the files: `sha256sum -c SHA256SUMS`.
2. Make the RP2350 a programmer for the C6. Follow Adafruit's guide *Adafruit Fruit Jam, Upgrading AirLift Firmware*,
   "Alternative Update Method: Passthrough", to load its passthrough UF2 from BOOTSEL. The board then appears as a
   USB serial port (`PORT` below: `/dev/ttyACM0`, a `/dev/cu.usbmodem` name or `COM3`).
   Adafruit's passthrough does not reset the C6 over the serial port's DTR and RTS lines, so every
   esptool command below adds `--before no-reset --after no-reset`; without them esptool stops
   because it receives no serial data from the C6.
3. With esptool 5 (`pip install esptool`, or `python3 -m pip install esptool`; on Windows, `py -m pip install esptool`), back up the C6's whole flash, then write c6-nic and verify it:

   ```sh
   esptool --chip esp32c6 --port PORT --before no-reset --after no-reset read-flash 0 0x400000 c6-backup.bin
   esptool --chip esp32c6 --port PORT --before no-reset --after no-reset write-flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 c6-nic.bin
   esptool --chip esp32c6 --port PORT --before no-reset --after no-reset verify-flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 c6-nic.bin
   ```

4. Hold BOOTSEL, plug the board in again and copy the p2nux UF2 back ([Flash](#flash)). `wifi scan` now answers.

To go back, write the backup the same way (`write-flash 0x0 c6-backup.bin`, with the same
`--before no-reset --after no-reset`), or follow Adafruit's guide for its
current NINA firmware.

## Troubleshooting

- **Cannot re-enter BOOTSEL from USB:** Expected on v0.1 production builds — there is no USB serial port and no
  1200-baud touch or `reboot bootsel`. Unplug USB-C, hold the physical **BOOTSEL** button, and plug back in.
- **`/mnt` is empty or the SD card does not mount:** v0.1 only mounts **ext2** partitions on an MBR-partitioned
  microSD card (FAT32 and exFAT are not built in). Insert the card before powering on; hotplug card detect is not
  supported in v0.1. If a card still fails to mount, try formatting a single primary ext2 partition and rebooting.
- **`wifi scan` says no device or `wlan0` is missing:** The on-board ESP32-C6 still has factory NINA firmware (or
  another image). Follow [Wi-Fi firmware for the ESP32-C6](#wi-fi-firmware-for-the-esp32-c6) above to flash `c6-nic`.
- **`esptool` says "No serial data received":** Add `--before no-reset --after no-reset` to every `esptool`
  command when using Adafruit's passthrough UF2.
- **Program fails to launch with memory free:** All 8 MB of RAM is PSRAM and `/tmp` lives in RAM. Move large files
  onto `/mnt` (the microSD card) and reboot if memory is fragmented.
- **No HDMI signal:** Connect a 1280×720-capable display before powering on. For serial boot logs, attach a 3.3 V
  USB-UART adapter to GPIO44 (TX) and GPIO45 (RX) at 3,000,000 baud.

## Shut down

`reboot` restarts the board through the boot stub. `halt`, `poweroff` and `shutdown` stop the sessions, sync and
remount the card read-only.
