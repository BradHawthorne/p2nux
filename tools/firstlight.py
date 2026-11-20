#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Step 2's bench: first light (`stub-build.py first-light-ram`) on the board over USB, and its trials.

    python3 tools/firstlight.py ports                 # the board's ACM ports: VID:PID and product, never a serial
    python3 tools/firstlight.py touch [VID:PID]       # a 1200-baud touch: the stub (or the lab image) goes to BOOTSEL
    python3 tools/firstlight.py log VID:PID [WAIT [READ]]
    python3 tools/firstlight.py send VID:PID 'CMD' [READ]
    python3 tools/firstlight.py run                   # load first light into SRAM from BOOTSEL and wait for its port
    python3 tools/firstlight.py touchloop N           # N rounds: run, touch, back to BOOTSEL, timed
    python3 tools/firstlight.py gap MS                # one trial of first light's `gap MS` command (below)

The board's USB serial is the chip's ID and is never printed. `touchloop` compares serials by sha256 only, against
a hash it keeps in the workspace (`$P2NUX_BUILD/private/first-light-serial.sha256`, mode 0600) and never in the
repository: first light must give the same serial as the boot ROM, which reads it from the same OTP.

`gap MS` asks first light to wait MS milliseconds before answering each SETUP, and the trial reports what the host
did with it, from the kernel log (`journalctl -k`), with first light's own SETUP log: the gap at which Linux's
enumeration gives up and resets the device is measured, not assumed from the USB specification's timeouts.

