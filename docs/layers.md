# The layers

The kernel's delta is an ordered series ([kernel/layers/series.json](../kernel/layers/series.json)). Each layer builds
with only the layers beneath it, and each enters this repository with a record that answers the same checklist: what
stands between it and upstream Linux, and what is still to do. "Open" lines are known work, done in later steps,
each one rebuilt and retested.

## Layer 1: the RP2350 SoC core (01-04)

It boots the Adafruit Fruit Jam (RP2350B, Cortex-M33, no MMU, 8 MiB of PSRAM) to a shell over USB-CDC. The
`rp2350-layer1` identity's xipImage (`4cb0a3a9`; with its slot header, `c71e0402`) is byte for byte the Image that
booted on 2026-11-02, built there from the project's earlier tree. Its comments and Kconfig entries were rewritten
for this repository, and an unused `select` removed ([provenance.md](provenance.md)); its code was not changed.

| Layer | What | Upstream as |
| --- | --- | --- |
| 01-nommu-mremap-vma-tree | `do_mremap()` on no-MMU changes `vm_end` without updating the VMA tree: a use-after-free reachable from user space, present in mainline | a fix to linux-mm, cc stable |
| 02-nommu-rlimit-as | no-MMU counts `total_vm` exactly and checks `RLIMIT_AS` in mmap and mremap | a feature, to linux-mm |
| 03-rp2350-soc | the SoC on v7-M: Kconfig, the machine, TIMER0, the NVIC's priority bits, the Armv8-M stack limit, atomics without the exclusive monitor | the platform series |
| 04-rp2350-udc | the RP2350 USB device controller in the gadget framework; with `g_serial` it is the console, since the bench has no UART link | the platform series, its console patch |

### The checklist

1. **Layer.** 01-02 are fixes any no-MMU Linux wants, sent before the platform. 03-04 are layer 1.
2. **Shared kernel files.** 03 changes `arch/arm/Kconfig` and `Makefile`, the atomics, bitops and cmpxchg headers,
   `entry-v7m.S`, `irq.c`, `call_with_stack.S`, `mm/nommu.c`, `proc-v7m.S`, `irq-nvic.c` and the clocksource
   Makefile. Each is one of:
   - the Armv8-M Mainline stack limit (MSPLIM and PSPLIM) in the entry code, the IRQ stack and `call_with_stack`: a
     feature of every v8-M Mainline core, offered as generic;
   - atomics, bitops and cmpxchg in their interrupt-masked forms (`ARCH_NO_EXCLUSIVE_MONITOR`), because the
     RP2350's PSRAM does not complete load- and store-exclusive;
   - the NVIC's priority bits and `proc-v7m.S` setup: only what v7-M does not already do for v8-M.
   Open: each hunk is checked against mainline's v7-M again when the series is cut.
3. **Existing upstream code first.** The UDC is a gadget-framework driver, and the console is mainline's `g_serial`.
   TIMER0 is declared through the OF timer framework. Open: the MPU (PMSAv8) arrives in a later layer, built on
   `arch/arm/mm/pmsa-v8.c`.
4. **The standard subsystem.** Met: the UDC, the clocksource and clockevent, the PL011.
5. **Description by device tree.** The UDC and TIMER0 take their registers from the device tree. Open: `rp2350.c`
   still names the watchdog, ticks, PSM and ACCESSCTRL blocks by address (3 `*_BASE` defines). Also open: the DTS
   is one board file (`fruitjam-minimal.dts`), to be split into `rp2350.dtsi` and the board's `.dts`, with a YAML
   binding for each `raspberrypi,rp2350-*` compatible and a registered vendor prefix in place of `p2nux,`
   properties.
6. **Instruments.** Open: the UDC's development build has a `/proc/fjudc` control (the re-arm switch), to move to
   debugfs.
7. **Profiles and lab code.** Open: `rp2350.c` and the UDC have `CONFIG_FRUITJAM_DEV` paths (the BOOTSEL restart,
   the 1200-baud touch, the re-arm switch). The symbol is not defined in layer 1, so they are compiled out here. They
   stay out of the upstream copy, and whether a "reboot to the boot ROM" belongs in layer 1 is a question for the RFC.
   A layer-1 image reaches BOOTSEL without a button another way: a panic stops the watchdog being fed, and the
   development boot stub turns the watchdog reset into BOOTSEL (30.6 s, measured on 2026-11-02).
8. **Names.** Open: the machine is `mach-fruitjam` and `ARCH_FRUITJAM` today; upstream it is `ARCH_RP2350`, with
   the board in the device tree. The rename is its own step, rebuilt and retested.
9. **Licence and provenance.** Met: every file is GPL-2.0-only with the owner's copyright, ip-check passes, and every
   file was compared with the projects it could have come from ([provenance.md](provenance.md), 2026-11-02). The
   UDC's register defines, which had the pico-sdk's form, are the datasheet's now, and the device tree cites the
   datasheet. One line of 03, `select HAVE_ARCH_PFN_VALID if MMU || !ARM_SINGLE_ARMV7M`, is also jserv/cortexm-linux's
   patch 0011, Jim Huang's, and his analysis is credited. Open: whether that line goes upstream as his patch or as
   ours crediting him.
10. **Upstream style.** `checkpatch.pl --strict` (2026-11-02): the patches 01, 02 and 04 have no errors (04 no
    warnings either); 03 has 2 errors and 7 warnings; the owned C files have no errors, 9 warnings and 108 checks,
    the UDC most of them, and the DTS 26 checks. Every prefix builds. Open: all of it clean before the RFC, plus
    `W=1` and sparse.
11. **Disclosure.** Met in this repository: every commit carries `Assisted-by` and the owner's `Signed-off-by`. Open:
    the series sent to Linux carries only the owner's sign-off, and the cover letter says how the tools were used.
