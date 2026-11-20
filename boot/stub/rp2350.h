/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_RP2350_H
#define P2NUX_RP2350_H

#include <stdint.h>

/*
 * The RP2350's registers the boot stub uses, and no others. Each value is the datasheet's (build 80d627281ed5, which
 * rp2350-datasheet.pin.json pins), cited by section, and each register and DPRAM location also by its table; each
 * register names the stub's step whose board measurement settles it: until then it is a hypothesis.
 * tools/tests/test_rp2350_regs.py checks every value defined here against the datasheet's own text; the four helpers
 * hold no datasheet fact.
 *
 * The form is Linux's: BLOCK_BASE is a block's address, by the address map's name (2.2), or its chapter's where the
 * map has none; BLOCK_REG is a register's offset in the block, BLOCK_REG_FIELD a BIT() or GENMASK() in the register,
 * and BLOCK_REG_FIELD_VALUE a value for FIELD_PREP(). BLOCK is the datasheet's name for the block's registers, and a
 * block's comment names its base where it is not BLOCK_BASE. A block the datasheet describes once for several
 * instances (PLL, TIMER, UART, PIO) is named once here, and its instances by their bases. A field shared by a run of
 * numbered registers, as FUNCSEL is by every GPIOn_CTRL, is named once without the number. The registers step 3
 * only reads, but for the TRNG's RNG_ISR and EHR_DATA0-5 and the SHA-256 block's SUM0-7, are those of the handoff
 * dump, which gates the handoff contract (docs/boot.md).
 */

#define BIT(n)			(1u << (n))
#define GENMASK(h, l)		((~0u << (l)) & (~0u >> (31 - (h))))
#define FIELD_PREP(mask, val)	(((uint32_t)(val) << __builtin_ctz(mask)) & (mask))
#define FIELD_GET(mask, reg)	(((uint32_t)(reg) & (mask)) >> __builtin_ctz(mask))

