# The layers

The kernel's delta is an ordered series ([kernel/layers/series.json](../kernel/layers/series.json)). Each layer builds
with only the layers beneath it, and each enters this repository with a record that answers the same checklist: what
stands between it and upstream Linux, and what is still to do. "Open" lines are known work, done in later steps,
each one rebuilt and retested.

Numbering: 03-arm-xip-etext entered the series on 2026-11-12, and the layers after it moved up by one. Records and
build outputs from before that date call `04-rp2350-soc`, `05-rp2350-udc` and `06-v7m-faults` 03, 04 and 05.

## Layer 1: the RP2350 SoC core (01-05)

It boots the Adafruit Fruit Jam (RP2350B, Cortex-M33, no MMU, 8 MiB of PSRAM) to a shell over USB-CDC. On the pin,
Linux 7.3.4, the `rp2350-layer1` identity's xipImage before layer 03 (`7663227b`, 1,764,396 bytes) booted the board
to its shell on 2026-11-11 with no warning, error or BUG in its boot log. It was not sound: the first `ls /dev` or
`ls /proc` hit a hardened-usercopy BUG, the kernel hung, and the watchdog reset the board (layer 03, below). On
Linux 7.3.1, the pin before, the same layers built `4cb0a3a9` (with its slot header, `c71e0402`), byte for byte
the Image that booted on 2026-11-02 from the project's earlier tree, with the same fault: its comments and Kconfig
entries were rewritten for this repository, and an unused `select` removed ([provenance.md](provenance.md)), and
its code was not changed. With layer 03 the identity builds `5efdb856` (1,764,396 bytes, byte for byte from a fresh
tree, 2026-11-12); that Image booted the board on 2026-11-12 and listed `/dev` and `/proc` in full, twice. On
Linux 7.3.5 (re-pinned 2026-11-21) layer 01 is the fix as sent to linux-mm, with a guard for a grow into a range
mapped again since a shrink, and 02 was rebased onto it; the identity builds `73726ccf` (1,764,412 bytes), not yet
run on the board. On Linux 7.3.9 (released 2026-12-14, re-pinned 2026-12-15) all twelve layers replay with no line
changed, and layer 01 carries a second fix of p2nux's own: 7.3.9's backport of 44926897b6c2 put `mmdrop_async()`
inside `mm/mmap_lock.c`'s `CONFIG_MMU` block while `kernel/fork.c` still calls it on NOMMU, so layer 01 moves it
below that block. p2nux supports its own builds of the no-MMU parts it relies on: such a fix is carried in the
layers until a pinned release has it, here until the rebase onto 7.4, where the function is outside any
`CONFIG_MMU` block (series.json records both fixes and when each is dropped). Layer 0, mainline as released, does
not link on 7.3.9, so `mainline-mps2` is unsupported on this pin. Every other identity's 7.3.9 Image is in its
identity file. The whole series' Image on 7.3.5, `rp2350-faults` `994a2f88`, booted the board on 2026-11-21 with
the development boot stub and userland: `/dev` and `/proc` listed in full twice, and the boot log has no warning,
error or BUG.

On 2026-11-22 layer 02 became the four-patch series for linux-mm, as revised after two adversarial reviews: a range
is never mapped twice in one mm, and the copy a second private mapping gets is shared by no other mapping. Each
identity's Image then built byte for byte from two fresh trees: `rp2350-layer1` `69829366`, `rp2350-faults`
`fb88aed0`, `rp2350-sd` `ab74b51a`, `rp2350-wifi` `4c92f6d8`, `rp2350-wifi-dev` `edd262d1`. The production Image,
`rp2350-wifi` `4c92f6d8`, then ran on the board against `3d35f7d3` the same day: the shell suite passes on both, the
same apart from PIDs and free memory, and the mm tests that stop the old Image (two regions at one start, one range
mapped twice) pass on the new one with nothing left after exit. The board runs this document cites by hash were made
with the Images named there.

| Layer | What | Upstream as |
| --- | --- | --- |
| 01-nommu-mremap-vma-tree | `do_mremap()` on no-MMU changes `vm_end` without updating the VMA tree: a use-after-free reachable from user space, present in mainline since v6.1; the stale range is public on linux-mm since July 2026 | sent to linux-mm 2026-11-21; on review, Hajime Tazaki carries the fix in his no-MMU work, and this layer is carried until it lands |
| 02-nommu-rlimit-as | no-MMU mmap: one range never mapped twice in an mm, a second private mapping is an unshared copy, two regions may share a start (an unprivileged `BUG()`), `total_vm` exact, `RLIMIT_AS` enforced | held, not sent as patches (2026-11-24) |
| 03-arm-xip-etext | an XIP kernel ends `_etext` with the text, as `vmlinux.lds.S` does, so hardened usercopy no longer takes the read-only data for kernel text | sent to linux-arm-kernel (RMK) 2026-11-24, cc stable |
| 04-rp2350-soc | the SoC on v7-M: Kconfig, the machine, TIMER0, the NVIC's priority bits, the Armv8-M stack limit, the Cortex-M33's ACTLR.EXTEXCLALL cleared at boot, and the SRAM text: udelay's timer loop and the cycle counter's reader run from SRAM, so their timing no longer depends on the XIP cache | the platform series; its CONTROL.FPCA and EXTEXCLALL fixes sent ahead of it, to linux-arm-kernel 2026-11-24 |
| 05-rp2350-udc | the RP2350 USB device controller in the gadget framework; with `g_serial` it is the console, since the bench has no UART link | the platform series, its console patch |

### The checklist

1. **Layer.** 01-02 are fixes any no-MMU Linux wants and 03 one any ARM XIP kernel with hardened usercopy wants,
   sent before the platform. 04-05 are layer 1.
