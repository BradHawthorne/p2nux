# The boot

The RP2350's boot ROM starts the boot stub (`boot/stub`) from flash. The stub brings up the board, leaves it in the
state below and jumps to the kernel, which runs in place from flash. This page is the handoff contract: what the
layer-1 kernel relies on the stub leaving behind, and what it does not.

Every item is a hypothesis until a board gate checks it. The gates are the stub's steps (step 2 first light, step 3
the boot, step 4 the dev build, step 5 the slots, step 6 the stub committed with the one Image change that goes with
it), plus these checks on a layer-1 boot:

| Check | Passes when |
| --- | --- |
| shell | layer 1 boots to a shell, its `Kernel command line:` matching the DTS's bootargs, and `ls /dev` and `ls /proc` list in full (a prompt alone passed with the usercopy BUG that layer 03 fixes, [layers.md](layers.md)) |
| timer | no `expected running, unlocked 1 MHz reference timer` message, and `sleep 10` matches the wall clock, idle too |
| console | earlycon's banner arrives at 3 Mbaud before the PL011 probe, and ttyAMA0 stays clean after it |
| watchdog | `reboot` comes back through the stub; `echo c > /proc/sysrq-trigger` resets about 30 s later (the kernel pets the watchdog for 22 s after a panic, then its 8 s run out) |
| dump | from step 3 on, the stub's dump at the jump (below) shows the value |

Step 3, 2026-11-21: the stub's pico-sdk build booted the `rp2350-faults` Image (`994a2f88`, Linux 7.3.5) on the
Fruit Jam, with the lab bench's userland in the userland slot. The shell check passed (`/dev` and `/proc` in full,
the command line the DTS's, no warning, error or BUG in the log), and after SysRq-c the dev build's watchdog path
reached BOOTSEL in 28 s. The timer, console and dump checks were not run. The build, pico-sdk 2.1.1
(`bddd20f928ce`, TinyUSB `86ad6e56c170`) with the Arm GNU Toolchain 14.2.Rel1, gives the same bytes from two build
directories and from two checkouts, with the build date pinned: pico-sdk's binary information records `__DATE__`
otherwise, and a build on another day differs in that one byte (2026-11-23: `8104ac38` unpinned, `ba2c6bf5` and
`b443191f` again with `P2NUX_BUILD_DATE`):

```bash
PICO_SDK_PATH=$B/sdk/pico-sdk PICO_TOOLCHAIN_PATH=$B/sdk/arm-gcc cmake -S boot/stub -B $B/stub/dev -G Ninja \
    -DP2NUX_FAULT_CAPTURE=ON -DP2NUX_WATCHDOG_BOOTSEL=ON \
    '-DP2NUX_BUILD_DATE=Nov 21 2026'    # dev b443191f (52,776 bytes); WATCHDOG_BOOTSEL=OFF: prod ba2c6bf5 (52,704)
ninja -C $B/stub/dev                                        # $B/stub/dev/p2nux_m0_stub.bin
```

Step 2's bench is `tools/firstlight.py`: it runs first light from SRAM, times the touch back to BOOTSEL, checks
that first light's USB serial is the boot ROM's (by sha256, never printed), and runs the per-SETUP gap trial
(`touchloop N`, `gap MS`; 3/3 rounds and a 200 ms gap on 2026-11-11).

The bench host is Linux. `firstlight.py` finds the board in sysfs (`/sys/bus/usb/devices`, `/sys/class/tty`), opens
its ACM port through termios, reads the host's kernel log with `journalctl -k` (systemd, and a user who may read it,
in group adm or systemd-journal), and loads first light with picotool. The user needs read and write access to the
board's USB devices (2e8a:000f in BOOTSEL, 2e8a:0009 first light), as a udev rule gives it, and ModemManager kept off
their ACM ports, which it would probe. picotool is `$PICOTOOL`, else
`$P2NUX_BUILD/sdk/picotool-install/picotool/picotool`. The bench's is picotool 2.1.1 (`de8ae5ac334e`) built
against pico-sdk 2.1.1 (`bddd20f928ce`), with cmake and libusb-1.0-0-dev on the host; these lines are read back from
its checkouts and CMake cache, not replayed on a clean host:

