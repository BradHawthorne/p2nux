# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/usb_desc.c, compiled on the host against the host's Linux uapi headers. Every reply it gives is read back
by rules written here:
  - USB 2.0's chapter 9 for the standard descriptors, and CDC for the ACM function;
  - Linux 7.3.9's composite.c (its Microsoft OS 1.0 handling unchanged since 7.3.4) for the Microsoft OS 1.0 replies, at the offsets its request handler, fill_ext_compat()
    and fill_ext_prop() write, the only version Linux serves.
With a Linux source tree at hand ($P2NUX_LINUX_TREE, else linux-7.3.9-work in the build workspace), the ACM function
is held to f_acm.c's own declarations, and the parsing here to the composite.c lines it follows. This catches our
slips. Hosts enumerating the device settle it, at the stub's step 2."""
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
STUB = TOOLS.parent / "boot/stub"
sys.path.insert(0, str(TOOLS))
from bench import paths  # noqa: E402

VENDOR_CODE = 0x20

HARNESS = r"""
#include <stdio.h>
#include "usb_desc.h"

static void show(const char *name, struct usb_desc_reply r)
{
	printf("%s", name);
	if (!r.data)
		printf(" stall");
	for (unsigned int i = 0; r.data && i < r.len; i++)
		printf(" %02x", ((const unsigned char *)r.data)[i]);
	printf("\n");
}

int main(int argc, char **argv)
{
	char name[16];
	const int code = USB_DESC_MS_VENDOR_CODE;

	(void)argv;
	usb_desc_init(argc > 1 ? USB_DESC_NO_CHIP_ID : CHIP_ID);
	show("device", usb_desc_get(0x0100, 0));
	show("config", usb_desc_get(0x0200, 0));
	show("config1", usb_desc_get(0x0201, 0));
	show("qualifier", usb_desc_get(0x0600, 0));
	show("other_speed", usb_desc_get(0x0700, 0));
	show("bos", usb_desc_get(0x0f00, 0));
	for (int i = 0; i < 10; i++) {
		snprintf(name, sizeof(name), "string%d", i);
		show(name, usb_desc_get(0x0300 | i, i ? 0x0409 : 0));
	}
	show("os_string", usb_desc_get(0x03ee, 0));
	show("os_string_en", usb_desc_get(0x03ee, 0x0409));
	show("compat", usb_desc_vendor(0xc0, code, 0, 4));
	show("compat_page1", usb_desc_vendor(0xc0, code, 0x0100, 4));
	show("compat_other_code", usb_desc_vendor(0xc0, code + 1, 0, 4));
	show("compat_out", usb_desc_vendor(0x40, code, 0, 4));
	show("compat_class", usb_desc_vendor(0xa0, code, 0, 4));
	for (int i = 0; i < 4; i++) {
		snprintf(name, sizeof(name), "props%d", i);
		show(name, usb_desc_vendor(0xc1, code, i, 5));
	}
	show("props2_page1", usb_desc_vendor(0xc1, code, 0x0102, 5));
	show("props_to_device", usb_desc_vendor(0xc0, code, 2, 5));
	show("ms_os_20", usb_desc_vendor(0xc0, code, 0, 7));
	return 0;
}
"""


CHIP_ID = 0x0123456789ABCDEF     # made up: no board's ID is in this repo


def replies(*args):
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host C compiler")
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "h.c", Path(d) / "h"
        src.write_text(HARNESS)
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined,address",
                        "-fno-sanitize-recover", f"-DCHIP_ID={CHIP_ID:#x}ull", "-I", str(STUB), str(STUB / "usb_desc.c"), str(src), "-o", str(exe)],
                       check=True)
        out = subprocess.run([str(exe), *args], check=True, capture_output=True, text=True).stdout
    found = {}
    for line in out.splitlines():
        name, *rest = line.split()
        found[name] = None if rest == ["stall"] else bytes(int(x, 16) for x in rest)
    return found


def utf16(data):
    return data.decode("utf-16-le")


def walk(config):
    """The configuration's descriptors in order, as (bDescriptorType, bytes); they must tile it exactly."""
    out, i = [], 0
    while i < len(config):
        length = config[i]
        if length < 2 or i + length > len(config):
            raise AssertionError(f"a descriptor of length {length} at offset {i} does not fit")
        out.append((config[i + 1], config[i:i + length]))
        i += length
    return out


def linux_tree():
    tree = os.environ.get("P2NUX_LINUX_TREE")
    tree = Path(tree) if tree else paths.build_path("linux-7.3.9-work")
    if not (tree / "drivers/usb/gadget/composite.c").is_file():
        raise unittest.SkipTest(f"no Linux source tree at {tree}")
    return tree


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.r = replies()
        cls.refused = replies("refused")