The board is found by VID:PID in sysfs, wherever it is plugged in. picotool is `$PICOTOOL`, else the workspace's
(`$P2NUX_BUILD/sdk/picotool-install/picotool/picotool`); first light is the workspace's
`stub/first-light-ram/first-light-ram.elf`, as stub-build.py writes it.
"""
import argparse
import glob
import hashlib
import os
import select
import subprocess
import sys
import termios
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # tools/, so `python3 -I` finds bench too
import bench.paths as paths  # noqa: E402

STUB = "2e8a:0009"	# the stub and first light (Raspberry Pi's RP2350 PID for the ROM's own boot is 000f)
BOOTSEL = "2e8a:000f"
LAB = "0525:a4a7"	# the kernel's g_serial (Linux's own gadget IDs)


def picotool():
    return os.environ.get("PICOTOOL") or str(paths.build_path("sdk/picotool-install/picotool/picotool"))


def elf():
    return str(paths.build_path("stub/first-light-ram/first-light-ram.elf"))


def usb_devices():
    """(sysfs dir, 'vid:pid') of every USB device: no serial is read here."""
    out = []
    for vid in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        d = Path(vid).parent
        try:
            out.append((d, f"{(d / 'idVendor').read_text().strip()}:{(d / 'idProduct').read_text().strip()}"))
        except OSError:
            pass
    return out


def board(*vidpids):
    for d, vp in usb_devices():
        if vp in vidpids:
            return d, vp
    return None, None


def state():
    """'stub', 'bootsel', 'lab' or None."""
    _, vp = board(STUB, BOOTSEL, LAB)
    return {STUB: "stub", BOOTSEL: "bootsel", LAB: "lab"}.get(vp)


def wait_state(want, limit):
    t = time.monotonic()
    while time.monotonic() - t < limit:
        if state() == want and (want == "bootsel" or ports_of(want)):
            return time.monotonic() - t
        time.sleep(0.02)
    return None


def serial_hash():
    d, _ = board(STUB, BOOTSEL)
    return hashlib.sha256((d / "serial").read_text().strip().encode()).hexdigest() if d else None


def ports():
    out = []
    for tty in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        for up in Path(tty).resolve().parents:
            if (up / "idVendor").exists():
                vp = f"{(up / 'idVendor').read_text().strip()}:{(up / 'idProduct').read_text().strip()}"
                prod = (up / "product").read_text().strip() if (up / "product").exists() else ""
                out.append(("/dev/" + Path(tty).name, vp, prod))
                break
    return out


def ports_of(name):
    vp = {"stub": STUB, "lab": LAB}.get(name)
    return [p for p in ports() if p[1] == vp]


def find(vidpid=None, timeout=0.0):
    t0 = time.monotonic()
    while True:
        for p in ports():
            if vidpid is None or p[1] == vidpid:
                return p
        if time.monotonic() - t0 >= timeout:
            return None
        time.sleep(0.2)


def open_port(dev, baud=termios.B115200):
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | termios.HUPCL
    a[4] = a[5] = baud
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def touch(dev):
    fd = open_port(dev, termios.B1200)
    time.sleep(0.3)
    os.close(fd)


def read(fd, seconds):
    buf = b""
    t0 = time.monotonic()
    while time.monotonic() - t0 < seconds:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                d = os.read(fd, 4096)
            except OSError:
                break
            if not d:
                break
            buf += d
    return buf.decode(errors="replace")


def send(vidpid, line, seconds):
    p = find(vidpid, timeout=10)
    if not p:
        sys.exit(f"no port {vidpid}")
    fd = open_port(p[0])
    read(fd, 1.0)
    os.write(fd, (line + "\n").encode())
    out = read(fd, seconds)
    os.close(fd)
    return out


def to_bootsel():
    s = state()
    if s == "bootsel":
        return True
    if s in ("stub", "lab"):
        p = ports_of(s)
        if p:
            touch(p[0][0])
    return wait_state("bootsel", 10) is not None


def run():
    if not to_bootsel():
        sys.exit("the board is not in BOOTSEL and no touch took it there")
    r = subprocess.run([picotool(), "load", "-x", elf()], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"picotool load -x failed ({r.returncode})")
    return wait_state("stub", 10)


def touchloop(n):
    private = paths.build_path("private")
    private.mkdir(mode=0o700, exist_ok=True)
    ref = private / "first-light-serial.sha256"
    ok = 0
    for i in range(n):
        if not to_bootsel():
            print(f"{i}: not in BOOTSEL")
            break
        rom = serial_hash()
        if not ref.exists():
            old = os.umask(0o077)
            ref.write_text(rom)
            os.umask(old)
            print(f"{i}: the ROM's serial hash recorded in {ref}")
        up = run()
        if up is None:
            print(f"{i}: first light did not enumerate")
            break
        same = serial_hash() == ref.read_text()
        rom_same = rom == ref.read_text()
        p = ports_of("stub")
        touch(p[0][0])
        back = wait_state("bootsel", 10)
        print(f"{i}: up {up:.2f} s; serial {'matches' if same else 'DIFFERS FROM'} the ROM's "
              f"(ROM {'unchanged' if rom_same else 'CHANGED'}); touch to BOOTSEL "
              f"{'never' if back is None else f'{back:.2f} s'}")
        if back is None or not same:
            break
        ok += 1
    print(f"{ok}/{n} rounds")
    return ok == n


def kernel_log(since):
    log = subprocess.run(["journalctl", "-k", "--since", since, "--no-pager", "-o", "cat"],
                         capture_output=True, text=True).stdout
    return [ln for ln in log.splitlines() if ("usb " in ln or "cdc_acm" in ln)
            and not any(k in ln for k in ("SerialNumber", "Product:", "Manufacturer:", "strings:"))]


def gap(ms):
    """One trial. The reconnect may be a new device to the host or only a reset of the old one, which keeps its
    device number, so the end is read from the host's log: the ACM port bound again, or the deadline, about thirty
    SETUPs' worth of the gap past the host's own retries."""
    if run() is None:
        sys.exit("first light did not enumerate")
    time.sleep(1.1)	# journalctl's --since is in whole seconds: keep the run's own enumeration out of the trial
    since = time.strftime("%Y-%m-%d %H:%M:%S")
    reply = [ln for ln in send(STUB, f"gap {ms}", 1).splitlines() if ln.startswith("gap")]
    print(reply[0] if reply else "no reply to the gap command")
    t0 = time.monotonic()
    deadline = 20 + 30 * ms / 1000
    while time.monotonic() - t0 < deadline:
        time.sleep(0.5)
        if ports_of("stub") and any("ttyACM" in ln for ln in kernel_log(since)):
            break
    print(f"{time.monotonic() - t0:.1f} s; the host's kernel log:")
    print("\n".join(kernel_log(since)[:12]))
    time.sleep(1)
    print(send(STUB, "setups", 2))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("ports")
    t = sub.add_parser("touch")
    t.add_argument("vidpid", nargs="?")
    lg = sub.add_parser("log")
    lg.add_argument("vidpid")
    lg.add_argument("wait", nargs="?", type=float, default=10)
    lg.add_argument("read", nargs="?", type=float, default=3)
    s = sub.add_parser("send")
    s.add_argument("vidpid")
    s.add_argument("line")
    s.add_argument("read", nargs="?", type=float, default=3)
    sub.add_parser("run")
    tl = sub.add_parser("touchloop")
    tl.add_argument("n", type=int)
    g = sub.add_parser("gap")
    g.add_argument("ms", type=int)
    a = ap.parse_args()
    if a.cmd == "ports":
        for p in ports():
            print(*p)
    elif a.cmd == "touch":
        p = find(a.vidpid)
        if not p:
            sys.exit("no port")
        print("touch", p[0], p[1])
        touch(p[0])
    elif a.cmd == "log":
        p = find(a.vidpid, timeout=a.wait)
        if not p:
            sys.exit(f"no port {a.vidpid}")
        fd = open_port(p[0])
        print(read(fd, a.read))
        os.close(fd)
    elif a.cmd == "send":
        print(send(a.vidpid, a.line, a.read))
    elif a.cmd == "run":
        up = run()
        print("first light", "never enumerated" if up is None else f"up in {up:.2f} s")
    elif a.cmd == "touchloop":
        sys.exit(0 if touchloop(a.n) else 1)
    elif a.cmd == "gap":
        gap(a.ms)


if __name__ == "__main__":
    main()