```bash
B=${P2NUX_BUILD:-~/p2linux-build}
git clone --depth 1 -b 2.1.1 https://github.com/raspberrypi/pico-sdk $B/sdk/pico-sdk
git clone --depth 1 -b 2.1.1 https://github.com/raspberrypi/picotool $B/sdk/picotool
PICO_SDK_PATH=$B/sdk/pico-sdk cmake -S $B/sdk/picotool -B $B/sdk/build-picotool \
    -DCMAKE_INSTALL_PREFIX=$B/sdk/picotool-install
cmake --build $B/sdk/build-picotool && cmake --install $B/sdk/build-picotool
```

Each checkout's `git rev-parse HEAD` must begin with the commit above before the build. The stub's
register header is tested against the datasheet's text, `pdftotext -layout` of the pinned PDF in
`$P2NUX_BUILD/sources` (poppler-utils; 24.02.0 regenerates the pinned text exactly, and another version may not:
the test then fails the text's pin, and says so).

Kernel paths are those of a layer-1 tree ([kernel.md](kernel.md): `create`, or `create --upto 05-rp2350-udc`);
MACH is `arch/arm/mach-fruitjam`, the DTS `arch/arm/boot/dts/fruitjam-minimal.dts`, and the config
`kernel/identities/rp2350-layer1.config`. The registers are those of the RP2350 datasheet build that
[boot/stub/rp2350-datasheet.pin.json](../boot/stub/rp2350-datasheet.pin.json) pins.

## The jump

| State | Why | Gate |
| --- | --- | --- |
| pc = 0x10100005: `stext` at `CONFIG_XIP_PHYS_ADDR` 0x10100004, Thumb | `head-nommu.S` runs in place from flash | shell |
| r2 = the DTB's address; r0 and r1 are not read | the boot SVC's handler reloads r0-r3 from its frame (`proc-v7m.S:148`), and `head-common.S` stores r2 unchecked; r0 and r1 are overwritten before the SVC (`proc-v7m.S:113, 131`) | shell |
| Thread mode, privileged, on MSP, no exception active | the head writes the SCB; the boot `svc #0` reads its frame from MSP | shell, dump |
| Secure | layer 1 is all Secure; UART0, for one, defaults to Secure access only (datasheet Table 985). No dumped register shows the security state | shell |
| FAULTMASK = 0, BASEPRI = 0; PRIMASK either | the boot SVC at priority 0x80 must be taken (`proc-v7m.S:136-139`) | shell, dump |
| MSPLIM = 0 (at most 0x11008000), which the stub writes; PSPLIM = 0 | the kernel runs on its init stack at 0x11009ff8 before it sets a limit. It never sets PSPLIM, so the stub's value applies to every program | shell, dump |
| nothing both enabled and pending: every NVIC line disabled (ICER) and cleared (ICPR), SysTick off, ICSR.PENDSVSET = PENDSTSET = 0, NMI_MASK0/1 = 0, no fault pending | from the jump an exception would take the stub's table, and from `proc-v7m.S:115` the kernel's, which holds only the SVC's entry until `.data` is copied; the kernel unmasks for the boot SVC (`proc-v7m.S:137`). The NVIC driver disables every line but clears no pending bit, so a line left pending fires once when its driver enables it. Nothing in layer 1 starts SysTick, whose vector is `__invalid_entry` | shell, dump |
| SAU off (ENABLE = 0, ALLNS = 0), NVIC_ITNS0/1 = 0, AIRCR.BFHFNMINS = 0: their reset values, which the stub writes again; AIRCR.PRIGROUP at most 6 (the stub writes 0) | layer 1 is all Secure, and a line targeted Non-secure would vector through an unset Non-secure table; an IRQ must preempt the kernel running in its SVC handler, or the tick never comes | timer, dump |
| MPU off | `CONFIG_ARM_MPU` is not set | dump |
| CCR.UNALIGN_TRP = 0, SCR.SLEEPDEEP = SCR.SLEEPONEXIT = 0, SHCSR nothing active or pending | the kernel keeps their other bits and idles on `wfi`. Its C is built with `-mno-unaligned-access` (`arch/arm/Makefile:34`), but `get_user` and `put_user` read and write through a program's pointer with a plain LDR or STR (`asm/uaccess.h`), and programs make unaligned accesses of their own. UNALIGN_TRP = 1 makes each one a UsageFault (datasheet 3.7.4.3.2), which layer 1 does not handle (`entry-v7m.S:184`) | shell, timer, dump |

The kernel does not rely on these; the stub sets them for their own sake:

- **CPACR**: CP0 (the GPIO coprocessor), CP4 (the Secure double-precision coprocessor) and CP10/CP11 (the FPU) stay
  off, their reset values (datasheet 3.6). Layer 1 is soft-float (`-msoft-float`, no `CONFIG_VFP`) and never
  touches CPACR. The SDK turns all three on today. With them off, a program's instruction for one of them is a NOCP
  UsageFault (datasheet 3.7.4.8.1). Layer 1 has no handler for it: the UsageFault vector is `__invalid_entry`
  (`entry-v7m.S:184`), which prints `Unhandled exception` and spins with interrupts masked until the watchdog resets
  the board. A later layer handles a program's faults as signals. With them on, as today, a program's FP instructions
  run, but the kernel saves no FP registers, so programs share them. Measured on the board 2026-11-11 under the
  reference stub (CPACR 0x00f0c303 at the kernel's first machine hook): a program's `vmov` to and from `s0`, its
  `mrc p0` GPIO read and its `mcr p0` GPIO write all ran. The kernel is to clear CPACR itself at boot, since it
  manages no coprocessor's state; the item then leaves this list.
- **CPACR.CP0**: with it off, user code cannot use the GPIO coprocessor. It still reaches the same SIO GPIO
  registers by load and store. Neither path passes ACCESSCTRL for Secure code: with the MPU off, unprivileged code
  reaches every region but the PPB (datasheet 3.7.4.3), the SIO has no ACCESSCTRL row (10.6.2.3), and GPIO_NSMASK
  filters only Non-secure accesses (3.6.1).
- **CPACR.CP7**, the redundancy coprocessor, stays as the ROM leaves it. The ROM's reboot works with it so: step 2's
  first light, run from SRAM, rebooted to BOOTSEL and to flash through it (2026-11-02). From flash, step 3 checks.
  Layer 1 calls none of the ROM's functions: MACH/rp2350.c calls the ROM's reboot only under
  `CONFIG_FRUITJAM_DEV`, which the production identities leave off, so their `reboot bootsel` is a plain watchdog
  restart, as `reboot` is; in `rp2350-wifi-dev` it is the ROM's BOOTSEL reboot (1 s to BOOTSEL, 2026-11-22).
- **CONTROL.FPCA = 0, FPCCR.LSPACT = 0**: the owned stub uses no FP. FPCA set makes the boot SVC stack an extended
  frame; layer 04 sets FType in `exc_ret` (`proc-v7m.S:141-147`), so the kernel returns through basic frames either
  way, and `msr control` then clears FPCA (`proc-v7m.S:154`). LSPACT set means a lazy FP save is pending into a frame
  at FPCAR (datasheet Tables 264, 265). A shell boot checks neither. The dump reads both, with FPCCR whole: today's
  stub found FPCA set at the jump, though Table 264 gives ASPEN a reset value of 0.
- **ACTLR.EXTEXCLALL** stays at its reset value 0. The layer-1 kernel does not rely on it: it has no exclusives
  (layer 04's `ARCH_NO_EXCLUSIVE_MONITOR`; the Image's text holds no LDREX or STREX). A program's exclusives on
  PSRAM do rely on it, and so will the kernel once layer 04 drops that workaround; the item then moves to the jump
  table. The SDK sets it to 1 (pico-sdk `hardware_sync_spin_lock/sync_spin_lock.c`). By the SDK's own comment, that
  sends every exclusive load and store to the global monitor, and exclusives in PSRAM need it clear. The datasheet
  names the bit "External Exclusives Allowed with no MPU" (Table 194). The bus supports exclusives only in SRAM:
  elsewhere every exclusive fails and "load/store exclusive loops run forever" (datasheet 2.1.6.2). That matches the
  LDREX/STREX loop in PSRAM that never ends, for which layer 04 adds `ARCH_NO_EXCLUSIVE_MONITOR` and
  interrupt-masked atomics, bitops and cmpxchg. At 0 with the MPU off, the core's own local monitor (3.7.4.4)
  should serve PSRAM, and one core needs no more. Measured on the board 2026-11-11, 1000 LDREX/STREX increments of
  a PSRAM word each: with EXTEXCLALL = 1, as the reference stub leaves it, none completed, in the kernel, in a
  program's static data or on its stack; with the kernel's write of 0 to the bit, all 1000 completed in each. Layer
  04 drops the workaround, and the kernel clears the bit itself before its first atomic instead of relying on the
  loader.

## Memory

| State | Why | Gate |
| --- | --- | --- |
| the DTB: a valid header, 8-byte aligned, in writable memory, outside [0x11008000, `_end`); 0x11004000 today, which leaves it 16 KiB | libfdt checks alignment; the kernel reserves the blob by its header's `totalsize` and NOPs `rng-seed` in place; `.data` and `.bss` are written before `setup_arch` reads the DTB. A DTB that fails libfdt's header check (misaligned, or its header overwritten) is a silent hang before earlycon (`atags.h:8-14`); one overwritten past its header passes the check and is read corrupt. One in read-only flash boots, but keeps its `rng-seed`: XIP turns the NOP's write into a read | shell |
| `/memory` no larger than the PSRAM fitted (today the DTS's fixed 8 MiB, and the stub holds a board with less; the owned stub writes the size it measured into `/memory`'s `reg`) | it is all the kernel's RAM | shell, the stub's measured size against the total of the kernel's `Memory:` line |
| `/chosen` `rng-seed`: 32 bytes from the TRNG, condensed by the SHA-256 block, or no property at all | the kernel credits the seed and NOPs it in place; layer 1 has no RP2350 hwrng driver, so without a seed it has no early entropy | `random: crng init done` among the first lines of the log |
| QMI window 1 reads and writes the PSRAM from the first instruction: GPIO47 on `xip_ss_n_1`, its pad's ISO cleared, the part in QPI, M1_TIMING/RFMT/RCMD/WFMT/WCMD at 324 MHz, direct mode off, XIP CTRL.WRITABLE_M1 set, ATRANS4-7 identity | the boot SVC's frame and its vector land in PSRAM before `.data` is copied | shell, `memtest=` |
| QMI window 0 reads the flash for the whole uptime: ATRANS0-3 identity, their reset value (booted from a partition, the ROM maps them to it, datasheet 5.1.19; the flash holds none); M0_TIMING as the ROM leaves it, safe at 324 MHz (today SCK 108 MHz, divisor 3) | the kernel's text and the romfs (0x10900004) are read in place | shell, a romfs read against the build's hashes, dump |
| no XIP cache line pinned; the DTB written through the cached window | the kernel reads PSRAM only through the cached window and has no DMA, so it needs no cache maintenance from the stub. A check of the DTB through the uncached alias, as today's stub makes, needs a clean first, and with it the workaround for erratum RP2350-E11 (a set/way clean retags dirty lines) | shell |
| SRAM 0x2007bc00-0x2007bfff untouched, and SRAM4-7, the four banks it is striped over, not powered down (SYSCFG MEMPOWERDOWN = 0). A powered-down bank keeps its contents but must not be accessed | it is the previous boot's pstore `console-ramoops-0`; layer 1 uses no other SRAM | after a forced panic, `mount -t pstore` reads it, on a build that boots the Image again: the ROM's way into BOOTSEL erases SRAM0-9 (datasheet Table 462) |

What the kernel takes from the DTB: the root's cells, `model` and `compatible` (the machine), `/memory`, `/chosen`
bootargs (the only command line: `CONFIG_CMDLINE` is empty), the nvic, timer0, uartclk, sysclk, serial0, serial1,
usbd and userland nodes, the ramoops reservation, and `rng-seed` when present (credited, then NOPed). It takes
nothing else. `stdout-path` names `serial0`, which resolves to nothing: the DTS has no `/aliases`, and the bootargs
name the consoles. The systick, hstx, sdma, trng and rtc nodes have no layer-1 driver, and the DTS comments that
name drivers for them, or a fault record, are stale.

## Clocks, timer and resets

| State | Why | Gate |
| --- | --- | --- |
| clk_ref = the 12 MHz crystal, undivided (CLK_REF_SELECTED = BIT(2), CLK_REF_DIV = 0x10000) | the timer driver checks both values | timer |
| clk_sys = clk_peri = 324 MHz from PLL_SYS, the regulator at 1.30 V first | the DTS's fixed `/sysclk` (every udelay, if the kernel finds the DWT cycle counter running) and `/uartclk` (every PL011 divisor) | console; no check times udelay |
| clk_usb = 48 MHz from PLL_USB, divider 1; the USB DPRAM powered (SYSCFG MEMPOWERDOWN.USB = 0) | the UDC sets only ENABLE, and zeroes and uses the DPRAM | the host enumerates the g_serial gadget (ttyGS0 on the board) |
| the TICKS generators of TIMER0 and the watchdog running, CYCLES = 12: one tick a microsecond | TIMER0 counts microseconds; the kernel's watchdog loads 8000000 for 8 s and never starts its generator | timer, watchdog |
| TIMER0: SOURCE tick, PAUSE 0, LOCKED 0 | the timer driver checks them. It takes alarm 0 in any state: it disarms the alarm and clears its interrupt first. Alarms 1-3 do not matter: their NVIC lines stay disabled | timer, dump |
| CLOCKS WAKE_EN0/1 and SLEEP_EN0/1 as at reset, every clock enabled | core 1 sleeps in the ROM (datasheet 5.3), so the idle `wfi` puts the chip in its sleep state, where the clock gates follow SLEEP_EN0/1 (6.5.2); awake, they follow WAKE_EN0/1. The kernel writes neither | timer, dump |
| the ring oscillator enabled | a watchdog reset resets the clocks, which come back on ROSC (7.4.1). Whether it spares ROSC and XOSC is open: the kernel's mask also sets PROC_COLD, which Table 522 equates with the full PSM sequence, and that sequence restarts ROSC. ROSC left running serves either way | watchdog |
| out of reset: IO_BANK0, PADS_BANK0, UART0, UART1, TIMER0, PLL_SYS, PLL_USB, IO_QSPI, PADS_QSPI | the AMBA bus reads each PL011's ID when it adds the device, and defers forever if the read fails; the others carry the pins, the timer, the clocks and the XIP windows | console, `/proc/tty/driver/ttyAMA` lists both ports, dump |
| the DMA in reset, so that no channel is busy; TRNG and SHA256 back in reset, for their own sake | no bus master may write memory behind the kernel, and the dump shows the DMA's reset, not its channels. No layer-1 driver uses the three. Today the DMA stays out of reset and unused (the SDK unresets every block after the clocks); the stub returns TRNG and SHA256 to reset (`boot_seed.c`) | dump |

USBCTRL's state does not matter to layer 1: the UDC pulses its reset itself. The owned stub hands USBCTRL over
freshly reset, as it drops its own USB device, so that the UDC can give up its write to RESETS; when it does, that
state joins this table. PIO1's state machine 0 may keep driving the LEDs: it uses no DMA and no interrupt.

## Pins and console

| State | Why | Gate |
| --- | --- | --- |
| GPIO44 UART0 TX, GPIO45 UART0 RX: FUNCSEL 2, pads IE 1, OD 0, ISO cleared | layer 1 has no pinctrl: this mux lasts the uptime | console |
| UART0 at 3 Mbaud from 324 MHz: IBRD 6, FBRD 48, then LCR_H 8N1 with the FIFOs off | earlycon sets CR (keeping only RTS and DTR) and writes DR. It never writes IBRD, FBRD or LCR_H, so the divisor and frame must be in place; LCR_H's write latches the divisor | console |

**UART1** on GPIO8 (TX) and GPIO9 (RX) reaches the ESP32-C6's recovery UART, but nothing muxes those pins today.
The DTS comment says machine init does; it does not. ttyAMA1 probes with its pins unconnected. The stub leaves them:
a pin-control driver for the RP2350's pins muxes them from UART1's `pinctrl-0` in the device tree (the owner's
decision, 2026-11-02), its own layer after layer 1. Its gate: ttyAMA1 reaches the C6 (the C6 ROM's handshake, or a
scope on GPIO8).

## The watchdog

| State | Why | Gate |
| --- | --- | --- |
| disabled at the jump, or armed long enough to reach `late_initcall` | the kernel cannot pet it before `rp2350_watchdog_init` | watchdog |
| PSM WDSEL's ROSC and XOSC bits (3:2) clear | the kernel ORs its mask in and never clears a bit. Its mask also sets PROC_COLD and OTP (bits 1:0), ahead of the oscillators, so whether bits 3:2 change the reset is open (see the ring oscillator row) | watchdog, dump |
| scratch4-7 not holding a watchdog boot vector (datasheet 5.2.4: scratch4 0xb007c0d3, and scratch5 its entry XORed with 0x4ff83f2d) | a watchdog reset before `late_initcall` would take it: a jump to its entry, or a one-shot BOOTSEL, RAM_IMAGE or FLASH_UPDATE boot. The ROM zeroes scratch4 when it takes one, so only the stub can leave one; from `late_initcall` the kernel's marker overwrites scratch4 | watchdog |

Every reset the kernel starts leaves the PSRAM powered and in QPI mode: the stub brings it up from there as well as
from power-on, which the `reboot` and panic checks exercise.

The dev build tells a watchdog timeout from a restart. Today it uses REASON together with the kernel's marker in
scratch4 (MACH/rp2350.c), and it must: today's stub answers `picotool reboot -f` with the SDK's `watchdog_reboot`,
which runs the same watchdog countdown as a timeout, so REASON alone would read it as one. The ROM's reboot, after a
UF2 download or a `picotool reboot` from BOOTSEL, also restarts through the watchdog after a delay (datasheet
5.4.8.24, 5.6.4.10); the datasheet does not say which REASON bit that leaves. Step 4 measures REASON after each kind
of reset (kernel restart, timeout, ROM reboot, UF2 download), and the boot type the ROM records (`get_sys_info`,
BOOT_INFO). It then keeps the marker, replaces it with the ROM's record, or, if REASON alone tells the four apart,
drops the marker.

## Access control and core 1

| State | Why | Gate |
| --- | --- | --- |
| ACCESSCTRL as at reset: LOCK = 0x4 (CORE0 and CORE1 clear) | the kernel closes the peripheral rows to unprivileged code, forces core 1 Non-secure, then locks ACCESSCTRL (MACH/rp2350.c). Once locked, ACCESSCTRL ignores that master's writes (datasheet Table 945), and the kernel only warns | the boot's `access control:` line reads `lock 0x4 at boot, 0xf now`, with no `locked at boot` warning; dump |
| core 1 parked in the ROM, never launched | layer 1 is uniprocessor. Nothing confines core 1 before `init_machine`; from then on it is Non-secure, which closes every peripheral to it but SYSINFO, while the ROM, XIP and SRAM stay open to it (datasheet 10.6.2.1) | none on the board: no register shows core 1 parked (SIO FIFO_ST, in the dump, shows only mailbox traffic); the stub holds no launch |

Step 6 moves the closing and the lock into the stub, with the kernel's half in the same change: the security
configuration then comes from the boot firmware, and the kernel only reads it.

## Not relied on

Layer 1 does not depend on any of these. The owned stub leaves the first three out, and keeps the last two for their
own sake:

- the slots' measurements and the boot timeline in the DTB: no layer-1 code reads them, and the DTS comments that
  say otherwise are stale;
- the initrd properties: `CONFIG_BLK_DEV_INITRD` is off, and the root is the romfs MTD;
- the PSRAM size at 0x11000104: the kernel reads it into a variable nothing reads (MACH/fruitjam.c). The owned stub
  does not write it, and step 6 removes the read;
- dropping the USB pull-up 150 ms before the jump. This is a courtesy to the host, which sees the stub's device
  leave. Today it costs a write and the 150 ms wait. The UDC's reset at probe drops the pull-up anyway, and the UDC
  raises it again only when its gadget binds;
- the flash's continuous read. It drops the command from every read that misses the XIP cache in the flash: the
  kernel's text and read-only data, and the romfs with the programs' text in it. The stub keeps it for that.

## The dump

From step 3 on, the stub logs these registers at the jump, one line each, so that one boot checks every row whose
gate is dump:

- the core: CONTROL, IPSR, PRIMASK, FAULTMASK, BASEPRI, MSPLIM, PSPLIM; ACTLR, CPACR, NSACR, AIRCR, SCR, CCR, SHCSR,
  ICSR, SysTick's CSR, NVIC ISER0/1, ISPR0/1, IABR0/1 and ITNS0/1, SAU_CTRL and SAU_TYPE, MPU_CTRL, FPCCR, and EPPB
  NMI_MASK0/1 and SLEEPCTRL;
- the system: RESETS RESET and RESET_DONE, TICKS (TIMER0 and the watchdog), TIMER0 SOURCE, PAUSE and LOCKED,
  WATCHDOG CTRL, PSM WDSEL and DONE, ACCESSCTRL LOCK, ROSC CTRL and STATUS, XOSC STATUS, CLOCKS WAKE_EN0/1 and
  SLEEP_EN0/1, SYSCFG MEMPOWERDOWN and SIO FIFO_ST;
- memory: QMI M0_TIMING, M0_RFMT, M0_RCMD, M1_TIMING, M1_RFMT and ATRANS0-7, and XIP CTRL.

## The stub's registers

[boot/stub/rp2350.h](../boot/stub/rp2350.h) is the owned stub's register header: every memory-mapped register its
steps 2 to 5 and the dump use, and no other. Today's stub does not include it. Each register names its datasheet
table and the step whose board measurement settles it.

`tools/tests/test_rp2350_regs.py` parses the pinned datasheet's text and checks every define in the header against
it: a register's offset under the register's own heading, and the table it cites; a base in the address map and in
its chapter; a field and its values in its register's description, and in every register of a run; the aliases,
strides, a write password, the boot ROM's entries and the USB DPRAM's layout where their sections give them. It does
not read the register lists, which give each offset again. The check is shown to fail: changing any define's value
or table makes it refuse the define. Without the text, it is skipped.

The pin records the digest and size of the PDF and of its text, and the test refuses any other text, or PDF when it
is kept. A new datasheet build therefore fails the pin; the pin then moves to it, and the header is checked against
the new text in the same change.

Values the datasheet does not give stay out of the header, in the code that uses them, with their sources:

- the boot ROM's lookup flag for Secure Arm code, RT_FLAG_FUNC_ARM_SEC (0x0004). The datasheet names it in its
  example (5.4.1) but gives no value. MACH/rp2350.c passes the same value in its `reboot bootsel`, which only a
  `CONFIG_FRUITJAM_DEV` build compiles. The production identities leave it off, so their `reboot bootsel` is a plain
  restart.
  Step 2's first light found the ROM's reboot with it, and the reboot ran (2026-11-02);
- the Armv8-M architecture's own facts (exception numbers, VTOR's alignment): the Armv8-M Architecture Reference
  Manual;
- the parts' own facts: the PSRAM's commands and timings (`psram_qmi.h`, from the AP Memory APS6404L datasheet) and
  the LEDs' timings (`neo_ws2812_instr.h`, from the WS2812B and SK6812MINI datasheets);
- USB's: the descriptors' values, from Linux's uapi headers (`usb_desc.c`).