class Device(Base):
    def test_the_device_descriptor(self):
        d = self.r["device"]
        self.assertEqual(len(d), 18)
        (length, kind, bcd_usb, cls, sub, proto, ep0, vid, pid, bcd_device, i_man, i_prod, i_serial,
         configs) = struct.unpack("<BBHBBBBHHHBBBB", d)
        self.assertEqual((length, kind), (18, 1))
        self.assertEqual(bcd_usb, 0x0200)                      # composite.c's, for a gadget with no BOS
        self.assertEqual((cls, sub, proto), (0xEF, 0x02, 0x01))  # functions grouped by an IAD
        self.assertEqual(ep0, 64)
        self.assertEqual((vid, pid), (0x2E8A, 0x0009))
        self.assertNotEqual(bcd_device, 0x0100)                # not the pico-sdk's revision
        self.assertEqual(configs, 1)
        self.assertEqual(i_serial, 3)                          # the boot ROM's index, and Linux's
        for index in (i_man, i_prod):
            self.assertIsNotNone(self.r[f"string{index}"])

    def test_a_full_speed_device_has_no_other_speed(self):
        for name in ("qualifier", "other_speed", "config1"):
            self.assertIsNone(self.r[name], name)

    def test_no_bos(self):
        self.assertIsNone(self.r["bos"])                       # a host asks for one from bcdUSB 2.01 on


class Configuration(Base):
    def setUp(self):
        self.config = self.r["config"]
        self.items = walk(self.config)

    def test_the_header(self):
        kind, head = self.items[0]
        self.assertEqual((kind, len(head)), (2, 9))
        total, interfaces, value, _, attributes, power = struct.unpack("<HBBBBB", head[2:])
        self.assertEqual(total, len(self.config))
        self.assertEqual(interfaces, len({d[2] for k, d in self.items if k == 4}))
        self.assertEqual(value, 1)
        self.assertTrue(attributes & 0x80)
        self.assertLessEqual(power, 250)

    def interfaces(self):
        """Each interface with the descriptors that follow it, up to the next interface or association."""
        groups = []
        for kind, d in self.items[1:]:
            if kind in (4, 11):
                groups.append((kind, d, []))
            else:
                groups[-1][2].append((kind, d))
        return groups

    def test_the_functions(self):
        groups = self.interfaces()
        self.assertEqual([k for k, _, _ in groups], [11, 4, 4, 4])
        iad = groups[0][1]
        self.assertEqual(tuple(iad[2:7]), (0, 2, 0x02, 0x02, 0x01))   # interfaces 0-1: CDC ACM, AT commands
        shapes = [(d[2], d[4], d[5], d[6], d[7]) for k, d, _ in groups[1:]]
        self.assertEqual(shapes, [(0, 1, 0x02, 0x02, 0x01), (1, 2, 0x0A, 0x00, 0x00), (2, 0, 0xFF, 0x00, 0x01)])

    def test_the_acm_function(self):
        _, _, control = self.interfaces()[1]
        cdc = [d for k, d in control if k == 0x24]
        self.assertEqual([d[2] for d in cdc], [0x00, 0x01, 0x02, 0x06])  # header, call management, ACM, union
        self.assertEqual(struct.unpack("<H", cdc[0][3:5])[0], 0x0110)
        self.assertEqual(tuple(cdc[1][3:5]), (0x00, 1))
        self.assertEqual(cdc[2][3], 0x02)                          # line coding and serial state
        self.assertEqual(tuple(cdc[3][3:5]), (0, 1))

    def test_the_endpoints(self):
        found = {}
        for _, interface, rest in self.interfaces()[1:]:
            eps = [d for k, d in rest if k == 5]
            self.assertEqual(len(eps), interface[4])
            for d in eps:
                self.assertEqual(len(d), 7)
                found[d[2]] = (interface[2], d[3], struct.unpack("<H", d[4:6])[0], d[6])
        self.assertEqual(found, {0x83: (0, 3, 10, 32), 0x81: (1, 2, 64, 0), 0x02: (1, 2, 64, 0)})


class Strings(Base):
    def string(self, name):
        d = self.r[name]
        self.assertEqual((d[0], d[1]), (len(d), 3))
        return utf16(d[2:])

    def test_the_strings(self):
        self.assertEqual(self.r["string0"], bytes([4, 3, 0x09, 0x04]))
        self.assertEqual([self.string(f"string{i}") for i in range(1, 8)],
                         ["p2nux", "Fruit Jam boot", "0123456789ABCDEF", "CDC Abstract Control Model (ACM)",
                          "CDC ACM Data", "CDC Serial", "Reset"])
        self.assertIsNone(self.r["string8"])

    def test_no_serial_when_the_otp_refuses_the_read(self):
        self.assertEqual(self.refused["device"][16], 0)         # iSerialNumber
        self.assertIsNone(self.refused["string3"])
        self.assertEqual(self.string("string4"), "CDC Abstract Control Model (ACM)")
        for name in self.r:
            if name not in ("device", "string3"):
                self.assertEqual(self.refused[name], self.r[name], name)

    def test_the_os_string(self):
        d = self.r["os_string"]
        self.assertEqual(len(d), 18)
        self.assertEqual((d[0], d[1]), (0x12, 3))
        self.assertEqual(utf16(d[2:16]), "MSFT100")
        self.assertEqual((d[16], d[17]), (VENDOR_CODE, 0))
        self.assertIsNone(self.r["os_string_en"])                  # composite.c answers it for language 0 only


