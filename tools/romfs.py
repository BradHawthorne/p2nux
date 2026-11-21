#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""A userland's romfs image: the root filesystem the kernel reads in place from the userland's flash slot.

tools/userland.py lays the tree out and calls build(); from-cpio converts a newc cpio, for a userland described as
one. The format is Linux's Documentation/filesystems/romfs.rst, read against its fs/romfs/super.c (Linux 7.3.1):
- big-endian words; the superblock is "-rom1fs-", the image's size, a checksum and the volume's name padded to 16;
- the root directory's header follows the superblock (romfs_fill_super: 16 + the name padded to 16);
- a file header is next (its low 4 bits the type and ROMFH_EXEC), spec, size and checksum, then the name padded to
  16, then the data: the kernel finds the data at the header plus its padded name (i_dataoffset);
- a directory's spec is its first entry's header; the image carries "." and ".." as hard links, since romfs's
  readdir emits only what is stored, except that the root's own header is its "." (genromfs's layout);
- the superblock's size is the bytes the filesystem uses, and the file is padded to whole KiB, as genromfs writes;
- a device's spec is major << 16 | minor;
- the checksums: the first 512 bytes (or the image, if smaller) sum to zero as big-endian words, the only one the
  kernel checks, and each file header with its name sums to zero, as genromfs writes them.

romfs keeps less than a cpio: every owner is root, a file is 0644 or 0755 (ROMFH_EXEC), a directory 0644 or 0755, a
device 0600, a symlink 0777, and there are no times. tree_from_cpio() reports every entry whose cpio metadata it
cannot keep, and from-cpio refuses them unless told which are expected (--lossy PATH).

`--align N` places each regular file's data on an N-byte boundary (a power of two, at least 16), moving its header
back so the kernel's data offset lands there, as genromfs's -a does.

Commands:
  from-cpio IN.cpio OUT.romfs [--volume NAME] [--align N] [--lossy PATH ...]
  list IMAGE                  every path with its kind, mode and size, after checking the checksums
