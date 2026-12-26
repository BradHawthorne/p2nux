#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The userland's flash slot: the root filesystem the kernel reads in place, from the programs userspace/build.sh made.

    python3 tools/userland.py pack BUILD SLOT [--romfs IMAGE] [--manifest JSON]
    python3 tools/userland.py list SLOT

BUILD is userspace/build.sh's output: BUILD/init/init and BUILD/shell-apps/bin/<program>. Every program passes
userspace/fdpic/check.py again here (init asks for an 8 KiB stack, the shell apps for 4 KiB), so nothing reaches the
slot unchecked. The tree is laid out as LAYOUT below and made a romfs by tools/romfs.py; the slot is the boot stub's
(boot/stub/boot_map.h, P2NUX_FLASH_INITRD_ADDR, 0x10900000): a little-endian length word, then the romfs padded to
whole words. The kernel reads the romfs through the device tree's MTD map of the slot's payload
(boot/stub/fruitjam-stub.dts, userland@10900004), which is 4 MiB, so the romfs is at most that. The stub sees "-rom1fs-"
and leaves it in place as the root; nothing is copied. The manifest lists every path with its kind, mode, size and sha256, and the slot's own hash.

    python3 tools/uf2.py write userland.uf2 0x10900000:SLOT

The same programs give the same bytes: no time, owner or build path enters the image.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import sys

TOOLS = Path(__file__).resolve().parent
REPO = TOOLS.parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


romfs = load("romfs", TOOLS / "romfs.py")
fdpic = load("fdpic_check", REPO / "userspace" / "fdpic" / "check.py")

SLOT_ADDR = 0x10900000             # boot_map.h's P2NUX_FLASH_INITRD_ADDR
SLOT_MAX = 0x11000000 - SLOT_ADDR - 4   # P2NUX_INITRD_MAX: to the end of the 16 MiB flash, after the length word
MAP_BYTES = 0x400000               # the device tree's MTD map of the payload, userland@10900004's reg
VOLUME = "userland"
INIT_STACK, APP_STACK = 8192, 4096

# Every command /init answers to by name (p2sh.c's owned(), less the builtins that only a running shell can be:
# export, history, jobs, fg and bg) has a /bin link to /init, so a program that execs it by path finds it and
# `ls /bin` tells the truth. A shell app of the same name replaces its link.
COMMANDS = ("sh echo pwd cd ls cat mkdir cp rm mount umount sync ps free sleep reboot halt poweroff shutdown rmdir "
            "issue kill dd chown chgrp chmod mkfs.ext2 fsck.ext2 stat dmesg mv ln touch date df du cmp test [ true false "
            "id whoami head tail wc grep uname clear").split()
APPS = "head tail wc hexdump clear uname cksum sha256sum reboot grep typekeys".split()
# the network's programs (wlan0, kernel layer 09): their own 8 KiB stacks, for the DHCP and DNS buffers
NET_APPS = "wifi netup ping".split()
NET_STACK = 8192

# The machine's two identities: root, and one user, whose home is on the card init mounts at /mnt (/home links to
# /mnt/home); its passwd entry names the card's path itself
PASSWD = b"root:x:0:0:root:/:/bin/sh\nuser:x:1000:1000:user:/mnt/home/user:/bin/sh\n"
GROUP = b"root:x:0:\nuser:x:1000:\n"
# the system's identity as Linux's conventions keep it: os-release (os-release(5)) for programs, and the issue agetty
# would show, which the console's shell shows with its escapes expanded
OS_RELEASE = (b'NAME="p2nux"\nID=p2nux\nPRETTY_NAME="p2nux on the Fruit Jam"\n'
              b'HOME_URL="https://github.com/BradHawthorne/p2nux"\n')
ISSUE = b"p2nux: \\s \\r on the Fruit Jam (\\l)\n\n"


def layout(build):
    """[(path, kind, mode, data)] in the order a reader lists them; kind is dir, file, symlink or chr (data its
    (major, minor))"""
    init = Path(build) / "init" / "init"
    apps = {a: Path(build) / "shell-apps" / "bin" / a for a in APPS + NET_APPS}
    rows = [("dev", "dir", 0o755, b""),
            # the kernel opens /dev/console for init's standard streams before init mounts devtmpfs over /dev
            ("dev/console", "chr", 0o600, (5, 1)),
            ("init", "file", 0o755, init.read_bytes()),
            ("bin", "dir", 0o755, b""), ("proc", "dir", 0o755, b""), ("mnt", "dir", 0o755, b""),
            # /tmp is the mount point of the ramfs init puts there, everyone's, with the sticky bit: the mount's
            # mode, since romfs keeps neither
            ("tmp", "dir", 0o755, b""),
            ("etc", "dir", 0o755, b""), ("etc/passwd", "file", 0o644, PASSWD), ("etc/group", "file", 0o644, GROUP),
            ("etc/os-release", "file", 0o644, OS_RELEASE), ("etc/issue", "file", 0o644, ISSUE),
            # netup writes the lease's DNS servers into init's runtime directory: the root filesystem is read-only
            ("etc/resolv.conf", "symlink", 0o777, b"/tmp/run/resolv.conf"),
            ("home", "symlink", 0o777, b"/mnt/home")]
    for c in COMMANDS:
        rows.append((f"bin/{c}", "symlink", 0o777, b"/init") if c not in apps else
                    (f"bin/{c}", "file", 0o755, apps[c].read_bytes()))
    rows += [(f"bin/{a}", "file", 0o755, apps[a].read_bytes()) for a in APPS + NET_APPS if a not in COMMANDS]
    return rows