static inline uint32_t readl(uintptr_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void writel(uint32_t val, uintptr_t addr)
{
	*(volatile uint32_t *)addr = val;
}

/*
 * A peripheral's registers answer at three more offsets, where a write XORs, sets or clears in place the bits it
 * carries (2.1.3). Not the SIO's, nor the Cortex-M33's own registers on the PPB (2.1.3), nor the USB DPRAM's
 * (12.7.3.7): those take readl() and writel() only.
 */
#define REG_ALIAS_XOR		0x1000
#define REG_ALIAS_SET		0x2000
#define REG_ALIAS_CLR		0x3000

static inline void reg_set(uintptr_t addr, uint32_t bits)
{
	writel(bits, addr + REG_ALIAS_SET);
}

static inline void reg_clr(uintptr_t addr, uint32_t bits)
{
	writel(bits, addr + REG_ALIAS_CLR);
}

/* The address map (2.2), and the bases the chapters give where the map has none. */
#define SYSCFG_BASE		0x40008000
#define CLOCKS_BASE		0x40010000
#define PSM_BASE		0x40018000
#define RESETS_BASE		0x40020000
#define IO_BANK0_BASE		0x40028000
#define PADS_BANK0_BASE		0x40038000
#define XOSC_BASE		0x40048000
#define PLL_SYS_BASE		0x40050000
#define PLL_USB_BASE		0x40058000
#define ACCESSCTRL_BASE		0x40060000
#define UART0_BASE		0x40070000
#define TIMER0_BASE		0x400b0000
#define XIP_CTRL_BASE		0x400c8000
#define XIP_QMI_BASE		0x400d0000
#define WATCHDOG_BASE		0x400d8000
#define ROSC_BASE		0x400e8000
#define TRNG_BASE		0x400f0000
#define SHA256_BASE		0x400f8000
#define POWMAN_BASE		0x40100000
#define TICKS_BASE		0x40108000
#define OTP_DATA_BASE		0x40130000
#define DMA_BASE		0x50000000
#define USBCTRL_DPRAM_BASE	0x50100000
#define USBCTRL_REGS_BASE	0x50110000
#define PIO1_BASE		0x50300000
#define XIP_AUX_BASE		0x50500000
#define SIO_BASE		0xd0000000
#define PPB_BASE		0xe0000000
#define EPPB_BASE		0xe0080000

/*
 * The SIO (3.1.11): FIFO_ST, core 0's view of the two mailboxes between the cores (3.1.5). A completed launch (5.3)
 * leaves it at its reset value, as a parked core 1 does: it shows whether the mailboxes hold data and whether either
 * was misused, not that core 1 is parked.
 */
#define SIO_FIFO_ST		0x050	/* Table 37, step 3 */

/*
 * The Cortex-M33's own registers on the PPB (3.7.5), at PPB_BASE. The NVIC's are arrays of two banks, for IRQs 0-31
 * and 32-51. The fault registers are read by the stub's own fault line.
 */
#define M33_ACTLR		0xe008	/* Table 194, step 3 */
#define M33_ACTLR_EXTEXCLALL		BIT(29)
#define M33_SYST_CSR		0xe010	/* Table 195, step 3 */
#define M33_SYST_CSR_COUNTFLAG		BIT(16)
#define M33_SYST_CSR_CLKSOURCE		BIT(2)
#define M33_SYST_CSR_ENABLE		BIT(0)
#define M33_SYST_RVR		0xe014	/* Table 196, step 2 */
#define M33_SYST_CVR		0xe018	/* Table 197, step 2 */
#define M33_NVIC_ISER0		0xe100	/* Table 199, step 3 */
#define M33_NVIC_ISER_STRIDE	4
#define M33_NVIC_ICER0		0xe180	/* Table 200, step 3 */
#define M33_NVIC_ICER_STRIDE	4
#define M33_NVIC_ISPR0		0xe200	/* Table 201, step 3 */
#define M33_NVIC_ISPR_STRIDE	4
#define M33_NVIC_ICPR0		0xe280	/* Table 202, step 3 */
#define M33_NVIC_ICPR_STRIDE	4
#define M33_NVIC_IABR0		0xe300	/* Table 203, step 3 */
#define M33_NVIC_IABR_STRIDE	4
#define M33_NVIC_ITNS0		0xe380	/* Table 204, step 3 */
#define M33_NVIC_ITNS_STRIDE	4
#define M33_ICSR		0xed04	/* Table 207, step 3 */
#define M33_ICSR_PENDSVSET		BIT(28)
#define M33_ICSR_PENDSVCLR		BIT(27)
#define M33_ICSR_PENDSTSET		BIT(26)
#define M33_ICSR_PENDSTCLR		BIT(25)
#define M33_VTOR		0xed08	/* Table 208, step 2 */
#define M33_AIRCR		0xed0c	/* Table 209, step 3 */
#define M33_AIRCR_VECTKEY		GENMASK(31, 16)
#define M33_AIRCR_VECTKEY_WRITE		0x05fa
#define M33_AIRCR_BFHFNMINS		BIT(13)
#define M33_AIRCR_PRIGROUP		GENMASK(10, 8)
#define M33_SCR			0xed10	/* Table 210, step 3 */
#define M33_CCR			0xed14	/* Table 211, step 3 */
#define M33_SHCSR		0xed24	/* Table 215, step 3 */
#define M33_CFSR		0xed28	/* Table 216, step 2 */
#define M33_HFSR		0xed2c	/* Table 217, step 2 */
#define M33_MMFAR		0xed34	/* Table 219, step 2 */
#define M33_BFAR		0xed38	/* Table 220, step 2 */
#define M33_CPACR		0xed88	/* Table 236, step 3 */
#define M33_CPACR_CP11			GENMASK(23, 22)
#define M33_CPACR_CP10			GENMASK(21, 20)
#define M33_CPACR_CP4			GENMASK(9, 8)
#define M33_CPACR_CP0			GENMASK(1, 0)
#define M33_NSACR		0xed8c	/* Table 237, step 3 */
#define M33_MPU_CTRL		0xed94	/* Table 239, step 3 */
#define M33_SAU_CTRL		0xedd0	/* Table 251, step 3 */
#define M33_SAU_TYPE		0xedd4	/* Table 252, step 3 */
#define M33_SFSR		0xede4	/* Table 256, step 2 */
#define M33_SFAR		0xede8	/* Table 257, step 2 */
#define M33_FPCCR		0xef34	/* Table 264, step 3 */

/* The RP2350's own registers beside the core's (3.7.5.1), at EPPB_BASE. */
#define M33_EPPB_NMI_MASK0	0x000	/* Table 369, step 3 */
#define M33_EPPB_NMI_MASK1	0x004	/* Table 370, step 3 */
#define M33_EPPB_SLEEPCTRL	0x008	/* Table 371, step 3 */

/*
 * The boot ROM (5.4): the 16-bit pointer to its lookup function at a fixed address (5.4.1), and the functions the
 * stub calls by their two-letter codes, with their flags. reboot() restarts through the watchdog (5.4.8.24);
 * get_sys_info()'s BOOT_INFO holds the type of the most recent boot (5.4.8.17).
 */
#define ROM_TABLE_LOOKUP_VAL			0x16
#define ROM_FUNC_REBOOT				0x4252
#define ROM_REBOOT_TYPE_NORMAL			0x0000
#define ROM_REBOOT_TYPE_BOOTSEL			0x0002
#define ROM_REBOOT_NO_RETURN_ON_SUCCESS		0x0100
#define ROM_REBOOT_DISABLE_MSD_INTERFACE	0x01
#define ROM_REBOOT_DISABLE_PICOBOOT_INTERFACE	0x02
#define ROM_FUNC_GET_SYS_INFO			0x5347
#define ROM_GET_SYS_INFO_BOOT_INFO		0x0040

/*
 * The core voltage regulator (6.3.2), in POWMAN (6.4). A write to these registers carries the password in its top
 * 16 bits, or is ignored. VREG takes writes only once VREG_CTRL's UNLOCK is set, which cannot be undone, and none
 * while UPDATE_IN_PROGRESS is set. 1.30 V is the highest VSEL allowed without DISABLE_VOLTAGE_LIMIT.
 */
#define POWMAN_PASSWORD		0x5afe0000
#define POWMAN_VREG_CTRL	0x004	/* Table 511, step 2 */
#define POWMAN_VREG_CTRL_UNLOCK		BIT(13)
#define POWMAN_VREG_STS		0x008	/* Table 512, step 2 */
#define POWMAN_VREG_STS_VOUT_OK		BIT(4)
#define POWMAN_VREG		0x00c	/* Table 513, step 2 */
#define POWMAN_VREG_UPDATE_IN_PROGRESS	BIT(15)
#define POWMAN_VREG_VSEL		GENMASK(8, 4)
#define POWMAN_VREG_VSEL_1_30V		0x0f

/* The power-on state machine (7.4): which blocks a watchdog reset resets, and which are up. */
#define PSM_WDSEL		0x008	/* Table 564, step 3 */
#define PSM_DONE		0x00c	/* Table 565, step 3 */

/*
 * Resets (7.5). A block leaves reset when its bit in RESET is cleared, and is ready when the same bit in RESET_DONE
 * is set (7.5.2): RESET_DONE's bits are RESET's.
 */
#define RESETS_RESET		0x000	/* Table 567, step 2 */
#define RESETS_RESET_USBCTRL		BIT(28)
#define RESETS_RESET_UART1		BIT(27)
#define RESETS_RESET_UART0		BIT(26)
#define RESETS_RESET_TRNG		BIT(25)
#define RESETS_RESET_TIMER0		BIT(23)
#define RESETS_RESET_SHA256		BIT(17)
#define RESETS_RESET_PLL_USB		BIT(15)
#define RESETS_RESET_PLL_SYS		BIT(14)
#define RESETS_RESET_PIO1		BIT(12)
#define RESETS_RESET_PADS_QSPI		BIT(10)
#define RESETS_RESET_PADS_BANK0		BIT(9)
#define RESETS_RESET_IO_QSPI		BIT(7)
#define RESETS_RESET_IO_BANK0		BIT(6)
#define RESETS_RESET_DMA		BIT(2)
#define RESETS_RESET_DONE	0x008	/* Table 569, step 2 */

/*
 * Clocks (8.1). A glitchless source is switched by SRC and is in use when its bit in SELECTED is set (8.1.3.2). The
 * frequency counter (8.1.4) measures a source against clk_ref, which must run from the XOSC or a stable external
 * clock of known frequency. FC0_REF_KHZ gives that frequency. Awake, each clock is gated by its WAKE_EN bit, and in
 * the chip's sleep by its SLEEP_EN bit (6.5.2).
 */
#define CLOCKS_CLK_REF_CTRL	0x030	/* Table 588, step 2 */
#define CLOCKS_CLK_REF_CTRL_SRC			GENMASK(1, 0)
#define CLOCKS_CLK_REF_CTRL_SRC_ROSC_CLKSRC_PH	0
#define CLOCKS_CLK_REF_CTRL_SRC_XOSC_CLKSRC	2
#define CLOCKS_CLK_REF_DIV	0x034	/* Table 589, step 2 */
#define CLOCKS_CLK_REF_DIV_INT			GENMASK(23, 16)
#define CLOCKS_CLK_REF_SELECTED	0x038	/* Table 590, step 2 */
#define CLOCKS_CLK_SYS_CTRL	0x03c	/* Table 591, step 2 */
#define CLOCKS_CLK_SYS_CTRL_AUXSRC		GENMASK(7, 5)
#define CLOCKS_CLK_SYS_CTRL_AUXSRC_CLKSRC_PLL_SYS	0
#define CLOCKS_CLK_SYS_CTRL_AUXSRC_CLKSRC_PLL_USB	1
#define CLOCKS_CLK_SYS_CTRL_SRC			BIT(0)
#define CLOCKS_CLK_SYS_CTRL_SRC_CLK_REF		0
#define CLOCKS_CLK_SYS_CTRL_SRC_CLKSRC_CLK_SYS_AUX	1
#define CLOCKS_CLK_SYS_DIV	0x040	/* Table 592, step 2 */
#define CLOCKS_CLK_SYS_DIV_INT			GENMASK(31, 16)
#define CLOCKS_CLK_SYS_SELECTED	0x044	/* Table 593, step 2 */
#define CLOCKS_CLK_PERI_CTRL	0x048	/* Table 594, step 3 */
#define CLOCKS_CLK_PERI_CTRL_ENABLED		BIT(28)
#define CLOCKS_CLK_PERI_CTRL_ENABLE		BIT(11)
#define CLOCKS_CLK_PERI_CTRL_AUXSRC		GENMASK(7, 5)
#define CLOCKS_CLK_PERI_CTRL_AUXSRC_CLK_SYS	0
#define CLOCKS_CLK_PERI_DIV	0x04c	/* Table 595, step 3 */
#define CLOCKS_CLK_PERI_DIV_INT			GENMASK(17, 16)
#define CLOCKS_CLK_USB_CTRL	0x060	/* Table 600, step 2 */
#define CLOCKS_CLK_USB_CTRL_ENABLED		BIT(28)
#define CLOCKS_CLK_USB_CTRL_ENABLE		BIT(11)
#define CLOCKS_CLK_USB_CTRL_AUXSRC		GENMASK(7, 5)
#define CLOCKS_CLK_USB_CTRL_AUXSRC_CLKSRC_PLL_USB	0
#define CLOCKS_CLK_USB_DIV	0x064	/* Table 601, step 2 */
#define CLOCKS_CLK_USB_DIV_INT			GENMASK(19, 16)
#define CLOCKS_FC0_REF_KHZ	0x08c	/* Table 611, step 2 */
#define CLOCKS_FC0_INTERVAL	0x09c	/* Table 615, step 2 */
#define CLOCKS_FC0_SRC		0x0a0	/* Table 616, step 2 */
#define CLOCKS_FC0_SRC_ROSC_CLKSRC		3
#define CLOCKS_FC0_SRC_XOSC_CLKSRC		5
#define CLOCKS_FC0_SRC_CLK_REF			8
#define CLOCKS_FC0_SRC_CLK_SYS			9
#define CLOCKS_FC0_SRC_CLK_PERI			10
#define CLOCKS_FC0_SRC_CLK_USB			11
#define CLOCKS_FC0_STATUS	0x0a4	/* Table 617, step 2 */
#define CLOCKS_FC0_STATUS_RUNNING		BIT(8)
#define CLOCKS_FC0_STATUS_DONE			BIT(4)
#define CLOCKS_FC0_RESULT	0x0a8	/* Table 618, step 2 */
#define CLOCKS_FC0_RESULT_KHZ			GENMASK(29, 5)
#define CLOCKS_FC0_RESULT_FRAC			GENMASK(4, 0)
#define CLOCKS_WAKE_EN0		0x0ac	/* Table 619, step 3 */
#define CLOCKS_WAKE_EN1		0x0b0	/* Table 620, step 3 */
#define CLOCKS_SLEEP_EN0	0x0b4	/* Table 621, step 3 */
#define CLOCKS_SLEEP_EN1	0x0b8	/* Table 622, step 3 */

/*
 * The crystal oscillator (8.2). ENABLE and FREQ_RANGE take only their 12-bit codes; STATUS's STABLE is set once the
 * startup delay has run out: DELAY units of 256 crystal cycles (8.2.4), four times that if STARTUP's X4 is set. X4's
 * reset value is undefined, and a write of DELAY alone clears it (Table 634).
 */
#define XOSC_CTRL		0x000	/* Table 631, step 2 */
#define XOSC_CTRL_ENABLE			GENMASK(23, 12)
#define XOSC_CTRL_ENABLE_ENABLE			0xfab
#define XOSC_CTRL_ENABLE_DISABLE		0xd1e
#define XOSC_CTRL_FREQ_RANGE			GENMASK(11, 0)
#define XOSC_CTRL_FREQ_RANGE_1_15MHZ		0xaa0
#define XOSC_STATUS		0x004	/* Table 632, step 2 */
#define XOSC_STATUS_STABLE			BIT(31)
#define XOSC_STATUS_ENABLED			BIT(12)
#define XOSC_STARTUP		0x00c	/* Table 634, step 2 */
#define XOSC_STARTUP_DELAY			GENMASK(13, 0)

/*
 * The ring oscillator (8.3). The stub enables it, keeping its range, before it puts clk_ref on it: whether the ROM
 * leaves it running after BOOTSEL is step 2's to see. After a watchdog reset the clocks restart with clk_ref on it
 * (7.4.1); whether the kernel's watchdog reset (PSM_WDSEL 0x01fffff3, PROC_COLD set) restarts it is open
 * (docs/boot.md).
 */
#define ROSC_CTRL		0x000	/* Table 638, step 2 */
#define ROSC_CTRL_ENABLE			GENMASK(23, 12)
#define ROSC_CTRL_ENABLE_ENABLE			0xfab
#define ROSC_STATUS		0x01c	/* Table 645, step 2 */
#define ROSC_STATUS_STABLE			BIT(31)

/* The tick generators (8.5): TIMER0's and the watchdog's count clk_ref cycles into microsecond ticks. */
#define TICKS_TIMER0_CTRL	0x018	/* Table 656, step 2 */
#define TICKS_TIMER0_CTRL_RUNNING		BIT(1)
#define TICKS_TIMER0_CTRL_ENABLE		BIT(0)
#define TICKS_TIMER0_CYCLES	0x01c	/* Table 657, step 2 */
#define TICKS_WATCHDOG_CTRL	0x030	/* Table 662, step 2 */
#define TICKS_WATCHDOG_CTRL_RUNNING		BIT(1)
#define TICKS_WATCHDOG_CTRL_ENABLE		BIT(0)
#define TICKS_WATCHDOG_CYCLES	0x034	/* Table 663, step 2 */

/*
 * The PLLs (8.6), PLL_SYS and PLL_USB, fed by the crystal oscillator, not clk_ref (8.6.1):
 * VCO = FREF / REFDIV x FBDIV_INT, out = VCO / POSTDIV1 / POSTDIV2 (8.6.3).
 */
#define PLL_CS			0x000	/* Table 669, step 2 */
#define PLL_CS_LOCK				BIT(31)
#define PLL_CS_REFDIV				GENMASK(5, 0)
#define PLL_PWR			0x004	/* Table 670, step 2 */
#define PLL_PWR_VCOPD				BIT(5)
#define PLL_PWR_POSTDIVPD			BIT(3)
#define PLL_PWR_DSMPD				BIT(2)
#define PLL_PWR_PD				BIT(0)
#define PLL_FBDIV_INT		0x008	/* Table 671, step 2 */
#define PLL_PRIM		0x00c	/* Table 672, step 2 */
#define PLL_PRIM_POSTDIV1			GENMASK(18, 16)
#define PLL_PRIM_POSTDIV2			GENMASK(14, 12)

/*
 * The pins (9.11): each GPIO's function in IO_BANK0, its pad in PADS_BANK0. A pad leaves reset isolated, and joins
 * its function once ISO is cleared (9.7). The LED data on GPIO32, UART0 on GPIO44 and GPIO45, the PSRAM's chip
 * select on GPIO47.
 */
#define IO_BANK0_GPIO_CTRL_FUNCSEL		GENMASK(4, 0)
#define IO_BANK0_GPIO32_CTRL	0x104	/* Table 747, step 2 */
#define IO_BANK0_GPIO32_CTRL_FUNCSEL_PIO1_32	7
#define IO_BANK0_GPIO44_CTRL	0x164	/* Table 771, step 3 */
#define IO_BANK0_GPIO44_CTRL_FUNCSEL_UART0_TX	2
#define IO_BANK0_GPIO45_CTRL	0x16c	/* Table 773, step 3 */
#define IO_BANK0_GPIO45_CTRL_FUNCSEL_UART0_RX	2
#define IO_BANK0_GPIO47_CTRL	0x17c	/* Table 777, step 3 */
#define IO_BANK0_GPIO47_CTRL_FUNCSEL_XIP_SS_N_1	9
#define PADS_BANK0_GPIO_ISO			BIT(8)
#define PADS_BANK0_GPIO_OD			BIT(7)
#define PADS_BANK0_GPIO_IE			BIT(6)
#define PADS_BANK0_GPIO32	0x084	/* Table 917, step 2 */
#define PADS_BANK0_GPIO44	0x0b4	/* Table 929, step 3 */
#define PADS_BANK0_GPIO45	0x0b8	/* Table 930, step 3 */
#define PADS_BANK0_GPIO47	0x0c0	/* Table 932, step 3 */

/*
 * Access control (10.6): left as at reset for the kernel to set and lock, until step 6 moves the closing and the
 * lock into the stub, with the kernel's half in the same change (docs/boot.md).
 */
#define ACCESSCTRL_LOCK		0x000	/* Table 945, step 3 */

/*
 * PIO (11.7), PIO1's state machine 0 for the LEDs. GPIOBASE 16 lets a PIO reach GPIO32 (11.1.1): pin numbers in
 * PINCTRL then count from GPIO16.
 */
#define PIO_CTRL		0x000	/* Table 1038, step 2 */
#define PIO_CTRL_CLKDIV_RESTART			GENMASK(11, 8)
#define PIO_CTRL_SM_RESTART			GENMASK(7, 4)
#define PIO_CTRL_SM_ENABLE			GENMASK(3, 0)
#define PIO_FSTAT		0x004	/* Table 1039, step 2 */
#define PIO_FSTAT_TXEMPTY			GENMASK(27, 24)
#define PIO_FSTAT_TXFULL			GENMASK(19, 16)
#define PIO_TXF0		0x010	/* Table 1042, step 2 */
#define PIO_INSTR_MEM0		0x048	/* Table 1050, step 2 */
#define PIO_INSTR_MEM_STRIDE	4
#define PIO_SM0_CLKDIV		0x0c8	/* Table 1051, step 2 */
#define PIO_SM0_CLKDIV_INT			GENMASK(31, 16)
#define PIO_SM0_CLKDIV_FRAC			GENMASK(15, 8)
#define PIO_SM0_EXECCTRL	0x0cc	/* Table 1052, step 2 */
#define PIO_SM0_EXECCTRL_WRAP_TOP		GENMASK(16, 12)
#define PIO_SM0_EXECCTRL_WRAP_BOTTOM		GENMASK(11, 7)
#define PIO_SM0_SHIFTCTRL	0x0d0	/* Table 1053, step 2 */
#define PIO_SM0_SHIFTCTRL_FJOIN_TX		BIT(30)
#define PIO_SM0_SHIFTCTRL_PULL_THRESH		GENMASK(29, 25)
#define PIO_SM0_SHIFTCTRL_OUT_SHIFTDIR		BIT(19)
#define PIO_SM0_SHIFTCTRL_AUTOPULL		BIT(17)
#define PIO_SM0_INSTR		0x0d8	/* Table 1055, step 2 */
#define PIO_SM0_PINCTRL		0x0dc	/* Table 1056, step 2 */
#define PIO_SM0_PINCTRL_SET_COUNT		GENMASK(28, 26)
#define PIO_SM0_PINCTRL_OUT_COUNT		GENMASK(25, 20)
#define PIO_SM0_PINCTRL_SET_BASE		GENMASK(9, 5)
#define PIO_SM0_PINCTRL_OUT_BASE		GENMASK(4, 0)
#define PIO_GPIOBASE		0x168	/* Table 1070, step 2 */
#define PIO_GPIOBASE_GPIOBASE			BIT(4)

/*
 * UART0 (12.1), a PL011, for the kernel's earlycon: the divisor must be written before LCR_H, which latches it
 * (12.1.7.1). The stub transmits nothing on it.
 */
#define UART_UARTIBRD		0x024	/* Table 1086, step 3 */
#define UART_UARTFBRD		0x028	/* Table 1087, step 3 */
#define UART_UARTLCR_H		0x02c	/* Table 1088, step 3 */
#define UART_UARTLCR_H_WLEN			GENMASK(6, 5)
#define UART_UARTLCR_H_WLEN_8			3
#define UART_UARTLCR_H_FEN			BIT(4)
#define UART_UARTCR		0x030	/* Table 1089, step 3 */
#define UART_UARTCR_RXE				BIT(9)
#define UART_UARTCR_TXE				BIT(8)
#define UART_UARTCR_UARTEN			BIT(0)

/*
 * DMA (12.6), channel 0, for the slots' streaming read: from the XIP stream FIFO into the SHA-256 block (12.6.4.1,
 * 4.4.3). CHAIN_TO naming the channel itself, 0 here, chains nothing.
 */
#define DMA_CH0_READ_ADDR	0x000	/* Table 1256, step 5 */
#define DMA_CH0_WRITE_ADDR	0x004	/* Table 1257, step 5 */
#define DMA_CH0_TRANS_COUNT	0x008	/* Table 1258, step 5 */
#define DMA_CH0_TRANS_COUNT_MODE		GENMASK(31, 28)
#define DMA_CH0_TRANS_COUNT_MODE_NORMAL		0
#define DMA_CH0_TRANS_COUNT_COUNT		GENMASK(27, 0)
#define DMA_CH0_CTRL_TRIG	0x00c	/* Table 1259, step 5 */
#define DMA_CH0_CTRL_TRIG_AHB_ERROR		BIT(31)
#define DMA_CH0_CTRL_TRIG_BUSY			BIT(26)
#define DMA_CH0_CTRL_TRIG_TREQ_SEL		GENMASK(22, 17)
#define DMA_CH0_CTRL_TRIG_TREQ_SEL_XIP_STREAM	49
#define DMA_CH0_CTRL_TRIG_TREQ_SEL_SHA256	54
#define DMA_CH0_CTRL_TRIG_CHAIN_TO		GENMASK(16, 13)
#define DMA_CH0_CTRL_TRIG_INCR_WRITE		BIT(6)
#define DMA_CH0_CTRL_TRIG_INCR_READ		BIT(4)
#define DMA_CH0_CTRL_TRIG_DATA_SIZE		GENMASK(3, 2)
#define DMA_CH0_CTRL_TRIG_DATA_SIZE_SIZE_WORD	2
#define DMA_CH0_CTRL_TRIG_EN			BIT(0)
#define DMA_CHAN_ABORT		0x464	/* Table 1290, step 5 */

/*
 * The USB controller (12.7), at USBCTRL_REGS_BASE, polled. EPn IN completes in BUFF_STATUS bit 2n, EPn OUT in bit
 * 2n + 1 (Table 1315), once that endpoint's buffer interrupt is enabled: SIE_CTRL's EP0_INT_1BUF for EP0, the
 * endpoint control register's IRQ_EVERY_BUFFER for the others (12.7.3.7.3). PHY_ISO resets to 1 and must be cleared
 * before the PHY is used (12.7.2), once software has configured the controller (Table 1309). The datasheet's example
 * clears it in the MAIN_CTRL write that sets CONTROLLER_EN, after USB_MUXING and USB_PWR (12.7.4.2.1).
 */
#define USB_ADDR_ENDP		0x000	/* Table 1307, step 2 */
#define USB_ADDR_ENDP_ADDRESS			GENMASK(6, 0)
#define USB_MAIN_CTRL		0x040	/* Table 1309, step 2 */
#define USB_MAIN_CTRL_PHY_ISO			BIT(2)
#define USB_MAIN_CTRL_HOST_NDEVICE		BIT(1)
#define USB_MAIN_CTRL_CONTROLLER_EN		BIT(0)
#define USB_SOF_RD		0x048	/* Table 1311, step 2 */
#define USB_SOF_RD_COUNT			GENMASK(10, 0)
#define USB_SIE_CTRL		0x04c	/* Table 1312, step 2 */
#define USB_SIE_CTRL_EP0_INT_1BUF		BIT(29)
#define USB_SIE_CTRL_PULLUP_EN			BIT(16)
#define USB_SIE_STATUS		0x050	/* Table 1313, step 2 */
#define USB_SIE_STATUS_BUS_RESET		BIT(19)
#define USB_SIE_STATUS_SETUP_REC		BIT(17)
#define USB_BUFF_STATUS		0x058	/* Table 1315, step 2 */
#define USB_BUFF_STATUS_EP3_IN			BIT(6)
#define USB_BUFF_STATUS_EP2_OUT			BIT(5)
#define USB_BUFF_STATUS_EP1_IN			BIT(2)
#define USB_BUFF_STATUS_EP0_OUT			BIT(1)
#define USB_BUFF_STATUS_EP0_IN			BIT(0)
#define USB_EP_STALL_ARM	0x068	/* Table 1319, step 2 */
#define USB_EP_STALL_ARM_EP0_OUT		BIT(1)
#define USB_EP_STALL_ARM_EP0_IN			BIT(0)
#define USB_USB_MUXING		0x074	/* Table 1322, step 2 */
#define USB_USB_MUXING_SOFTCON			BIT(3)
#define USB_USB_MUXING_TO_PHY			BIT(0)
#define USB_USB_PWR		0x078	/* Table 1323, step 2 */
#define USB_USB_PWR_VBUS_DETECT_OVERRIDE_EN	BIT(3)
#define USB_USB_PWR_VBUS_DETECT			BIT(2)

/*
 * The USB controller's DPRAM (12.7.3.7), at USBCTRL_DPRAM_BASE: no aliases, and 8-, 16- or 32-bit access. The
 * endpoints are the ones usb_desc.h declares. A buffer sits on a 64-byte boundary.
 */
#define USB_DPRAM_SETUP_PACKET			0x000	/* Table 1303, step 2 */
#define USB_DPRAM_EP1_IN_CONTROL		0x008	/* Table 1303, step 2 */
#define USB_DPRAM_EP2_OUT_CONTROL		0x014	/* Table 1303, step 2 */
#define USB_DPRAM_EP3_IN_CONTROL		0x018	/* Table 1303, step 2 */
#define USB_DPRAM_EP0_IN_BUFFER_CONTROL		0x080	/* Table 1303, step 2 */
#define USB_DPRAM_EP0_OUT_BUFFER_CONTROL	0x084	/* Table 1303, step 2 */
#define USB_DPRAM_EP1_IN_BUFFER_CONTROL		0x088	/* Table 1303, step 2 */
#define USB_DPRAM_EP2_OUT_BUFFER_CONTROL	0x094	/* Table 1303, step 2 */
#define USB_DPRAM_EP3_IN_BUFFER_CONTROL		0x098	/* Table 1303, step 2 */
#define USB_DPRAM_EP0_BUFFER_0			0x100	/* Table 1303, step 2 */
#define USB_DPRAM_DATA_BUFFERS			0x180	/* Table 1303, step 2 */
/* An endpoint control register (12.7.3.7.3) and a buffer control register (12.7.3.7.4), buffer 0's half. */
#define USB_EP_CTRL_ENABLE			BIT(31)
#define USB_EP_CTRL_IRQ_EVERY_BUFFER		BIT(29)
#define USB_EP_CTRL_TYPE			GENMASK(27, 26)
#define USB_EP_CTRL_TYPE_BULK			2
#define USB_EP_CTRL_TYPE_INTERRUPT		3
#define USB_EP_CTRL_BUFFER			GENMASK(15, 6)
#define USB_BUF_CTRL_FULL			BIT(15)
#define USB_BUF_CTRL_LAST			BIT(14)
#define USB_BUF_CTRL_DATA1			BIT(13)
#define USB_BUF_CTRL_STALL			BIT(11)
#define USB_BUF_CTRL_AVAILABLE			BIT(10)
#define USB_BUF_CTRL_LEN			GENMASK(9, 0)

/*
 * TIMER0 (12.8), a microsecond count from its tick (8.5). Its RAW registers do not latch; the stub reads the low
 * word only. The kernel's timer driver requires SOURCE tick, PAUSE clear and LOCKED clear.
 */
#define TIMER_TIMERAWL		0x028	/* Table 1349, step 2 */
#define TIMER_PAUSE		0x030	/* Table 1351, step 3 */
#define TIMER_LOCKED		0x034	/* Table 1352, step 3 */
#define TIMER_SOURCE		0x038	/* Table 1353, step 3 */

/*
 * The watchdog (12.9). REASON has two bits, TIMER and FORCE (Table 1361), and the datasheet does not say which
 * reset leaves which: the ROM's reboot restarts through the watchdog too (5.4.8.24), and step 4 measures what each
 * reset leaves. The scratch registers keep their values through a watchdog reset of the system (PSM_WDSEL) or of
 * subsystems (RESETS_WDSEL). They do not survive one the watchdog makes chip-level (POWMAN WDSEL), nor a RUN-pin or
 * DVDD reset (12.9.4, 12.9.5).
 */
#define WATCHDOG_CTRL		0x000	/* Table 1359, step 3 */
#define WATCHDOG_CTRL_TRIGGER			BIT(31)
#define WATCHDOG_CTRL_ENABLE			BIT(30)
#define WATCHDOG_CTRL_PAUSE_DBG1		BIT(26)
#define WATCHDOG_CTRL_PAUSE_DBG0		BIT(25)
#define WATCHDOG_CTRL_PAUSE_JTAG		BIT(24)
#define WATCHDOG_LOAD		0x004	/* Table 1360, step 4 */
#define WATCHDOG_REASON		0x008	/* Table 1361, step 4 */
#define WATCHDOG_REASON_FORCE			BIT(1)
#define WATCHDOG_REASON_TIMER			BIT(0)
#define WATCHDOG_SCRATCH0	0x00c	/* Table 1362, step 4 */
#define WATCHDOG_SCRATCH_STRIDE	4

/*
 * The TRNG (12.12), for the kernel's rng-seed: polled, with its interrupts masked. ICR clears the VN_ERR, CRNGT_ERR
 * and EHR_VALID bits written to it. AUTOCORR_ERR stops the TRNG, and only the TRNG's reset clears it (Tables 1374,
 * 1375). The EHR holds 192 bits once EHR_VALID is set.
 */
#define TRNG_RNG_IMR		0x100	/* Table 1373, step 3 */
#define TRNG_RNG_IMR_VN_ERR_INT_MASK		BIT(3)
#define TRNG_RNG_IMR_CRNGT_ERR_INT_MASK		BIT(2)
#define TRNG_RNG_IMR_AUTOCORR_ERR_INT_MASK	BIT(1)
#define TRNG_RNG_IMR_EHR_VALID_INT_MASK		BIT(0)
#define TRNG_RNG_ISR		0x104	/* Table 1374, step 3 */
#define TRNG_RNG_ISR_VN_ERR			BIT(3)
#define TRNG_RNG_ISR_CRNGT_ERR			BIT(2)
#define TRNG_RNG_ISR_AUTOCORR_ERR		BIT(1)
#define TRNG_RNG_ISR_EHR_VALID			BIT(0)
#define TRNG_RNG_ICR		0x108	/* Table 1375, step 3 */
#define TRNG_RNG_ICR_VN_ERR			BIT(3)
#define TRNG_RNG_ICR_CRNGT_ERR			BIT(2)
#define TRNG_RNG_ICR_AUTOCORR_ERR		BIT(1)
#define TRNG_RNG_ICR_EHR_VALID			BIT(0)
#define TRNG_EHR_DATA0		0x114	/* Table 1378, step 3 */
#define TRNG_EHR_DATA_STRIDE	4
#define TRNG_RND_SOURCE_ENABLE	0x12c	/* Table 1379, step 3 */
#define TRNG_RND_SOURCE_ENABLE_RND_SRC_EN	BIT(0)
#define TRNG_SAMPLE_CNT1	0x130	/* Table 1380, step 3 */
#define TRNG_TRNG_DEBUG_CONTROL	0x138	/* Table 1382, step 3 */
#define TRNG_RST_BITS_COUNTER	0x1bc	/* Table 1386, step 3 */

/*
 * The SHA-256 block (12.13): START readies a sum, each 16 words written to WDATA make a block, and WDATA_RDY is
 * clear while one is digested. BSWAP takes bytes in memory order. DMA_SIZE sizes its DMA requests.
 */
#define SHA256_CSR		0x000	/* Table 1390, step 3 */
#define SHA256_CSR_BSWAP			BIT(12)
#define SHA256_CSR_DMA_SIZE			GENMASK(9, 8)
#define SHA256_CSR_DMA_SIZE_32BIT		2
#define SHA256_CSR_ERR_WDATA_NOT_RDY		BIT(4)
#define SHA256_CSR_SUM_VLD			BIT(2)
#define SHA256_CSR_WDATA_RDY			BIT(1)
#define SHA256_CSR_START			BIT(0)
#define SHA256_WDATA		0x004	/* Table 1391, step 3 */
#define SHA256_SUM0		0x008	/* Table 1392, step 3 */
#define SHA256_SUM_STRIDE	4

/*
 * The QMI (12.14), at XIP_QMI_BASE: window 0 the flash, in continuous read; window 1 the PSRAM, brought up through
 * direct mode with one SPI command, then read and written in QPI. ATRANS0-3 translate window 0 and ATRANS4-7 window
 * 1 (12.14.4); the stub leaves them at reset, and the dump reads them.
 */
#define QMI_DIRECT_CSR		0x000	/* Table 1403, step 3 */
#define QMI_DIRECT_CSR_CLKDIV			GENMASK(29, 22)
#define QMI_DIRECT_CSR_AUTO_CS1N		BIT(7)
#define QMI_DIRECT_CSR_BUSY			BIT(1)
#define QMI_DIRECT_CSR_EN			BIT(0)
#define QMI_DIRECT_TX		0x004	/* Table 1404, step 3 */
#define QMI_DIRECT_TX_NOPUSH			BIT(20)
#define QMI_M0_TIMING		0x00c	/* Table 1406, step 3 */
#define QMI_M0_RFMT		0x010	/* Table 1407, step 3 */
#define QMI_M0_RFMT_PREFIX_LEN			BIT(12)
#define QMI_M0_RCMD		0x014	/* Table 1408, step 3 */
#define QMI_M0_RCMD_SUFFIX			GENMASK(15, 8)
#define QMI_M1_TIMING		0x020	/* Table 1411, step 3 */
#define QMI_M1_TIMING_COOLDOWN			GENMASK(31, 30)
#define QMI_M1_TIMING_PAGEBREAK			GENMASK(29, 28)
#define QMI_M1_TIMING_PAGEBREAK_1024		2
#define QMI_M1_TIMING_MAX_SELECT		GENMASK(22, 17)
#define QMI_M1_TIMING_MIN_DESELECT		GENMASK(16, 12)
#define QMI_M1_TIMING_RXDELAY			GENMASK(10, 8)
#define QMI_M1_TIMING_CLKDIV			GENMASK(7, 0)
#define QMI_M1_RFMT		0x024	/* Table 1412, step 3 */
#define QMI_M1_RFMT_DUMMY_LEN			GENMASK(18, 16)
#define QMI_M1_RFMT_DUMMY_LEN_24		6
#define QMI_M1_RFMT_PREFIX_LEN			BIT(12)
#define QMI_M1_RFMT_PREFIX_LEN_8		1
#define QMI_M1_RFMT_DATA_WIDTH			GENMASK(9, 8)
#define QMI_M1_RFMT_DATA_WIDTH_Q		2
#define QMI_M1_RFMT_DUMMY_WIDTH			GENMASK(7, 6)
#define QMI_M1_RFMT_DUMMY_WIDTH_Q		2
#define QMI_M1_RFMT_SUFFIX_WIDTH		GENMASK(5, 4)
#define QMI_M1_RFMT_SUFFIX_WIDTH_Q		2
#define QMI_M1_RFMT_ADDR_WIDTH			GENMASK(3, 2)
#define QMI_M1_RFMT_ADDR_WIDTH_Q		2
#define QMI_M1_RFMT_PREFIX_WIDTH		GENMASK(1, 0)
#define QMI_M1_RFMT_PREFIX_WIDTH_Q		2
#define QMI_M1_RCMD		0x028	/* Table 1413, step 3 */
#define QMI_M1_RCMD_PREFIX			GENMASK(7, 0)
#define QMI_M1_WFMT		0x02c	/* Table 1414, step 3 */
#define QMI_M1_WFMT_PREFIX_LEN			BIT(12)
#define QMI_M1_WFMT_PREFIX_LEN_8		1
#define QMI_M1_WFMT_DATA_WIDTH			GENMASK(9, 8)
#define QMI_M1_WFMT_DATA_WIDTH_Q		2
#define QMI_M1_WFMT_DUMMY_WIDTH			GENMASK(7, 6)
#define QMI_M1_WFMT_DUMMY_WIDTH_Q		2
#define QMI_M1_WFMT_SUFFIX_WIDTH		GENMASK(5, 4)
#define QMI_M1_WFMT_SUFFIX_WIDTH_Q		2
#define QMI_M1_WFMT_ADDR_WIDTH			GENMASK(3, 2)
#define QMI_M1_WFMT_ADDR_WIDTH_Q		2
#define QMI_M1_WFMT_PREFIX_WIDTH		GENMASK(1, 0)
#define QMI_M1_WFMT_PREFIX_WIDTH_Q		2
#define QMI_M1_WCMD		0x030	/* Table 1415, step 3 */
#define QMI_M1_WCMD_PREFIX			GENMASK(7, 0)
#define QMI_ATRANS0		0x034	/* Table 1416, step 3 */
#define QMI_ATRANS_STRIDE	4

/*
 * XIP (4.4), at XIP_CTRL_BASE: window 1 takes writes once WRITABLE_M1 is set. The stream (4.4.3) reads STREAM_CTR
 * words from STREAM_ADDR into a FIFO, popped at XIP_AUX_BASE.
 */
#define XIP_CTRL		0x000	/* Table 450, step 3 */
#define XIP_CTRL_WRITABLE_M1			BIT(11)
#define XIP_STREAM_ADDR		0x014	/* Table 454, step 5 */
#define XIP_STREAM_CTR		0x018	/* Table 455, step 5 */
#define XIP_AUX_STREAM		0x000	/* Table 458, step 5 */

/*
 * The OTP's ECC read alias (13.1), at OTP_DATA_BASE. Its offsets are rows of 16 bits: a 32-bit read at byte 4n returns
 * rows 2n and 2n + 1, or all-ones on a permission failure. CHIPID0-3 hold the chip's 64-bit public ID, CHIPID0 its
 * lowest 16 bits; the boot ROM's USB serial is that ID in hex (5.7.2). Which row of a pair lands in a word's low half,
 * and the serial's digit order, step 2 compares with the ROM's own serial.
 */
#define OTP_DATA_CHIPID0		0x000	/* Table 1482, step 2 */
#define OTP_DATA_CHIPID2		0x002	/* Table 1484, step 2 */

/*
 * SYSCFG (12.15.2): MEMPOWERDOWN puts the boot RAM, the ROM, the USB DPRAM and the SRAM banks into a low-power state
 * that keeps their contents but blocks access (Table 1434). Every bit stays 0.
 */
#define SYSCFG_MEMPOWERDOWN	0x010	/* Table 1434, step 3 */

#endif