2. **Shared kernel files.** 03 changes `arch/arm/kernel/vmlinux-xip.lds.S` (its own section, below). 04 changes `arch/arm/Kconfig` and `Makefile`, `asm/v7m.h`,
   `entry-v7m.S`, `irq.c`, `call_with_stack.S`, `proc-v7m.S`, `irq-nvic.c` and the clocksource
   Makefile. Each is one of:
   - the Armv8-M Mainline main stack limit (MSPLIM; no layer sets PSPLIM) in the entry code, the IRQ stack and
     `call_with_stack`: a feature of every v8-M Mainline core, offered as generic;
   - the NVIC's priority bits and `proc-v7m.S` setup: only what v7-M does not already do for v8-M. The setup
     includes the Cortex-M33's own entry, which clears ACTLR.EXTEXCLALL before the first atomic: a pico-sdk loader
     leaves it set, and then every LDREX/STREX loop in PSRAM runs forever (the boot contract, [boot.md](boot.md)).
     Generic to the Cortex-M33, offered as such; the kernel's atomics, bitops and cmpxchg are mainline's.
   Open: each hunk is checked against mainline's v7-M again when the series is cut.
3. **Existing upstream code first.** The UDC is a gadget-framework driver, and the console is mainline's `g_serial`.
   TIMER0 is declared through the OF timer framework. Open: the MPU (PMSAv8) arrives in a later layer, built on
   `arch/arm/mm/pmsa-v8.c`.
4. **The standard subsystem.** Met: the UDC, the clocksource and clockevent, the PL011.
5. **Description by device tree.** The UDC and TIMER0 take their registers from the device tree. Open: `rp2350.c`
   still names the watchdog, ticks, PSM and ACCESSCTRL blocks by address (3 `*_BASE` defines). Met (2026-11-25):
   the device tree is hardware only, `raspberrypi/rp2350.dtsi` on mainline's `armv7-m.dtsi` and the board's
   `rp2350-adafruit-fruit-jam.dts`, with YAML bindings for the timer, the UDC and the board; `dtbs_check` and
   `dt_binding_check` pass. The boot stub's own DTS (`boot/stub/fruitjam-stub.dts`, ours) includes the board's and
   adds /chosen's slots and bootargs, ramoops, the userland map, and the devices no public driver binds. Open:
   `rp2350.c` and the SD driver find clk_sys by the path `/sysclk`, not by a `clocks` phandle.
6. **Instruments.** Open: the UDC's development build has a `/proc/fjudc` control (the re-arm switch), to move to
   debugfs.
7. **Build profiles and development switches.** Met (2026-11-25): the `CONFIG_FRUITJAM_DEV` paths (the BOOTSEL and hang restarts,
   the 1200-baud touch, the re-arm switch, the debugger's access left open) are layer 10, ours, and layers 04-05
   carry the production form of the three files it changes (Layer 10). Whether a "reboot to the boot ROM" belongs in
   layer 1 is a question for the RFC.
   A layer-1 image reaches BOOTSEL without a button another way: a panic stops the watchdog being fed, and the
   development boot stub turns the watchdog reset into BOOTSEL (30.6 s, measured on 2026-11-02).
8. **Names.** Open: the machine is `mach-fruitjam` and `ARCH_FRUITJAM` today; upstream it is `ARCH_RP2350`, with
   the board in the device tree. The rename is its own step, rebuilt and retested.
9. **Licence and provenance.** Met: every file is GPL-2.0-only with the owner's copyright, ip-check passes, and every
   file of 01-02 and 04-05 was compared with the projects it could have come from ([provenance.md](provenance.md),
   2026-11-02); layers 03 and 06 came later and have their own records (Layer 03, item 4; Layer 06, item 5). The
   UDC's register defines, which had the pico-sdk's form, are the datasheet's now, and the device tree cites the
   datasheet. One line of 04, `select HAVE_ARCH_PFN_VALID if MMU || !ARM_SINGLE_ARMV7M`, is also jserv/cortexm-linux's
   patch 0011, Jim Huang's, and his analysis is credited. Open: whether that line goes upstream as his patch or as
   ours crediting him.
10. **Upstream style.** `checkpatch.pl --strict` (2026-11-02): the patches 01, 02 and 05 have no errors (05 no
    warnings either); 04 has 2 errors and 7 warnings; the owned C files have no errors, 9 warnings and 108 checks,
    the UDC most of them, and the DTS 26 checks. Every prefix builds. Open: all of it clean before the RFC, plus
    `W=1` and sparse.
11. **Disclosure.** Met in this repository: every commit carries `Assisted-by` and the owner's `Signed-off-by`. Open:
    a patch sent to Linux carries only the owner's sign-off and no tag for the tool: Linux's
    `Documentation/process/generated-content.rst` (v7.4-rc2) asks instead that each changelog say which tool was
    used, for which parts, and how the change was tested, and `coding-assistants.rst` there no longer defines an
    `Assisted-by` tag.

### Known defects in 05-rp2350-udc

An adversarial review on 2026-11-11 found these in the UDC as this repository carries it. A reworked driver, with
its clock and resets from the device tree, is measured on the board and replaces this one in a later commit.

- `USB_UDC_RP2350` is `bool`, so with `USB_GADGET=m` the driver silently drops out of the build.
- OUT data the controller has already acknowledged can be dropped, and the data PID can be rewound past a received
  packet.
- It serves exactly three fixed endpoints, named for this board, so gadget functions beyond `g_serial` (an HID
  function's interrupt endpoint, for one) do not bind.
- An endpoint abort can busy-wait up to 1 ms in hard IRQ: four at every bus reset and one at every SETUP (not
  measured).
- Probe and remove leave the controller powered and out of reset after a later failure.
- `__attribute__((__noipa__))` is GCC-only.
- A bulk-IN packet can reach the host a byte or two longer than it was armed: the length the controller hands back
  is the OR of the new length and that buffer's previous one (18 bytes armed after 17, 19 handed back). It was seen
  under real serial traffic at about one in 0.4 to 3 million short packets, and not in 2.6 million synthetic short
  packets (2026-11-24), so it needs a load not yet identified. A fix that stores the length before setting
  AVAILABLE, in two 32-bit stores, is written but not yet proven on the board.

## Layer 03: the XIP kernel's `_etext`

Mainline's `arch/arm/kernel/vmlinux-xip.lds.S` sets `_etext` after `RO_DATA`, the exception table and the unwind
sections, where `vmlinux.lds.S` sets it at the end of the text. With `HARDENED_USERCOPY=y`, which layer 1's config
has, `check_kernel_text_object()` refuses any copy to user space from `_stext` .. `_etext`, so on an XIP kernel
every `copy_to_user()` of a constant in `.rodata` is reported as a kernel text exposure and ends in `BUG()`. The
first `getdents()` of any libfs directory is enough: `dir_emit_dots()` passes the `"."` literal from `.rodata` to
`filldir()`.

On the board, 2026-11-11, in a test build of layer 1 on 7.3.4 that keeps pstore's console across the reset, an `ls`
hung the kernel and the watchdog reset the board; pstore kept `usercopy: Kernel memory exposure attempt detected
from kernel text (offset 1337963, size 1)!`. The identities' Images before 03, `7663227b` (`rp2350-layer1`) and
`4f7015e0` (`rp2350-faults`), have the same linker script and config: their `_etext` (`0x1028abdc` in `7663227b`)
lies past `__start_rodata` (`0x1023e000`). The boot log does not show it, because nothing copies from `.rodata` to
user space before init's first directory listing. In QEMU (mps2-an385, `mps2_defconfig` with `XIP_KERNEL=y`,
`XIP_PHYS_ADDR=0x20000000` and `HARDENED_USERCOPY=y`) mainline gives the same report, from `filldir` through
`dir_emit_dots` and `dcache_readdir` to `sys_getdents`, and with 03 `/`, `/dev`, `/proc`, `/proc/self`, `/sys` and a
tmpfs all list in full. The earlier QEMU runs of these layers did not catch it, as they were not XIP.

03 sets `_etext = .;` directly after the `.text` output section, before `RO_DATA`, with a comment that says why, and
removes the old line. `_exiprom` still bounds the XIP area. The other users of `_etext` (kallsyms, profile,
dma-debug and the boot `Memory:` report) now see the text range they see on a non-XIP kernel. In the 2026-11-12
builds, `_etext` is `0x1023dc0c` in `rp2350-layer1` and `0x1023df2c` in `rp2350-faults`, both before
`__start_rodata` at `0x1023e000`; the Images keep their sizes, 1,764,396 and 1,764,412 bytes.

The project's reference 7.3.1 tree carried an equivalent change (`_etext` moved before `RO_DATA` under its
`CONFIG_ARM_PMSAV8_TASK_WINDOWS`). That option is not part of the upstream-shaped layers, so the change was lost with
them: the 7.3.1 layer-1 Image of 2026-11-02 already had `_etext` past `.rodata`.