def check(rows):
    """{path: check.py's report} for every program; ValueError for the first that fails"""
    out = {}
    for path, kind, mode, data in rows:
        if kind == "file" and data[:4] == b"\x7fELF":
            stack = INIT_STACK if path == "init" else NET_STACK if path[4:] in NET_APPS else APP_STACK
            try:
                out["/" + path] = fdpic.elf_details(data, stack)
            except ValueError as error:
                raise ValueError(f"/{path}: {error}") from None
    return out


def tree(rows):
    kinds = {"dir": romfs.ROMFH_DIR, "file": romfs.ROMFH_REG, "symlink": romfs.ROMFH_SYM, "chr": romfs.ROMFH_CHR}
    root = romfs.Node(romfs.ROMFH_DIR, True)
    for path, kind, mode, data in rows:
        *parents, name = path.split("/")
        node = root
        for part in parents:
            node = node.children[part]
        if name in node.children:
            raise ValueError(f"/{path} twice")
        dev = data[0] << 16 | data[1] if kind == "chr" else 0
        node.children[name] = romfs.Node(kinds[kind], bool(mode & 0o111) and kind in ("dir", "file"),
                                         data if kind in ("file", "symlink") else b"", dev)
    return root


def slot(image):
    data = image + b"\0" * (-len(image) % 4)
    if len(data) > min(SLOT_MAX, MAP_BYTES):
        raise ValueError(f"the romfs is {len(data)} bytes; the kernel's map of the userland's slot is {MAP_BYTES}")
    return struct.pack("<I", len(data)) + data


def unslot(blob):
    """the romfs a slot holds"""
    (n,) = struct.unpack_from("<I", blob)
    if n > SLOT_MAX or n % 4 or n + 4 > len(blob):
        raise ValueError("not a userland slot: its length word is out of bounds")
    return blob[4:4 + n]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pack(build):
    """(slot bytes, romfs bytes, manifest)"""
    rows = layout(build)
    reports = check(rows)
    image = romfs.build(tree(rows), VOLUME)
    blob = slot(image)
    files = [{"path": "/" + p, "kind": k, "mode": oct(m),
              **({"bytes": len(d), "sha256": sha(d)} if k == "file" else
                 {"target": d.decode()} if k == "symlink" else {"dev": list(d)} if k == "chr" else {})}
             for p, k, m, d in rows]
    manifest = {"slot_address": hex(SLOT_ADDR), "slot_bytes": len(blob), "slot_sha256": sha(blob),
                "romfs_bytes": len(image), "romfs_sha256": sha(image), "volume": VOLUME, "files": files,
                "programs": {p: {"stack": r["requested_stack_bytes"], "static_fixups": r["static_fixup_count"],
                                 "writable_static_fixups": r["writable_static_fixups"]} for p, r in reports.items()}}
    return blob, image, manifest


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack", help="the slot from userspace/build.sh's output")
    p.add_argument("build", type=Path)
    p.add_argument("slot", type=Path)
    p.add_argument("--romfs", type=Path, help="also write the romfs image alone")
    p.add_argument("--manifest", type=Path, help="also write the manifest (JSON)")
    p = sub.add_parser("list", help="every path a slot holds, after checking its checksums")
    p.add_argument("slot", type=Path)
    args = ap.parse_args(argv)
    try:
        if args.cmd == "list":
            for path, row in sorted(romfs.read(unslot(args.slot.read_bytes())).items()):
                print(f"{row['kind']:8} {oct(row['mode']):6} {row['size']:8} {path}")
            return 0
        blob, image, manifest = pack(args.build)
    except (OSError, ValueError) as error:
        print(f"userland: {error}", file=sys.stderr)
        return 1
    args.slot.write_bytes(blob)
    if args.romfs:
        args.romfs.write_bytes(image)
    if args.manifest:
        args.manifest.write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"{args.slot}: {len(blob)} bytes, sha256 {manifest['slot_sha256']} "
          f"(romfs {len(image)} bytes, sha256 {manifest['romfs_sha256']}), {len(manifest['files'])} paths")
    return 0


if __name__ == "__main__":
    sys.exit(main())
