# Security policy

p2nux is in development, and no release has been made. The kernel has two builds ([docs/kernel.md](docs/kernel.md)):
production, the hardened one and the only kind released, and development (`CONFIG_FRUITJAM_DEV`), open and
instrumented for a developer's bench.

Deliberate in a development build, and not a vulnerability there: a host on the USB-C port can restart the board
into the boot ROM's BOOTSEL with a 1200-baud touch, and so reflash it; `reboot bootsel` does the same; `/proc/fjudc`
changes how the USB controller re-arms; and the debugger can still reconfigure access control. A production build
has none of these.

Deliberate in both builds today: init starts a root shell, with no login, on the USB serial console (`/dev/ttyGS0`,
[userspace/README.md](userspace/README.md)). The console over USB-C is for development; a release will not depend
on it.

## Reporting

Report privately through GitHub's "Report a vulnerability" (the Security tab). Include what you ran, the commit, and
the raw output that shows the problem. There is no bug bounty and no guaranteed response time. A confirmed issue is
fixed with a test that fails before the fix and passes after it.
