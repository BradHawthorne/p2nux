# Security policy

## Supported versions

| Version | Supported |
| --- | --- |
| v0.1 | Yes |

p2nux v0.1 is the first release. The kernel has two builds ([docs/kernel.md](docs/kernel.md)): production, the
only kind released, and development (`CONFIG_FRUITJAM_DEV`), open and instrumented for a developer's bench and never
released.

## The release build

v0.1's release file runs the production build of `rp2350-input` ([docs/release.md](docs/release.md)). It is a
single-user computer for the desk, and it is built to be honest about that:

- **The console is the screen, and it is root's.** init starts a root shell, with no login, on the HDMI console
  (`ttyFJ0`), typed on a USB keyboard ([userspace/README.md](userspace/README.md)). Anyone at the keyboard is root.
- **Nothing on USB-C.** Linux offers no USB device function: no USB serial port, no shell over USB-C, and no
  1200-baud touch into BOOTSEL. The kernel's messages go to the RP2350's UART0 (GPIO44 TX, GPIO45 RX, 3 Mbaud), where
  no shell runs.
- **No raw access from user space.** `/dev/mem` and `/dev/port`, Magic SysRq and debugfs are not built
  (`CONFIG_DEVMEM`, `CONFIG_DEVPORT`, `CONFIG_MAGIC_SYSRQ`, `CONFIG_DEBUG_FS` off), and `reboot bootsel` is not
  honoured. Flashing again takes the board's BOOTSEL button.
- **No network service.** v0.1 starts no server. Wi-Fi is joined from the shell, with a passphrase file that must be
  root's and mode 0600 ([docs/getting-started.md](docs/getting-started.md)).
- **No protection from someone holding the board.** There is no secure boot and no eFuse is written: anyone who can
  hold BOOTSEL, or reach the debug port, can replace the software. The kernel has no MMU, so every program can reach
  the others' memory; user and permission checks are the kernel's, not the hardware's.

## Development builds

Deliberate in a development build, and not a vulnerability there: a USB serial console with a root shell
(`/dev/ttyGS0`); a host on the USB-C port can restart the board into the boot ROM's BOOTSEL with a 1200-baud touch,
and so reflash it; `reboot bootsel` does the same; `/proc/fjudc` changes how the USB controller re-arms;
`/dev/mem`, Magic SysRq and debugfs are built; and the debugger can still reconfigure access control. A production
build has none of these.

## Reporting

Report privately through GitHub's "Report a vulnerability" (the Security tab), or by email to
[brad@aii.gs](mailto:brad@aii.gs). Include what you ran, the commit, and
the raw output that shows the problem. There is no bug bounty and no guaranteed response time. A confirmed issue is
fixed with a test that fails before the fix and passes after it.