### The checklist

1. **Layer.** A mainline fix for every ARM XIP kernel with hardened usercopy, nothing in it the RP2350's; it goes
   before the platform. Upstream as a fix to linux-arm-kernel (Russell King's tree), `Fixes:` the commit that enabled
   hardened usercopy on ARM, cc stable.
2. **Shared kernel files.** `arch/arm/kernel/vmlinux-xip.lds.S` only; the file is the same in 7.3.4 and in mainline
   (v7.4-rc2, the upstream patch's base), so the layer is the upstream patch's diff.
3. **Upstream style.** `checkpatch.pl --strict --no-signoff` (2026-11-12): the layer has no errors, warnings or
   checks. The upstream patch, with its changelog, has 2 warnings: a quoted log line over 75 characters, and the
   `Fixes:` id, which the shallow clone checked could not resolve.
4. **Licence and provenance.** Our own patch to GPL-2.0 Linux: one moved line and a comment, in the form
   `vmlinux.lds.S` already uses. ip-check passes.
5. **Open.**
   - The upstream changelog's RP2350 sentence is to be written from the board's runs with 03: `5efdb856` listed
     `/dev` and `/proc` in full on 2026-11-12 (Layer 1, above), and `rp2350-faults` `994a2f88` on 2026-11-21. Its
     `Fixes:` id is to be checked against mainline's full history.

## Layer 06: ARMv7-M and ARMv8-M Mainline faults

Mainline v7-M sends every fault to `__invalid_entry`, which prints the registers and spins: a user program's bad
pointer, undefined instruction, breakpoint or overrun stack stops the machine. With an ARMv8-M stack limit (layer
04's MSPLIM), a kernel stack overflow faults where the handler has no room, and the core locks up with nothing
printed.

06 routes HardFault, MemManage, BusFault and UsageFault to `__fault_entry` (`arch/arm/kernel/entry-v7m.S`,
`fault-v7m.c`, the SCB fields in `asm/v7m.h`):

- **From user space** (Thread mode, process stack, basic frame) the fault becomes the task's signal: SIGSEGV,
  SIGBUS, SIGILL, SIGFPE, or SIGTRAP for a BKPT with no debugger, with the address the core reports. Each fault is
  classified by its own field of CFSR, since another field may belong to a fault still pending.
- **The signal is acted on by PendSV**, at the kernel's own priority. The faults are at the IRQs' priority or above,
  so the kernel must not run on in them: the entry pends PendSV, with a `dsb; isb` so that it is seen before the
  return, and PendSV tail-chains before any Thread mode instruction.
- **A stacking fault** leaves no frame at the task's sp. The entry reads a zeroed frame of the kernel's in its
  place, clears every exception the core left pending for the task (an unstacked SVC, the fault the stacking fault
  was taken over) and their status, and the task ends by a signal it cannot catch.
- **A stack limit violation on the main stack**, taken as a UsageFault or, with interrupts masked or at an IRQ's
  priority, escalated to HardFault, moves to a 2 KiB overflow stack before anything is pushed, with MSPLIM cleared
  first, and panics with the stack pointer and the limit; when sp is above the limit, the core stacked the fault's
  frame there, and the panic first names the overflowing code's pc and lr from it. Measured: the core refuses the
  access or stack pointer update that would cross the limit, and leaves sp at or just above it, so the handler has
  no room it can rely on.
- **Any other fault keeps the fatal path**, a fault in the kernel among them. On no-MMU the kernel's user accesses
  have no fixups, so a bad pointer passed to a system call still stops the machine.

Measured on the Fruit Jam, 2026-11-11, with a test build of identity `rp2350-faults`'s tree as it was then
(`dcf6c44f`): today's code without layer 03 and without the pc and lr line, plus CONFIG_LKDTM, two test-only LKDTM crash types (overflow with interrupts off; small frames), and an
initramfs probe harness that logs to the kernel log and then starts the board's own root. Each probe runs in a
vforked child; "parent sleeps" means the parent is in `sleep(2)`, not waiting, when the child faults.

| Probe | Before 06 | With 06 |
| --- | --- | --- |
| undefined instruction | machine stops | SIGILL, cfsr `00010000` |
| load from `0xf0000000` | machine stops | SIGBUS, addr `f0000000`, cfsr `00008200` |
| a handler for that SIGBUS | machine stops | the handler runs, with si_addr `0xf0000000` |
| sp set to 0, then `svc`; then a spin | machine stops | SIGBUS (stacking fault), cfsr `00001000` |
| the same, parent sleeping | machine stops | SIGBUS; the parent wakes 2 s later |
| sp set to 0, then `udf`, parent waiting or sleeping | machine stops | SIGBUS for the child only: no other task signalled |
| `bkpt` | machine stops (HardFault) | SIGTRAP `TRAP_BRKPT`, hfsr `80000000` |
| LKDTM `EXHAUST_STACK` | lockup | panic: `sp 1113e1b0 limit 1113e000 cfsr 00100000`, kept by pstore |
| overflow with interrupts off | lockup | panic, escalated: `hfsr 40000000`, kept by pstore |
| overflow in small frames | lockup | panic with sp at the limit, `sp 1113e000 limit 1113e000` |

init ran every probe and then started the board's shell. The same probes pass in QEMU on Cortex-M3 (mps2-an385)
and Cortex-M33 (mps2-an505, with the stack limit). The pc and lr line was added after the board run and tested in
QEMU only: on mps2-an505, LKDTM `EXHAUST_STACK` printed `kernel stack overflow at pc recursive_loop+0x5/0x74 lr
recursive_loop+0x64/0x74` before the panic. The identity's Image with it was `4f7015e0`, 1,764,412 bytes, built byte
for byte from a fresh tree; with layer 03 it is `eda02297`, the same size, built byte for byte from a fresh tree on
2026-11-12. The board has run neither with the probes; the identity's 7.3.5 Image, `994a2f88`, booted it on
2026-11-21 (Layer 1, above). The user rows' "before" is mainline's `__invalid_entry`; the
overflow rows' "before" is QEMU's (`Lockup: can't escalate 3 to HardFault`), not measured on the board.

The adversarial review of the first form (2026-11-11) found what this table now covers: the fatal path ran in the
fault's own context, at priority 0, and hung the machine when no other task returned to user space; a stacking
fault's original fault stayed pending and was delivered to whichever task returned next (init: a panic); an
overflow with interrupts off locked up. The board's first table passed only because its parent was in `wait4`.

### The checklist

1. **Layer.** Generic v7-M and v8-M Mainline: nothing in it is the RP2350's. The stack-limit path is built only
   with CONFIG_ARMV8M_STACK_LIMIT, and runs only when CFSR.STKOF is set.
2. **Shared kernel files.** `arch/arm/kernel/Makefile`, `entry-v7m.S` and `asm/v7m.h`; `fault-v7m.c` is new.
3. **Upstream as** two patches to linux-arm-kernel, offered in the ARMv8-M thread: user faults as signals, then the
   kernel stack overflow (which depends on the MSPLIM patch from 04).
4. **Upstream style.** `checkpatch.pl --strict --no-signoff` of v7.3.4 (2026-11-11): the 06 patch has no errors or
   warnings and 8 checks, each "Prefer using the BIT macro" (the SCB field defines in `asm/v7m.h`); `fault-v7m.c`
   (`-f`) has no errors, 2 warnings ("Possible unnecessary KERN_ERR" and "KERN_INFO") and no checks. Open: clean
   before it is sent.
5. **Licence and provenance.** `fault-v7m.c` is GPL-2.0-only with the owner's copyright, and ip-check passes. Open:
   [provenance.md](provenance.md)'s donor comparison (2026-11-02) predates 06, and no comparison of `fault-v7m.c` or
   the 06 patch is recorded.
6. **Open.**
   - **Series order:** 04 turns on MSPLIM and DIV_0_TRP before 06 can handle them, so a tree at 04 hangs where 06
     would signal or panic: for upstream, 06 goes first.
   - The MSPLIM instructions are `.inst.w`, as in 04, since `-march=armv7-m` has no name for MSPLIM.
   - Imprecise BusFaults (IMPRECISERR) are given to the current task with no address, and one taken in the kernel
     stops the machine. Whether the RP2350 reports a user store to a closed peripheral as imprecise is unmeasured.
   - The panic names the overflowing code's pc and lr only when the core stacked a frame (sp above the limit),
     and gives no backtrace. Its line is not yet measured on the board.
   - A BKPT is reported at its own pc; a handler that returns runs it again, as on other ARM Linux.
   - The probe harness is a test program of the review's, not yet a program of this repository.

## Layer 07: no mmap of procfs files on no-MMU (a backport)

No-MMU `mmap()` of a regular file never calls the file's `mmap`: it reads the file into a private copy, with
`nommu_region_sem` held for writing. Reading `/proc/maps` takes the same semaphore, so one `mmap(MAP_PRIVATE)` of
it, by any user, deadlocks the memory map: every later mmap, munmap and exit hangs behind it. Christian Brauner's
"proc: don't let NOMMU map procfs files" (v2 36/51, 2026-11-04; Fixes 786d7e1612f0, Cc stable) refuses the mapping.
07 is his diff, unchanged; [series.json](../kernel/layers/series.json) names the message and its sha256.

On the Fruit Jam, 2026-11-21, a test program's child mapped `/proc/maps` privately, then the parent tried an
anonymous mmap. On the earlier development kernel, which lacks the fix, the child blocked, the parent's mmap hung behind it,
and the shell stopped answering. On `rp2350-faults` `994a2f88` the child's mmap failed with ENODEV, the parent's
succeeded, and the shell ran on.

1. **Layer.** A mainline fix, not ours. It is dropped when the pinned stable release carries it.
2. **Shared kernel files.** `fs/proc/inode.c` only.
3. **Upstream as** Brauner's own series; nothing of ours is sent.
4. **Licence and provenance.** GPL-2.0-only, as the file it changes; credited in [NOTICES](../NOTICES).

## Layer 08: the Fruit Jam's SD card slot

The Fruit Jam wires its microSD slot to GPIO34-39 (CLK, CMD, DAT0-3) and gives it no SD host controller. 08 drives
the card's native four-bit bus itself and offers the card as a block device, `/dev/fjsd`, with its MBR partitions
`/dev/fjsd1` onwards. Its files are `drivers/block/fruitjam_sd/`, with its own Kconfig (`FRUITJAM_SD`) and Makefile:

- **The engine** (`fruitjam_sd.c`, `fruitjam_sd.h`): identification (CMD0, 8, ACMD41, 2, 3, 9, 7, ACMD6 for the
  four-bit bus, CMD16), the CSD's capacity, CMD17 and CMD18 reads, CMD24 and CMD25 writes, every command and data CRC
  checked, and the card stopped and asked its state when a read fails. A ready card's commands go through a PIO
  command machine; a capture it gets wrong turns it off and the commands are bit-banged from then on.
- **The board's primitives** (`fruitjam_sd_hw.h`): PIO1's state machine 1 is the receiver, overlaid with the
  transmitter for a write, and state machine 2 the command machine; DMA channel 0 moves a block's capture and
  channel 12 re-arms it for the next block of a CMD18 stream, which ends on DMA_IRQ_1. The PIO programs' words are
  built in C (`fruitjam_sd_{rx,tx,cmd}_instr.h`), so the receiver can be rebuilt for another timing.
- **High speed, trained at every boot.** CMD6 in mode 0 asks the card's access modes; a card that offers high speed
  is switched, and the receiver, at divider 1, is swept rung by rung over eight sectors, keeping the middle of the
  widest run of good sample points. The transmitter's speed is tried on the one sector below the first partition
  and kept only when the sector reads back exact.
- **The block device** (`fruitjam_sd_blk.c`, `fruitjam_sd_card.c`): a bio-based gendisk; reads are gathered
  into CMD18 streams of at most 32 sectors and writes go out as CMD25 runs of at most 16. The card is brought up
  from a delayed work item 500 ms after boot, its last sector read as a check, and the disk added from that work,
  outside the engine's lease.

What the boot loader leaves, the driver no longer assumes. The board's earlier development driver relied on the
earlier development boot stub having released PIO1, the DMA and the GPIO banks from reset, set PIO1's GPIO window to
GPIO16-47 and left PIO1's state machine 0 running. This repository's boot stub releases only TIMER0, the PLLs and
PIO1. `fj_hw_acquire()` now releases DMA, IO_BANK0, PADS_BANK0 and PIO1 from reset through the RESETS clear alias
(never into reset: another state machine of PIO1 may be running), waits up to 1 ms for RESET_DONE, sets the GPIO
window to 16 unless a running state machine uses the other window, and refuses state machines 1 and 2 when enabled
and DMA channels 0 and 12 when busy. Every pin, pad and function select it uses it sets itself. The bit time is
derived from clk_sys, which must be 324 MHz: the engine reads the device tree's `/sysclk` `clock-frequency` and
refuses another.

Measured on the board on 2026-11-21 (the commit's record: a 31 GB card trained to 46 MHz, its ext2 partition checked and mounted at boot, raw reads stable, a 256 KiB write intact after a remount). The identity `rp2350-sd` (01-08, `rp2350-layer1`'s config plus `FRUITJAM_SD`) builds
`7db70773`, 1,807,152 bytes, byte for byte from two fresh trees on 2026-11-21 with no warnings; `__log_buf` is at
`0x1101f198`. On the host (`tools/tests/test_fruitjam_sd.py`), the engine as the kernel builds it runs 121 cases
against a card model under ASan and UBSan, and its PIO programs run cycle by cycle against a card.

### The checklist

1. **Layer.** A board driver, after the SoC and its console; nothing beneath it depends on it, and it builds only
   with `FRUITJAM_SD`, which `rp2350-sd` sets, and the identities built on it (`rp2350-wifi`, `rp2350-wifi-dev`).
2. **Shared kernel files.** `drivers/block/Kconfig` and `drivers/block/Makefile`, one line each; the rest is owned
   files.
3. **Existing upstream code first.** Open: the driver does not use the MMC core. Upstream, this slot is an MMC host
   driver on the PIO (`drivers/mmc/host/`), with the card's identification, speed modes and the block device left
   to the MMC core and `mmc_block`, and the PIO programs kept.
4. **The standard subsystem.** The block layer (a bio-based disk, the partition scan) is met; the card behind it is not the MMC
   subsystem's (item 3).
5. **Description by device tree.** Open: the driver probes from `module_init`, not from a device-tree node; it takes
   only DMA_IRQ_1 from the `fruitjam,sd-dma` node and clk_sys from `/sysclk`. The pins, PIO1, its state machines and
   program slots, the DMA channels, the RESETS block and the SRAM bounce (0x2007ad00-0x2007b130, below the boot
   stub's fault record at 0x2007ba00) are fixed in the source. Each moves to the device tree with the MMC host.
6. **Instruments.** None: the development driver's `/proc` controls and per-phase timings are left out. The engine
   keeps its counters in `struct fruitjam_sd_info`, read by the tests only.
7. **Build profiles and development switches.** None: the development driver's bench and its `CONFIG_FRUITJAM_DEV` paths are left
   out, and `FRUITJAM_SD` does not depend on `FRUITJAM_DEV`. Open: the boot-time training writes a test pattern to
   the sector below the first partition, which no filesystem owns but a partitioning tool could; an MMC host would
   tune with CMD19 instead, which the card's default and high-speed modes do not offer.
8. **Names.** Open: `fjsd` and `fruitjam,sd-dma` are the board's names; upstream the host is the SoC's PIO and the
   card an `mmcblk`.
9. **Licence and provenance.** Every file is GPL-2.0-only with the owner's copyright, and ip-check passes. The SD
   framing, the CRCs and their bit order, the initialization sequence, the packed-nibble decode, the receiver's
   program and the transmitter's algorithm were distilled from the owner's own earlier SD driver, MIT-licensed
   ([provenance.md](provenance.md), "Layer 08"). Compared with the pico-sdk, TinyUSB and Linux's `drivers/mmc`,
   `drivers/block` and `lib/crc`: no match beyond Linux's include lists. Licence note reviewed and approved by the copyright holder.
10. **Upstream style.** `checkpatch.pl --strict` of v7.3.5 (2026-11-21): the 08 patch has no errors, warnings or
    checks; the owned C files (`-f`) have no errors, no warnings and 365 checks, 324 of them lines over 100 columns
    (none over 125), 17 multiple assignments, 13 "Prefer using the BIT macro", 7 missing blank lines after a
    declaration and 4 `uint*_t` in the host build's typedefs. Open: clean before an RFC, with `W=1` and sparse.
11. **Disclosure.** As layer 1 (Layer 1, item 11).
12. **Open.**
    - Card detect (GPIO33) is not read: the card is looked for once, at boot, and a card changed after boot is
      not seen.
    - One fixed SRAM bounce; the engine and the device are single-instance.

## Layer 09: the Fruit Jam's ESP32-C6 as wlan0

The Fruit Jam's Wi-Fi is an ESP32-C6 on its own SPI link: SCK GPIO30, MOSI GPIO31, MISO GPIO28, CS GPIO46, and
READY on GPIO3. With c6-nic on the C6 (this project's firmware, `firmware/c6-nic`, shipped
apart: Apache-2.0, built on ESP-IDF), the C6 is the station: it scans, joins and keeps the link, and hands Ethernet
frames across. 09 makes those frames `wlan0`, under Linux's own stack, and passes the station's commands through
`/dev/c6ctl`. Its files are `drivers/net/fruitjam_c6/`, with its own Kconfig (`FRUITJAM_C6`) and Makefile:

- **The link engine** (`fruitjam_c6_link.c`, `fruitjam_c6_hw.h`): PIO2's state machine 2 as a one-bit SPI-HD
  master in mode 3 at 18 MHz (instruction slots 20-22), the data phases past eight bytes moved by DMA channels 14
  and 15, CS and READY on SIO. The DMA works only on an SRAM bounce (0x2007c000-0x2007c618); the CPU copies each
  frame in or out. All DMA channels share the DMA's one read and one write port, and a DMA access to PSRAM holds the
  port for hundreds of nanoseconds. Until 2026-11-25 the link's DMA worked on PSRAM directly, and that starved the
  display's pixel channel (layer 11): the picture was lost at 130 kB/s received. c6-nic's 52-byte register block is read twice and taken only when the two reads
  agree.
- **The contract** (`fruitjam_c6_proto.h`): c6-nic's registers and frames, version 1. Who may send and who may read
  is in the C6's counters, never in an interrupt: a frame goes when a receive buffer is armed, and one is read
  while the C6 says one is queued.
- **The network driver** (`fruitjam_c6_nic.c`): at boot, from a work item, it looks for c6-nic for up to five
  seconds and registers `wlan0` (the C6's MAC address) and `/dev/c6ctl` (root's, 0600) when it answers; a C6 with
  other firmware (Adafruit's nina-fw) gets nothing registered. The link runs while anyone uses it, `wlan0` up or
  `/dev/c6ctl` open, and closes when the last user goes, so an idle board drives no SPI; one thread owns it. The
  carrier is set from the C6's link byte when the link opens, then from its link events. `/dev/c6ctl` carries one
  command a `write()` and one reply or event a `read()`, untouched, and writers are serialized.

What the development driver it comes from relied on, this one does not. The development driver was started by hand
under the C6's maintenance claim, and found PIO2 and the DMA already out of reset (the audio and USB host drivers
did that). `fj_c6_acquire()` releases PIO2, the DMA, IO_BANK0 and PADS_BANK0 from reset itself (never into
reset), sets PIO2's GPIO window to 16 unless a running state machine uses the other, and refuses state machine 2
and DMA channels 14 and 15 when they are in use. The development driver's `/proc/c6nic` controls (pause, polling modes,
per-turn logs, caps, throttles) are left out, and nothing here drives the C6's reset or boot pins.

Measured on the board on 2026-11-21, with the boot stub (`b443191f`), this identity (`rp2350-wifi`, `3d35f7d3`),
and a test userland: this repository's, with the development userland's `wifi`, `netup` and `ping` added (not
shipped: they link uClibc-ng). c6-nic `dcfdc180` was found 0.33 s into the boot, on the first look. A scan
listed 6 networks; a WPA2 join came up in 75 ms; `netup` had a DHCP lease in 1.5 s, the resolver and the clock;
20 of 20 pings to the router and 4 of 4 to one.one.one.one by name were answered; a leave and a second join came up in
60 ms. In the same driver before its style fixes, with the soft-lockup and hung-task detectors set to panic: 600
pings in 10 minutes, all answered (the router 19 ms on average, one.one.one.one 35 ms), then 10 leaves and joins, all up in
53-158 ms, with no lockup or BUG. Without layer 09 (`rp2350-sd`) the kernel has no networking and no `wlan0`.

### The checklist

1. **Layer.** A board driver, after the SD card; nothing depends on it, and it builds only with `FRUITJAM_C6`,
   which `rp2350-wifi` and its development build `rp2350-wifi-dev` set.
2. **Shared kernel files.** `drivers/net/Kconfig` (its Kconfig sourced before `if NETDEVICES`, so the driver needs
   `NET` alone) and `drivers/net/Makefile`, one line each; the rest is owned files.
3. **Existing upstream code first.** Open: no cfg80211. The C6 runs the station in its own firmware, as a FullMAC
   card does; upstream, such a device is a cfg80211 driver with `nl80211` for scan and join, where here a private
   character device carries c6-nic's own commands. The link is the ESP32's SPI-HD slave protocol, which no upstream
   driver speaks.
4. **The standard subsystem.** The network device and Linux's IPv4 stack are met: ARP, IP, routes, sockets and DHCP
   by a user program. The wireless subsystem is not (item 3).
5. **Description by device tree.** Open: the driver starts from an initcall on the Fruit Jam
   (`of_machine_is_compatible`), with no node of its own; the pins, PIO2, its state machine and program slots, the
   DMA channels and the link's 18 MHz are fixed in the source.
6. **Instruments.** None: the development driver's `/proc/c6nic` is left out. `wlan0`'s counters are the standard ones.
7. **Build profiles and development switches.** None: `FRUITJAM_C6` does not depend on `FRUITJAM_DEV`, and the development driver's
   maintenance claim, polling modes and turn log are left out.
8. **Names.** Open: `wlan0` by name, before the stack could name it; `/dev/c6ctl` and `c6-nic` are the board's.
9. **Licence and provenance.** Every file is GPL-2.0-only with the owner's copyright, and ip-check passes. The
   engine and the network driver are cut down from the owner's own development driver for the C6
   (GPL-2.0-only), and the contract is the owner's c6-nic contract; nothing in them comes from ESP-IDF or
   ESP-Hosted. The SPI-HD command bytes are the ESP32-C6's documented slave protocol.
10. **Upstream style.** `checkpatch.pl --strict` of v7.3.5 (2026-11-21): the 09 patch has no errors, warnings or
    checks; the owned files (`-f`) have no errors, no warnings and 77 checks, 74 of them lines over 100 columns.
11. **Disclosure.** As layer 1 (Layer 1, item 11).
12. **Open.**
    - `wlan0` counts received frames it has no protocol for as drops (713 of 5,004 in the 10-minute soak): no
      IPv6 is built, and a home network sends it. Not yet confirmed frame by frame.
    - The way a user's credentials reach `/etc/wifi/psk`. The user programs, `wifi`, `netup` and `ping`, are in this
      repository's userland, with no C library (2026-11-22; [userspace/README.md](../userspace/README.md)).
    - The C6's reset is not driven: a C6 that has stopped answering needs the board power-cycled.
    - Single instance. The link's rate under this driver is not measured: the development kernel carried TCP at
      0.18-0.24 MB/s each way with c6-nic's release build (2026-11-21), half its figure a month before, and that
      is not explained yet.

## Layer 10: the development switches

`10-fruitjam-dev` is the development build's option, `CONFIG_FRUITJAM_DEV`, and everything it turns on: `reboot
bootsel` and `reboot hang`, the BOOTSEL restart when a host sets the USB-CDC console to 1200 baud, `/proc/fjudc`'s
re-arm switch, and ACCESSCTRL left open to the debugger. It is ours for good: never sent, never in a release, and
switched on only by the development identities (`rp2350-wifi-dev`, `rp2350-display-dev`, `rp2350-input-dev`). It changes
`mach-fruitjam/Kconfig`, `rp2350.c` and `udc-rp2350.c` by line (the
series' split files), so layers 04-05 hold what a production build compiles and the upstream copy has no development-only code.
The production form was cut by `unifdef -UCONFIG_FRUITJAM_DEV`, with ACCESSCTRL's lock folded to its production
value by hand: a production build compiles the same code before and after the move.

## Layer 11: the Fruit Jam's display

`11-fruitjam-display` adds `drivers/video/fruitjam_hstx/` and hooks it into `drivers/video`'s Kconfig and Makefile.
It is ours: not sent, upstream none.

- **The scanout** (`FRUITJAM_HSTX`): DVI out of the HSTX at 1280x720, 60.000 Hz (a 1440x750 raster at a 64.8 MHz
  pixel clock, clk_hstx = clk_sys = 324 MHz), from a 4-bit grey plane of 460,800 bytes at the bottom of SRAM. DMA
  channels 3, 4, 5, 9 and 10 play a 5,880-word frame table, frame after frame, with no CPU work. The frame's end is
  DMA interrupt 0, which counts frames, latches a CRC of the plane and applies a pending scroll in the blank.
- **The console and tty** (`FRUITJAM_HSTX_CONSOLE`): `console=ttyFJ0` puts printk on the screen, and `/dev/ttyFJ0`
  is a tty, 160x45 cells of the kernel's VGA 8x16 font. Scrolling remaps the frame table's rows; no pixels move.
  Not the VT layer, not fbcon, not fbdev or DRM.
- **The console's keyboard** (`FRUITJAM_HSTX_CONSOLE_KEYS`, with `INPUT`): an input handler on every keyboard types
  into `ttyFJ0` through a US keymap: Enter is CR, Backspace DEL, Ctrl gives the control codes, Alt sends ESC first,
  Caps Lock is letters only, and the arrows, Home, End, Insert, Delete, the page keys and F1-F12 send xterm's
  sequences. The modifiers are read from the keyboard's own key state, so a program that grabs it (`EVIOCGRAB`) and
  lets go never leaves one stuck. Layer 12's identities switch it on.
- **SRAM**: the plane from 0x20000000, then the command lists, the restart, latch and seed words, and the table, to
  0x2007ad00, below the SD card's captures. `fruitjam_hstx_hw.h` asserts the order at build time.
- **Counters**: `debugfs` `fruitjam_hstx/stats`: frames, the FIFO's empty and overflow counts, the frame CRC, the
  scroll timings, and the CPU cycles between frame interrupts, with the monotonic clock read under the same lock.
- **Tests**: `tools/tests/test_fruitjam_hstx.py` builds the pure-C parts on the host (the modes and table, the text
  layer, the register words, the keymap) under ASan and UBSan, and at -O2.

### Checked 2026-11-25

- **Builds:** both identities build byte for byte from two fresh trees:
  - `rp2350-display` `9c6330f3`, 2,422,060 bytes, 8,872 more than `rp2350-wifi`;
  - `rp2350-display-dev` `9805d711`.

  They have `rp2350-wifi`'s 23 warnings and none of their own, and the other identities keep their hashes.
- **On the Fruit Jam:** `rp2350-display-dev` ran against `rp2350-wifi-dev`, with the same stub (its bootargs plus
  `console=ttyFJ0`).
  - The display probed and the mode came up at 60.000 Hz.
  - The boot log and a line written to `/dev/ttyFJ0` were on the screen, grabbed by an HDMI capture box.
  - No BUG, and the crash path still reached BOOTSEL in 29 s.
  - The before kernel showed no picture.
- **Under Wi-Fi traffic:** this host sent UDP to the board at 150, 300 and 450 kB/s, with idle runs before and after.
  - `debugfs` `fruitjam_hstx/stats` sums the CPU cycles between frame interrupts. clk_sys is five times the pixel
    clock, so a frame is 5,400,000 cycles, and the sum over a window less that per frame is the time the raster
    stalled.
  - With the C6 link's DMA on PSRAM: stalls of 0.14, 10.4 and 18.8 ms a 28 s window, and the capture box lost the
    picture at every load.
  - With the link's DMA on its SRAM bounce (layer 09): every window within the idle runs' noise (under 22,000
    cycles), the picture held at every load, and 133, 261 and 406 kB/s arrived.
- **Not yet checked:** a shell on `ttyFJ0`; the init starts its shell on the USB serial port.

## Layer 12: the Fruit Jam's USB host

`12-fruitjam-usb` adds `drivers/input/fruitjam_usb/` and hooks it into `drivers/input`'s Kconfig and Makefile. It is
ours: not sent, upstream none.

- **The wire** (`FRUITJAM_USB`): a full-speed USB host made of PIO0's four state machines on GPIO1 and GPIO2 (D+,
  D-), with USBH_PWR on GPIO11. One machine sends, two measure the runs between the edges of each line, and one sends
  the handshake in hardware after a reply. A frame clock on PIO2 state machine 0 ticks every 1.000 ms and DMA writes
  each start-of-frame, so frames never stretch. DMA channels 1, 2, 6, 7, 8 and 11; the transmit words and the runs
  in the USB controller's DPRAM above the device side's first kilobyte, the start-of-frame ring and the encoded
  tokens in SRAM from 0x2007c980. No DMA touches PSRAM.
- **Shared blocks**: PIO2 also runs the C6 link (layer 09) on state machine 2. The host writes PIO control registers
  only through the atomic set and clear aliases, on its own machines' bits, and releases resets the same way. The
  frame clock has no pins, so it leaves PIO2's GPIO window at the link's (GPIO16-47), and the two drivers start in
  either order.
- **The devices**: the board's hub, and behind it boot-protocol keyboards and mice at low or full speed, hot plugged.
  A kernel thread at low real-time priority polls each on its interval in phase with the frames, reads one hub port's
  status a tick, and enumerates again on a change. Not the kernel's USB core, and no other class.
- **Input**: each keyboard or mouse is an input device while it is attached, `/dev/input/event*` through evdev. A
  keyboard reports Linux key codes from its HID usages, and repeats from the driver's own typematic (400 ms, then
  every 40 ms; `EVIOCSREP` sets it). A reply that arrives corrupt stops a repeat until the next key press. A mouse
  reports X, Y, the wheel and five buttons. At a detach the input core releases whatever was held.
- **Counters**: `debugfs` `fruitjam_usb/stats`: attaches, reports, repeats and the hub's status reads; per port its
  address, protocol, polls, reports, NAKs, errors, missed slots, and a keyboard's presses and releases. The console's
  side is `debugfs` `fjcon_keys/`: `presses` (keys other than modifiers), `typed` (the bytes they made) and `dropped`
  (bytes with no tty open yet), so one typing session can be counted at each end.
- **Typing with no one at the board**: `rp2350-input-dev` (only) has a virtual keyboard, `CONFIG_INPUT_UINPUT`, and
  the userland's `typekeys TEXT` types on it, through the input core and the console's handler like a USB keyboard.
- **Tests**: `tools/tests/test_fruitjam_usb.py` builds the pure-C parts on the host (the wire engine and its
  receiver model, the descriptor walker, the hub requests, the keyboard state and the scheduling, the key codes with
  the console's keymap) under ASan and UBSan, and at -O2.

### Checked 2026-11-26

- **Builds:** both identities build byte for byte from two fresh trees:
  - `rp2350-input` `369c3e1e`, 2,465,148 bytes, 43,088 more than `rp2350-display`;
  - `rp2350-input-dev` `2b3b6d38`.

  2026-11-27, with the counters and the dev build's virtual keyboard: `rp2350-input` `658f730b` (2,465,228 bytes)
  and `rp2350-input-dev` `c4073d37` (2,473,760 bytes), each from two fresh trees.

  They have `rp2350-wifi`'s 23 warnings and none of their own, and the other seven identities keep their hashes.
- **On the Fruit Jam:** `rp2350-input-dev` ran against `rp2350-display-dev`, with the same stub (its bootargs plus
  `console=ttyFJ0`), and a keyboard and a mouse on the board's USB-A ports.
  - The hub, the mouse (port 1) and the keyboard (port 2) enumerated in the first 1.7 s of boot, each an input
    device, `/dev/input/event0` and `event1`, and the console's handler took the keyboard.
  - A line typed on the keyboard was read from `/dev/ttyFJ0` and echoed on the screen. The keyboard's event device
    gave well-formed records, a press, a release and their syncs. The mouse's reports counted up as it moved.
  - Over 16 minutes of polling both ports every 10 ms: no corrupt or silent replies, no detaches.
  - The display, over 11,421 frames with both ports polled: no FIFO underruns, and the frames' cycle sum within the
    idle noise.
  - The C6 link started beside the frame clock on PIO2, with no error. No BUG, and the crash path still reached
    BOOTSEL in 28-29 s. MemFree was 48 KiB lower than the before kernel's.
  - The before kernel had no USB host and no `/dev/input`.
- **The screen's shell, typed by `typekeys`, 2026-11-27, no one at the board:** two lines typed (Enter, then
  `echo hello > /tmp/screen` and Enter) gave 26 presses and 26 bytes at the console, none dropped, the file held
  `hello`, and the screen showed the issue, the prompt and the command. The USB keyboard's press count stayed 0.
- **Not yet checked:** a count compared at the wire and the console over one session typed on a USB keyboard; in one
  run a typed line did not reach the tty within ten minutes, and whether it was typed in that time is not known.