class MicrosoftOs10(Base):
    def test_the_extended_compat_id(self):
        d = self.r["compat"]
        length, version, index, count = struct.unpack("<IHHB", d[:9])
        self.assertEqual((length, version, index, count), (len(d), 0x0100, 4, 1))
        self.assertEqual(d[9:16], bytes(7))
        self.assertEqual(len(d), 16 + 24 * count)
        section = d[16:40]
        self.assertEqual((section[0], section[1]), (2, 0x01))
        self.assertEqual(section[2:10], b"WINUSB\0\0")
        self.assertEqual(section[10:24], bytes(14))

    def test_the_reset_interface_property(self):
        d = self.r["props2"]
        length, version, index, count = struct.unpack("<IHHH", d[:10])
        self.assertEqual((length, version, index, count), (len(d), 0x0100, 5, 1))
        size, kind, name_len = struct.unpack("<IIH", d[10:20])
        name = d[20:20 + name_len]
        (data_len,) = struct.unpack("<I", d[20 + name_len:24 + name_len])
        data = d[24 + name_len:24 + name_len + data_len]
        self.assertEqual(size, 14 + name_len + data_len)           # fill_ext_prop()'s n
        self.assertEqual(size, len(d) - 10)
        self.assertEqual(kind, 1)                                  # REG_SZ
        self.assertEqual(utf16(name), "DeviceInterfaceGUID\0")
        self.assertRegex(utf16(data), r"^\{[0-9A-F]{8}(-[0-9A-F]{4}){3}-[0-9A-F]{12}\}\0$")

    def test_the_other_interfaces_have_no_properties(self):
        for name in ("props0", "props1"):
            self.assertEqual(self.r[name], struct.pack("<IHHH", 10, 0x0100, 5, 0), name)

    def test_what_is_not_ours_stalls(self):
        for name in ("compat_page1", "compat_other_code", "compat_out", "compat_class", "props3", "props2_page1",
                     "props_to_device", "ms_os_20"):
            self.assertIsNone(self.r[name], name)


class AgainstLinux(Base):
    """f_acm.c's declarations, the composite.c lines the device descriptor and the Microsoft OS 1.0 parsing here
    follow, and the host's rule for asking for a BOS."""

    def source(self, rel):
        return re.sub(r"\s+", " ", (linux_tree() / rel).read_text())

    def test_the_acm_function_is_f_acm(self):
        f = self.source("drivers/usb/gadget/function/f_acm.c")
        maxpacket = int(re.search(r"#define GS_NOTIFY_MAXPACKET (\d+)", f).group(1))
        interval = int(re.search(r"#define GS_NOTIFY_INTERVAL_MS (\d+)", f).group(1))
        bcd = int(re.search(r"\.bcdCDC = cpu_to_le16\((0x[0-9a-fA-F]+)\)", f).group(1), 16)
        self.assertIn(".bmCapabilities = USB_CDC_CAP_LINE", f)
        self.assertIn("opts->protocol = USB_CDC_ACM_PROTO_AT_V25TER;", f)
        ours = {d[2]: d for k, d in walk(self.r["config"]) if k == 5}
        self.assertEqual(struct.unpack("<H", ours[0x83][4:6])[0], maxpacket)
        self.assertEqual(ours[0x83][6], interval)
        cdc = [d for k, d in walk(self.r["config"]) if k == 0x24]
        self.assertEqual(struct.unpack("<H", cdc[0][3:5])[0], bcd)
        for s in ("CDC Abstract Control Model (ACM)", "CDC ACM Data", "CDC Serial"):
            self.assertIn(f'.s = "{s}"', f)

    def test_the_os_descriptor_layout_is_composite_c(self):
        c = self.source("drivers/usb/gadget/composite.c")
        for line in ("if (cdev->use_os_string && language == 0 && id == OS_STRING_IDX) {",
                     "buf[5] = 0x01;",
                     "if (w_index != 0x4 || (w_value >> 8))",
                     "count *= 24; /* 24 B/ext compat desc */ count += 16; /* header */",
                     "*buf++ = i; *buf++ = 0x01; memcpy(buf, d->ext_compat_id, 16); buf += 22;",
                     "if (w_index != 0x5 || (w_value >> 8))",
                     "interface = w_value & 0xFF;",
                     "put_unaligned_le16(count, buf + 8);",
                     "res = 10; /* header length */",
                     "n = ext_prop->data_len + ext_prop->name_len + 14;"):
            self.assertIn(line, c)
        u = self.source("drivers/usb/gadget/u_os_desc.h")
        self.assertIn("#define USB_EXT_PROP_UNICODE 1", u)

    def test_no_bos_is_linux_s_rule(self):
        c = self.source("drivers/usb/gadget/composite.c")
        self.assertIn("if (gadget->lpm_capable || cdev->use_webusb) cdev->desc.bcdUSB = cpu_to_le16(0x0201); "
                      "else cdev->desc.bcdUSB = cpu_to_le16(0x0200);", c)
        self.assertIn("if (le16_to_cpu(udev->descriptor.bcdUSB) >= 0x0201) {", self.source("drivers/usb/core/hub.c"))


if __name__ == "__main__":
    unittest.main()
