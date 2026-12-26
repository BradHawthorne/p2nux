# The userland

What the kernel boots to: `/init`, which is PID 1, the shell and its applets, and the shell apps. They are packed
into a romfs in the userland's flash slot (0x10900000), which the kernel reads in place as its root
(`root=mtd:userland rootfstype=romfs init=/init` in the device tree's bootargs).

| Path | What |
| --- | --- |
| [build.sh](build.sh) | builds everything below with the FDPIC toolchain, checks it, and packs the slot |
| [fdpic/](fdpic/README.md) | the recipe every program is built with, its startup, and the gate it passes |
| [libc/](libc/README.md) | the board's C library: POSIX's interfaces over Linux's calls, for `/init` |
| [fruitjam/](fruitjam/p2sh.c) | `/init`: `p2sh.c` and `parser.c`; `stack_bound.py` holds its stack to 6 KiB of its 8 |
| [shell-apps/](shell-apps/tinyio.h) | head, tail, wc, grep, cksum, sha256sum, hexdump, clear, uname, reboot and typekeys (types on a virtual keyboard, for tests), over `tinyio` |
| [shell-apps/](shell-apps/tinynet.h) | wifi, netup and ping, the network's tools, over `tinynet` beside `tinyio` |
| [../tools/userland.py](../tools/userland.py) | the slot: the tree's layout, the gate again, the romfs and a manifest |

## Building the slot

With the toolchain built (`toolchain/build.sh`, into `$P2NUX_BUILD/toolchain`):

    userspace/build.sh                         # into $P2NUX_BUILD/userland
    python3 tools/userland.py list ~/p2linux-build/userland/userland.slot
    python3 tools/uf2.py write userland.uf2 0x10900000:$HOME/p2linux-build/userland/userland.slot

`userland.slot` is the slot's bytes (a length word, then the romfs), `userland.romfs` the romfs alone and
`userland.json` every path's mode, size and hash with each program's gate result. The same sources give the same
bytes from any directory.

## What runs

At boot `/init` mounts devtmpfs on `/dev`, proc on `/proc` and a ramfs on `/tmp` (sticky, everyone's: the one place
programs write, since the root is read-only), quiets the console to errors, makes `/dev/initctl` and starts a root
shell on the screen, `/dev/ttyFJ0`, when the kernel has the display console, and one on the USB serial console,
`/dev/ttyGS0`, when it has the USB serial gadget: a development build only, since the production build has no USB
device function (as inittab's respawn lines and getty on tty1). A console the kernel does not have is looked for for
a few seconds and then left alone. Each shell waits for a key (Enter), so a terminal that opens
the port late still sees `/etc/issue` and the `p2sh ready` line; the screen's says "Press Enter to start a shell."
first. Init starts another on a console when its shell ends. `reboot`, `halt` and
`shutdown` ask init, which stops every session, syncs, remounts each block device read-only and restarts or halts;
`reboot bootsel` asks the kernel for the boot ROM's USB mode, for flashing; this repository's kernel compiles that
restart only in a `CONFIG_FRUITJAM_DEV` build, the development identity `rp2350-wifi-dev`
([docs/layers.md](../docs/layers.md), item 7). A production build, the only kind released, restarts as `reboot` does.

Every command in `/bin` but the shell apps is a link to `/init`, which runs the command its name says. The SD card
(`/dev/fjsd1`, ext2; the kernel's driver is layer 08) is checked with `fsck.ext2` and mounted at `/mnt`: init waits up
to 5 s for its partition, which the driver registers about 0.9 s into the boot, and goes on without it when none
comes.

The network's tools drive the Wi-Fi the kernel's C6 driver (layer 09) gives as `wlan0` and `/dev/c6ctl`: `wifi
scan|join [FILE]|leave|status`, where FILE (`/etc/wifi/psk` unless named) holds the network's name and passphrase and
must be root's and mode 0600; `netup wlan0`, DHCP for the address, the route and the name server (written to
`/tmp/run/resolv.conf`, which `/etc/resolv.conf` links to), then the clock set from NTP; `netup -r` stays to renew the
lease, and renews at once on SIGUSR1; `ping HOST [COUNT]`, by address or by name.

## Tests

`python3 tools/test-all.py` runs the host suites: the shell and its applets built for the host (`fruitjam/tests`),
the shell apps over the host's system calls (`shell-apps/tests`), the gate on programs the cross toolchain builds
(`fdpic/tests`), the C library against glibc and the kernel's headers (`libc/tests`), and the packer (`tools/tests/test_userland.py`), which also builds the slot twice and compares.
