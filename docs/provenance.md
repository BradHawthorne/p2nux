# Provenance

Everything this repository authors is GPL-2.0-only ([AGENTS.md](../AGENTS.md), rule 3), and the aim is that
everything it ships is too. Where our code meets another project's, under any licence, the meeting is resolved by
distilling: the facts and the arithmetic are taken from primary sources (datasheets, specifications, measurements on
the board) and the code is written here. Another project's text is not kept, a permissive licence's included. What
a file depends on, a register's bit or an interface another program checks, is a fact, cited to its primary source.

## How a file is checked

Each file entering the repository is compared with the projects it could have come from, at pinned commits:

1. **Exact.** With comments removed, every run of 25 tokens, and every line of 30 characters or more, that a donor
   also has.
2. **Identifier-blind.** Identifiers made one symbol and strings another, numbers kept: every run of 60 tokens in
   common, so that a renamed copy still matches. The donors' `.pio` and `.ino` files are read too, since they hold C.
3. **Disposition.** A match is distilled, or recorded with why it stays: a form with no other way to write it (an
   include list, one call, a Kconfig `select`), a fact (a register's bit), or an interface another program checks.

An idea is credited where it came from, even when the line it produces has only one form.

The donors, compared on 2026-11-02:

| Project | Commit | Licence |
| --- | --- | --- |
| Linux 7.3.1 | the archive pinned then (the pin is now 7.3.9: [kernel.md](kernel.md)) | GPL-2.0 |
| raspberrypi/pico-sdk | `bddd20f928ce` (2.1.1), `079c6f390236` (master) | BSD-3-Clause |
| hathach/tinyusb | `86ad6e56c170` (pico-sdk 2.1.1's) | MIT |
| raspberrypi/picotool | `de8ae5ac334e` (2.1.1) | BSD-3-Clause |
| raspberrypi/pico-examples | `0d62f75bafc2` | BSD-3-Clause |
| raspberrypi/pico-extras | `52fd7a786ce4` | BSD-3-Clause |
| raspberrypi/pico-bootrom-rp2350 | `c6cdb1711f32` | BSD-3-Clause |
| raspberrypi/FreeRTOS-Kernel | `4f7299d6ea74` | MIT |
| micropython/micropython | `e48f50b56f0b` | MIT |
| adafruit/circuitpython | `916bb0392d42` | MIT |
| adafruit/Adafruit_Learning_System_Guides | `4497fd18dbb0` | MIT |
| earlephilhower/arduino-pico | `ca7b727df0e1` | LGPL-2.1 |
| jserv/cortexm-linux | `ca26c0a4d6b8` | MIT; its Linux patches are Jim Huang's |
| Mr-Bossman/pi-pico2-linux | `ba819a874856` | none for the repository; its Linux patches GPL-2.0 |
| mcoquelin-stm32/afboot-stm32 | `3566acd582e5` | none stated |
| B-Con/crypto-algorithms | `cfbde48414ba` | public domain |

The register facts are cited to the RP2350 datasheet (build `80d627281ed5`, 2026-10-01).

## The tree, 2026-11-02

This comparison covers layers 01-02 and 04-05 (numbered 01-04 then), their owned files, the toolchain recipe and
the tools as they were on that date. Two layers came later. 03-arm-xip-etext moves one line of Linux's own linker
script, with a comment, into the form Linux's `vmlinux.lds.S` already has ([layers.md](layers.md), Layer 03, item 4).
06-v7m-faults and its owned file `arch/arm/kernel/fault-v7m.c` have no comparison recorded yet ([layers.md](layers.md),
Layer 06, item 5).

| Where | Found | Done |
| --- | --- | --- |
| `drivers/usb/gadget/udc/udc-rp2350.c` | The buffer- and endpoint-control defines had the names, values and order of the pico-sdk's `usb_dpram.h`, and comments naming the SDK as their source. | Distilled from the datasheet's device-mode tables (12.7.3.7.2-4, Tables 1303-1305): names of ours, each bit cited. |
| | "1200-baud touch", "TinyUSB's controller state" | Interfaces: what a host does, and the state the boot stub leaves. Kept. |
| `drivers/usb/gadget/udc/rp2350_udc_dbuf.h` | "(TinyUSB's shape)" | An idea credited; no text in common. Kept. |
| `arch/arm/boot/dts/fruitjam-minimal.dts` (now `raspberrypi/rp2350.dtsi`, the board's `.dts` and `boot/stub/fruitjam-stub.dts`) | Interrupt numbers cited to the pico-sdk's `intctrl.h`. | Cited to the datasheet (3.2, Table 95). |
| | The NVIC and SysTick nodes repeat Linux's `armv7-m.dtsi`. | `rp2350.dtsi` includes it (2026-11-25). |
| `arch/arm/mach-fruitjam/rp2350.c` | The restart and watchdog paths keep the pico-sdk's conventions (scratch register 4, the watchdog's non-reboot value) and call the boot ROM's reboot. | Interfaces with the SDK-built boot stub and the ROM, written here. Kept. |
| `arch/arm/mach-fruitjam/fruitjam.c` | No match. Its header described life signs that layer 1 does not have. | The comment corrected. |
| `04-rp2350-soc.patch` | `select HAVE_ARCH_PFN_VALID if MMU \|\| !ARM_SINGLE_ARMV7M` is also jserv/cortexm-linux's patch 0011, Jim Huang's. | One form. Kept, his analysis credited: Arm's `pfn_valid()` walks memblock on every call, about 12% of the code blocks run at boot as he measured it under QEMU. |
| | `select HAVE_KERNEL_UNCOMPRESSED` is also cortexm-linux's patch 0023. | Removed: an xipImage is never compressed, so the choice it offers is unused. The identity's config takes upstream's default, `KERNEL_GZIP`, which an xipImage build does not read. |
| `05-rp2350-udc.patch` | No match. Its Kconfig entry had 22 blank lines, two marker comments and a dependency its menu already has, and came after the dummy controller, which the file asks to keep last. | Rewritten without them, before the dummy controller, with a full help paragraph (checkpatch's one warning). |
| `01-*` and `02-*`, `drivers/clocksource/timer-rp2350.c`, the machine's `Kconfig`, `Makefile` and `rp2350.h` | No match beyond Linux's own forms. | |
| `toolchain/build.sh` | Its stages and options follow cortexm-linux's `build.sh` at `ca26c0a` (credited in [toolchain.md](toolchain.md) and [NOTICES](../NOTICES)). | No text in common. What it uses of cortexm-linux is fetched and checked by hash. |
| `tools/` | No match, with Linux's `scripts/` and `tools/` among the donors. | |

None of this changed the code: the `rp2350-layer1` xipImage, rebuilt from a fresh tree on the 7.3.1 pin, was still
`4cb0a3a9`, with no warnings.

## Layer 08, 2026-11-21

08-fruitjam-sd's engine began in the owner's own earlier work: an SD card driver of another of his projects,
released by him under the MIT licence. From it were distilled the SD command
framing, the CRC7 and CRC16 polynomials and their bit order, the initialization sequence, the decode of a block's
packed nibbles, the receiver's PIO program (a wait for each block's start bit) and the transmitter's PIO algorithm.
They were written again here: none of that driver's dispatch, block cache or diagnostics came with them, and no
file of it is needed to build or test 08. Its MIT notice is not carried, since the copyright holder is the same and
the extract is licensed GPL-2.0-only here. Reviewed and approved by the copyright holder (Brad Hawthorne): as the sole author of both works, he licenses the distilled implementation here under GPL-2.0-only without carrying the separate MIT notice.

The facts are the SD Association's Physical Layer Simplified Specification (commands, responses, CRCs, the CSD,
CMD6) and the RP2350 datasheet (PIO, DMA, RESETS, the pads and IO banks, SIO); erratum RP2350-E5 is cited where the
DMA abort follows it.

The owned files and the test fixtures (`tools/tests/fruitjam_sd/`) were compared with the pico-sdk at `bddd20f928ce`
(2.1.1, its `src` and `tools`) and the TinyUSB it carries, and with Linux 7.3.5's `drivers/mmc`, `drivers/block`,
`lib/crc` and `drivers/staging`. Done:

| Where | Found | Done |
| --- | --- | --- |
| `fruitjam_sd_card.c`, `fruitjam_sd_hw.h` | Runs of Linux's include lists (`linux/mutex.h`, `linux/slab.h`, `linux/workqueue.h`; `linux/delay.h`, `linux/ktime.h`). | One form. Kept. |
| `fruitjam_sd_hw.h` | Identifier-blind runs against `drivers/mmc` (register define blocks, `#define NAME 0x..u` in a row). | Same project and licence; no text in common. Kept. |
| every other file, and the PIO programs | No match. | |

The development driver's comments named the pico-sdk's PIO helpers (`pio_add_program`, `pio_sm_clear_fifos`,
`pio_sm_restart`, `pio_sm_exec`) as the behaviour they matched; the code had no text of them. Those comments are
the datasheet's now (its PIO registers: INSTR_MEM, CTRL's SM_RESTART, FDEBUG, SHIFTCTRL's FJOIN_RX, SMx_INSTR).

## Layer 09, 2026-11-21

09-fruitjam-c6 is cut down from the owner's own development driver for the C6 (the reference tree's, GPL-2.0-only),
with its lab controls, polling modes and turn log left out; the contract (`fruitjam_c6_proto.h`) is the owner's
c6-nic contract. The facts are the RP2350 datasheet (PIO, DMA, RESETS, the pads and IO banks, SIO) and Espressif's
documentation of the ESP32-C6's SPI-HD slave commands (RDBUF, WRDMA, RDDMA, WR_END, INT0).