"""
import argparse
import stat
import struct
import sys
from pathlib import Path

ROMFH_HRD, ROMFH_DIR, ROMFH_REG, ROMFH_SYM, ROMFH_BLK, ROMFH_CHR = 0, 1, 2, 3, 4, 5
ROMFH_EXEC = 8
KINDS = {ROMFH_HRD: "hardlink", ROMFH_DIR: "dir", ROMFH_REG: "file", ROMFH_SYM: "symlink", ROMFH_BLK: "blk",
         ROMFH_CHR: "chr"}
# the modes romfs_iget() gives each kind, without and with ROMFH_EXEC
MODES = {ROMFH_DIR: (0o644, 0o755), ROMFH_REG: (0o644, 0o755), ROMFH_SYM: (0o777, 0o777), ROMFH_BLK: (0o600, 0o600),
         ROMFH_CHR: (0o600, 0o600)}


def pad16(n):
    return (n + 15) & ~15


def checksum(data):
    """what makes the big-endian words of data sum to zero, modulo 2**32"""
    return -sum(struct.unpack(f">{len(data) // 4}I", data)) & 0xffffffff


def name_field(name):
    raw = name.encode() + b"\0"
    if len(raw) > 128:
        raise ValueError(f"{name!r}: romfs names are at most 127 bytes (ROMFS_MAXFN)")
    return raw + b"\0" * (pad16(len(raw)) - len(raw))


def parse_newc(data):
    """a newc cpio's entries, in order: (path, mode, uid, gid, nlink, rdevmajor, rdevminor, body)"""
    at, out = 0, []
    while True:
        head = data[at:at + 110]
        if head[:6] != b"070701":
            raise ValueError(f"no newc header at {at}")
        f = [int(head[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
        _, mode, uid, gid, nlink, _, size, _, _, rmaj, rmin, nsize, _ = f
        name = data[at + 110:at + 110 + nsize - 1].decode()
        at += 110 + nsize
        at += -at % 4
        body = data[at:at + size]
        at += size
        at += -at % 4
        if name == "TRAILER!!!":
            return out
        if name.startswith("./"):
            name = name[2:]
        elif name.startswith("/"):
            name = name[1:]
        out.append((name or ".", mode, uid, gid, nlink, rmaj, rmin, body))


class Node:
    def __init__(self, kind, exec_bit=False, data=b"", dev=0):
        self.kind, self.exec_bit, self.data, self.dev = kind, exec_bit, data, dev
        self.children = {}
        self.offset = None


def tree_from_cpio(entries):
    """the cpio's entries as a tree of Nodes, and what romfs cannot keep of each: [(path, why)]"""
    root, lossy = Node(ROMFH_DIR, True), []

    def parent_of(path):
        node = root
        for part in path.split("/")[:-1]:
            node = node.children.setdefault(part, Node(ROMFH_DIR, True))
        return node

    for path, mode, uid, gid, nlink, rmaj, rmin, body in entries:
        if path == ".":
            continue
        kind = {stat.S_IFDIR: ROMFH_DIR, stat.S_IFREG: ROMFH_REG, stat.S_IFLNK: ROMFH_SYM,
                stat.S_IFCHR: ROMFH_CHR, stat.S_IFBLK: ROMFH_BLK}.get(stat.S_IFMT(mode))
        if kind is None:
            raise ValueError(f"/{path}: a {oct(stat.S_IFMT(mode))} entry, which this userland never holds")
        if nlink > 1 and kind != ROMFH_DIR:
            raise ValueError(f"/{path}: a hard link; the cpio format this builder reads carries none")
        exec_bit = bool(mode & 0o111) if kind in (ROMFH_DIR, ROMFH_REG) else False
        perm = stat.S_IMODE(mode)
        kept = MODES[kind][exec_bit]
        if perm != kept:
            lossy.append((path, f"mode {oct(perm)} is {oct(kept)} on romfs"))
        if uid or gid:
            lossy.append((path, f"owner {uid}:{gid} is root on romfs"))
        name = path.split("/")[-1]
        parent = parent_of(path)
        if kind == ROMFH_DIR:
            node = parent.children.setdefault(name, Node(ROMFH_DIR))
            node.exec_bit = exec_bit
        else:
            dev = (rmaj << 16 | rmin) if kind in (ROMFH_CHR, ROMFH_BLK) else 0
            parent.children[name] = Node(kind, exec_bit, body if kind in (ROMFH_REG, ROMFH_SYM) else b"", dev)
    return root, lossy


def build(root, volume="p2nux", align=16):
    """the image: superblock, then the root directory and every entry beneath it, depth first, names sorted"""
    if align < 16 or align & (align - 1):
        raise ValueError("--align is a power of two, at least 16")
    image = bytearray(b"-rom1fs-" + b"\0" * 8 + name_field(volume))
    patches = []            # (header offset, the node whose "next" it must point at, or None for the last)

    def header(kind_bits, spec, size, name, data=b"", data_align=16):
        meta = 16 + len(name_field(name))
        at = len(image)
        at += -(at + meta) % data_align         # the data, at header + meta, on its boundary
        image.extend(b"\0" * (at - len(image)))
        image.extend(struct.pack(">IIII", kind_bits, spec, size, 0) + name_field(name))
        image.extend(data)
        image.extend(b"\0" * (pad16(len(image)) - len(image)))
        return at

    def place(node, name, parent_offset):
        if node.kind == ROMFH_DIR:
            node.offset = header(ROMFH_DIR | (ROMFH_EXEC if node.exec_bit else 0), 0, 0, name)
            if parent_offset is None:
                # genromfs's root: its own header is its "." entry, and its ".." links to itself
                offsets = [node.offset, header(ROMFH_HRD, node.offset, 0, "..")]
            else:
                offsets = [header(ROMFH_HRD, node.offset, 0, "."), header(ROMFH_HRD, parent_offset, 0, "..")]
            for child_name, child in sorted(node.children.items()):
                offsets.append(place(child, child_name, node.offset))
            struct.pack_into(">I", image, node.offset + 4, offsets[0])          # spec: the first entry
            patches.extend(zip(offsets, offsets[1:] + [0]))
            return node.offset
        kind_bits = node.kind | (ROMFH_EXEC if node.exec_bit else 0)
        data_align = align if node.kind == ROMFH_REG else 16
        node.offset = header(kind_bits, node.dev, len(node.data), name, node.data, data_align)
        return node.offset

    root.offset = place(root, ".", None)
    for this, following in patches:                      # each entry's next, keeping its type bits
        word = struct.unpack_from(">I", image, this)[0]
        struct.pack_into(">I", image, this, following | (word & 15))
    struct.pack_into(">I", image, 8, len(image))         # the size: the bytes the filesystem uses
    image.extend(b"\0" * (-len(image) % 1024))           # the file: a whole number of KiB, as genromfs writes it
    for at in headers(image):                            # each file header with its name sums to zero
        meta = 16 + len(name_field(read_name(image, at)))
        struct.pack_into(">I", image, at + 12, 0)
        struct.pack_into(">I", image, at + 12, checksum(bytes(image[at:at + meta])))
    struct.pack_into(">I", image, 12, 0)
    struct.pack_into(">I", image, 12, checksum(bytes(image[:min(len(image), 512)])))
    return bytes(image)


def read_name(image, at):
    end = image.index(b"\0", at + 16)
    return bytes(image[at + 16:end]).decode()


def headers(image):
    """every file header's offset, walking the tree from the root as romfs_readdir() does"""
    root = 16 + len(name_field(read_name_sb(image)))
    seen, todo = [], [root]
    while todo:
        at = todo.pop()
        if at in seen:
            continue
        seen.append(at)
        word, spec = struct.unpack_from(">II", image, at)
        if word & 7 == ROMFH_DIR:
            todo.append(spec)
        if word & ~15:
            todo.append(word & ~15)
    return sorted(seen)


def read_name_sb(image):
    end = image.index(b"\0", 16)
    return bytes(image[16:end]).decode()


def read(image):
    """{path: {kind, mode, size, data | target | dev, data_at}}, after checking every checksum; "." must link to its
    directory and ".." to its parent (the root's to itself)"""
    if image[:8] != b"-rom1fs-":
        raise ValueError("not a romfs image")
    size = struct.unpack_from(">I", image, 8)[0]
    if size > len(image) or size % 16 or checksum(bytes(image[:min(size, 512)])):
        raise ValueError("the superblock's size or checksum is wrong")
    out = {}

    def walk(dir_at, parent_at, prefix):
        at = struct.unpack_from(">I", image, dir_at + 4)[0]
        while at:
            word, spec, length, _ = struct.unpack_from(">IIII", image, at)
            name = read_name(image, at)
            meta = 16 + len(name_field(name))
            if checksum(bytes(image[at:at + meta])):
                raise ValueError(f"{prefix}{name}: its header's checksum is wrong")
            kind, exec_bit = word & 7, bool(word & ROMFH_EXEC)
            path, data_at = prefix + name, at + meta
            if name in (".", ".."):
                # a hard link to the directory or its parent, or (the root's ".") the directory's own header
                target = spec if kind == ROMFH_HRD else at if kind == ROMFH_DIR else None
                if target != (dir_at if name == "." else parent_at):
                    raise ValueError(f"{path}: does not link to {'its directory' if name == '.' else 'its parent'}")
            elif kind == ROMFH_HRD:
                raise ValueError(f"{path}: a hard link other than a directory's . and ..")
            elif kind == ROMFH_DIR:
                out[path] = {"kind": "dir", "mode": MODES[kind][exec_bit], "size": 0}
                walk(at, dir_at, path + "/")
            elif kind in (ROMFH_REG, ROMFH_SYM):
                body = bytes(image[data_at:data_at + length])
                out[path] = {"kind": KINDS[kind], "mode": MODES[kind][exec_bit], "size": length, "data_at": data_at}
                out[path]["data" if kind == ROMFH_REG else "target"] = body if kind == ROMFH_REG else body.decode()
            else:
                out[path] = {"kind": KINDS[kind], "mode": MODES[kind][exec_bit], "size": 0,
                             "dev": (spec >> 16, spec & 0xffff)}
            at = word & ~15

    root = 16 + len(name_field(read_name_sb(image)))
    walk(root, root, "/")
    return out


def cmd_from_cpio(args):
    entries = parse_newc(Path(args.cpio).read_bytes())
    root, lossy = tree_from_cpio(entries)
    unexpected = [(p, why) for p, why in lossy if "/" + p not in args.lossy]
    for p, why in lossy:
        print(f"{'expected' if '/' + p in args.lossy else 'REFUSED'}: /{p}: {why}", file=sys.stderr)
    if unexpected:
        raise SystemExit(f"{len(unexpected)} entries romfs cannot keep; name each with --lossy after deciding")
    image = build(root, args.volume, args.align)
    Path(args.out).write_bytes(image)
    print(f"{args.out}: {len(image)} bytes, {sum(1 for e in entries)} entries")


def cmd_list(args):
    for path, row in sorted(read(Path(args.image).read_bytes()).items()):
        print(f"{row['kind']:8} {oct(row['mode']):6} {row['size']:8} {path}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("from-cpio")
    p.add_argument("cpio")
    p.add_argument("out")
    p.add_argument("--volume", default="p2nux")
    p.add_argument("--align", type=int, default=16)
    p.add_argument("--lossy", action="append", default=[], metavar="PATH")
    p.set_defaults(fn=cmd_from_cpio)
    p = sub.add_parser("list")
    p.add_argument("image")
    p.set_defaults(fn=cmd_list)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
