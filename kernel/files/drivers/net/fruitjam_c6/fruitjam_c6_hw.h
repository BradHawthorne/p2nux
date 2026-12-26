/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The ESP32-C6 link: a one-bit SPI master (mode 3) on PIO2 SM2, DMA channels 14 and 15, CS and READY on SIO.
 * SCK GPIO30 (inverted at the pad, so it idles high), MOSI GPIO31, MISO GPIO28, CS GPIO46, READY GPIO3.
 *
 *	.side_set 1
 *	.wrap_target
 *	    out x, 1      side 0	; stall here, SCK high, until the FIFO has a byte
 *	    mov pins, x   side 1 [1]	; falling edge: MOSI set
 *	    in pins, 1    side 0	; rising edge: MISO sampled
 *	.wrap
 */
#ifndef FRUITJAM_C6_HW_H
#define FRUITJAM_C6_HW_H

#include <linux/bits.h>

/* Fixed RP2350B addresses. */
#define FJ_C6_SIO_BASE		0xd0000000ul
#define FJ_C6_IO_BANK0_BASE	0x40028000ul
#define FJ_C6_PADS_BANK0_BASE	0x40038000ul
#define FJ_C6_RESETS_BASE	0x40020000ul
#define FJ_C6_PIO2_BASE		0x50400000ul
#define FJ_C6_DMA_BASE		0x50000000ul

#define FJ_C6_ALIAS_SET		0x2000u		/* a peripheral register's atomic set and clear aliases */
#define FJ_C6_ALIAS_CLR		0x3000u

#define FJ_C6_RESETS_RESET	0x00u
#define FJ_C6_RESETS_DONE	0x08u
#define FJ_C6_RESET_DMA		BIT(2)
#define FJ_C6_RESET_IO_BANK0	BIT(6)
#define FJ_C6_RESET_PADS_BANK0	BIT(9)
#define FJ_C6_RESET_PIO2	BIT(13)
#define FJ_C6_RESETS		(FJ_C6_RESET_DMA | FJ_C6_RESET_IO_BANK0 | FJ_C6_RESET_PADS_BANK0 | FJ_C6_RESET_PIO2)
#define FJ_C6_RESET_US		1000u
#define FJ_C6_ABORT_US		1000u	/* a DMA abort ends within the transfer in flight */

/* PIO */
#define FJ_C6_PIO_CTRL		0x000u
#define FJ_C6_PIO_FSTAT		0x004u
#define FJ_C6_PIO_TXF(sm)	(0x010u + 4u * (sm))
#define FJ_C6_PIO_RXF(sm)	(0x020u + 4u * (sm))
#define FJ_C6_PIO_INPUT_SYNC_BYPASS 0x038u	/* one bit a GPIO, counted from GPIOBASE */
#define FJ_C6_PIO_INSTR_MEM(i)	(0x048u + 4u * (i))
#define FJ_C6_PIO_SM(sm)	(0x0c8u + 0x18u * (sm))
#define FJ_C6_SM_CLKDIV		0x00u
#define FJ_C6_SM_EXECCTRL	0x04u
#define FJ_C6_SM_SHIFTCTRL	0x08u
#define FJ_C6_SM_INSTR		0x10u
#define FJ_C6_SM_PINCTRL	0x14u
#define FJ_C6_PIO_GPIOBASE	0x168u
#define FJ_C6_PIO_SM_ENABLE_ALL	0xfu

#define FJ_C6_GPIO_BASE		16u		/* PIO2's window, GPIO16-47 */
#define FJ_C6_SM		2u
#define FJ_C6_PIO_OFF		20u		/* instruction slots 20-22 */
#define FJ_C6_SCK_GPIO		30u
#define FJ_C6_MOSI_GPIO		31u
#define FJ_C6_MISO_GPIO		28u
#define FJ_C6_CS_GPIO		46u		/* SIO, the CPU frames each transaction */
#define FJ_C6_READY_GPIO	3u		/* high while the C6 has a frame for the host, read as a level */
#define FJ_C6_SCK		(FJ_C6_SCK_GPIO - FJ_C6_GPIO_BASE)
#define FJ_C6_MOSI		(FJ_C6_MOSI_GPIO - FJ_C6_GPIO_BASE)
#define FJ_C6_MISO		(FJ_C6_MISO_GPIO - FJ_C6_GPIO_BASE)