The owned files were compared with Espressif's Linux hosts for the ESP32 family: espressif/esp-hosted-linux at
`477d5e5a3931`, ESP-Hosted-NG (espressif/esp-hosted, tag `release/ng-1.0.6`, `8626b42fd3f9`) and
espressif/esp-hosted-mcu at `918feb3db96a` (each GPL-2.0-only in its Linux driver, Apache-2.0 in its firmware), with
ESP-IDF v5.5.1's `components/esp_driver_spi` and
`examples/peripherals/spi_slave_hd` (Apache-2.0), and Linux 7.3.5's `drivers/net`, `net/core` and `net/ethernet`.
Done:

| Where | Found | Done |
| --- | --- | --- |
| `fruitjam_c6_nic.c`, `fruitjam_c6_link.c` | Runs of Linux's include lists and the `pr_fmt` line; one-statement lines (`.ndo_validate_addr = eth_validate_addr,`, `while (!kthread_should_stop()) {`, `if (file->f_flags & O_NONBLOCK)`). | One form. Kept. |
| every other file | No match. | |

## One licence in what ships

One exception, by file type, for the device tree: a binding (`Documentation/devicetree/bindings/**.yaml`) carries
`(GPL-2.0-only OR BSD-2-Clause)`, as Linux's `Documentation/devicetree/bindings/submitting-patches.rst` (item 3)
asks of every binding, and a `.dts` or `.dtsi` carries `(GPL-2.0-only OR MIT)`, so that other projects that read
device trees (U-Boot, Zephyr) can take it. `tools/ip-check.py` accepts exactly these two expressions, each only for
its file type, and GPL-2.0-only everywhere else; the BSD-2-Clause and MIT texts are in [NOTICES](../NOTICES). The
DTS here is still GPL-2.0-only: it is relicensed with the SoC series.

The kernel's xipImage is Linux and the layers, GPL-2.0; Arm's kernel links no compiler runtime (it has its own,
`arch/arm/lib`). The user programs link no other C library: every one starts on this repository's startup
(`userspace/fdpic`), `/init` is built on this repository's C library (`userspace/libc`), and libgcc (GPL-3.0 with the
GCC Runtime Library Exception) supplies only what the compiler calls; the toolchain's uClibc-ng is built with it and
links no program of the userland. One piece carries other licences, to be settled in its own step:

- **The boot stub**, built on the pico-sdk. Of its 62,855 bytes of code and data, 23,250 are ours; the rest are the
  pico-sdk (BSD-3-Clause; its `printf` is MIT), TinyUSB (MIT), newlib and libgcc.