#define FJ_C6_PIO_PROGRAM	{ 0x6021, 0xb101, 0x4001 }
#define FJ_C6_PIO_LEN		3u
#define FJ_C6_PIO_WRAP_TOP	2u
#define FJ_C6_PIO_WRAP_BOTTOM	0u
/* PINCTRL: one side-set pin at SCK, one OUT pin at MOSI, IN base at MISO */
#define FJ_C6_PIO_PINCTRL	((1u << 29) | (FJ_C6_SCK << 10) | (1u << 20) | (FJ_C6_MISO << 15) | FJ_C6_MOSI)
/* SHIFTCTRL: autopull and autopush at 8, both shifting left (MSB first) */
#define FJ_C6_PIO_SHIFTCTRL	((1u << 17) | (1u << 16) | (8u << 25) | (8u << 20))
#define FJ_C6_PIO_SET_PINDIRS_1	0xe081u		/* set pindirs, 1 */

/* SCK = clk_sys / (4 * FJ_C6_DIV256 / 256): 18 MHz from 324 MHz, the rate every board trial of the link ran */
#define FJ_C6_DIV256		1152u

/* GPIO and pads */
#define FJ_C6_GPIO_CTRL(pin)	(FJ_C6_IO_BANK0_BASE + 0x04u + 8u * (pin))
#define FJ_C6_PAD(pin)		(FJ_C6_PADS_BANK0_BASE + 0x04u + 4u * (pin))
#define FJ_C6_FUNCSEL_SIO	5u
#define FJ_C6_FUNCSEL_PIO2	8u
#define FJ_C6_OUTOVER_INVERT	(1u << 12)
#define FJ_C6_PAD_IE		BIT(6)
#define FJ_C6_PAD_OD		BIT(7)
#define FJ_C6_PAD_ISO		BIT(8)

/* SIO */
#define FJ_C6_SIO_IN		0x004u
#define FJ_C6_SIO_HI_OUT_SET	0x01cu
#define FJ_C6_SIO_HI_OUT_CLR	0x024u
#define FJ_C6_SIO_HI_OE_SET	0x03cu
#define FJ_C6_SIO_HI_OE_CLR	0x044u

/* DMA */
#define FJ_C6_DMA_TX		14u
#define FJ_C6_DMA_RX		15u
/*
 * The SRAM the two channels read and write, so neither touches PSRAM. All DMA channels share the DMA's one read and
 * one write port; an access to PSRAM goes out through the XIP interface and holds that port for hundreds of
 * nanoseconds, which starves any channel that must keep a FIFO fed (the display's pixels). The CPU copies a frame
 * in before a write and out after a read. Above the ramoops zone (0x2007bc00-0x2007c000), below the scratch banks.
 */
#define FJ_C6_BOUNCE_SRAM	0x2007c000ul
#define FJ_C6_BOUNCE_BYTES	1552u		/* FJ_NIC_FRAME_MAX + 4, rounded up to 16 */
#define FJ_C6_BOUNCE_ZERO	(FJ_C6_BOUNCE_SRAM + FJ_C6_BOUNCE_BYTES)	/* a zero word, read when sending none */
#define FJ_C6_BOUNCE_SINK	(FJ_C6_BOUNCE_ZERO + 4)			/* a word written when keeping none */
#define FJ_C6_BOUNCE_END	(FJ_C6_BOUNCE_SINK + 4)
#define FJ_C6_DREQ_TX		(16u + FJ_C6_SM)	/* DREQ_PIO2_TX0 is 16 */
#define FJ_C6_DREQ_RX		(20u + FJ_C6_SM)	/* DREQ_PIO2_RX0 is 20 */
#define FJ_C6_DMA_CH(c)		(FJ_C6_DMA_BASE + 0x40u * (c))
#define FJ_C6_DMA_READ		0x00u
#define FJ_C6_DMA_WRITE		0x04u
#define FJ_C6_DMA_COUNT		0x08u
#define FJ_C6_DMA_CTRL_TRIG	0x0cu
#define FJ_C6_DMA_ABORT		(FJ_C6_DMA_BASE + 0x464u)
#define FJ_C6_DMA_EN		BIT(0)
#define FJ_C6_DMA_INCR_READ	BIT(4)
#define FJ_C6_DMA_INCR_WRITE	BIT(6)
#define FJ_C6_DMA_IRQ_QUIET	BIT(23)
#define FJ_C6_DMA_BUSY		BIT(26)
#define FJ_C6_DMA_CTRL(c, incr, dreq) \
	(FJ_C6_DMA_EN | (incr) | ((u32)(c) << 13) | ((u32)(dreq) << 17) | FJ_C6_DMA_IRQ_QUIET)

#endif /* FRUITJAM_C6_HW_H */
