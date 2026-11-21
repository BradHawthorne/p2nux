/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The Fruit Jam's SD card engine (fruitjam_sd.c): the card's native four-bit bus on PIO1 and the DMA, for the block
 * device (fruitjam_sd_blk.c) and its bring-up (fruitjam_sd_card.c). One engine lease serializes every caller. The
 * engine also builds on a host, outside the kernel, for its tests (tools/tests/fruitjam_sd).
 */
#ifndef FRUITJAM_SD_H
#define FRUITJAM_SD_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#endif

enum fruitjam_sd_error {
	FJ_SD_OK, FJ_SD_CLOCK, FJ_SD_RESOURCE, FJ_SD_ARGUMENT,
	FJ_SD_SEQUENCE, FJ_SD_NO_RESPONSE, FJ_SD_FRAME, FJ_SD_CRC7,
	FJ_SD_STATUS, FJ_SD_APP_CMD, FJ_SD_VOLTAGE, FJ_SD_INIT_TIMEOUT,
	FJ_SD_BUSY, FJ_SD_DMA_TIMEOUT, FJ_SD_DMA_PARTIAL, FJ_SD_DMA_ERROR,
	FJ_SD_CRC16, FJ_SD_ABORT_TIMEOUT, FJ_SD_CAPACITY, FJ_SD_RANGE,
	FJ_SD_LEASE_TIMEOUT
};

/* The most sectors one CMD18 stream takes (fruitjam_sd_read_v). */
#define FRUITJAM_SD_STREAM_MAX 32u

/* The engine's record: what the card is, how the last operation ended, and running counts. */
struct fruitjam_sd_info {
	enum fruitjam_sd_error error;
	bool ready, high_capacity, cleanup_ok;
	u16 rca;
	unsigned int pio_index, sm, gpio_base, program_offset;
	int dma_channel;
	unsigned int dat0_pin, clock_pin, jmp_pin;
	u32 clkdiv_raw, clkdiv_256, sys_hz, derived_sd_hz;
	u32 command_count, last_command, last_argument, status;
	u32 cmd_pio, cmd_pio_errors;	/* commands through the PIO command machine, and captures it got wrong */
	bool cmd_pio_on;		/* the machine takes a ready card's commands: set at init, off after a bad capture */
	u8 cmd_pio_bad_cmd, cmd_pio_bad[6];	/* the command and the six bytes of the capture it got wrong */
	u32 read_recoveries, read_stops;	/* failed read commands asked the card's state, and stopped it sending */
	u64 capacity_bytes, sectors, last_lba;
	u8 csd[16];
	/*
	 * CMD6 in mode 0, asked once the card is in transfer state, switches nothing: it reports the card's access
	 * modes. Asked only when the CSD lists command class 10 (switch). hs: high speed offered; group1: the function
	 * the card would select (1 = high speed, 15 = no change possible); max_ma: its current at that function.
	 */
	bool speed_asked, speed_hs;
	u8 speed_group1;
	u16 speed_max_ma;
	enum fruitjam_sd_error speed_error;
	u32 moved_words, expected_words, remaining_words;
	u32 good_reads, bad_reads, good_writes, bad_writes, timeouts, init_us, read_us, write_us, multi_writes;
	u32 multi_reads;		/* CMD18 streams that ended with every sector good */
	u32 chain_arms;			/* stream blocks armed by the DMA control channel */
	u32 dma_irqs;			/* DMA_IRQ_1 completions of those blocks */
	u32 pio_tx_ok, pio_tx_fallback, pio_tx_diag;
	u32 pio_tx_retries, pio_tx_retry_diag;	/* first attempts the silent retry saved, and the last one's diag */
	bool timed_out, abort_timed_out, dma_error;
	bool response_sent, response_valid, status_ok;
	int crc_bad_lane;
	u16 crc[4];
};

/*
 * One engine lease for a whole command, data and busy epoch: the block device, the bring-up, init and shutdown
 * share it. It nests for the task that holds it, so the bring-up holds one lease across several sector operations.
 * A host build (the tests) is single-threaded, and the lease is a no-op there.
 */
void fruitjam_sd_lease_acquire(void);
void fruitjam_sd_lease_release(void);

bool fruitjam_sd_init(void);
size_t fruitjam_sd_read(u64 lba, u8 out[512]);
/* CMD18: n sectors from lba as one stream, sector i into outs[i]; at most FRUITJAM_SD_STREAM_MAX. */
size_t fruitjam_sd_read_v(u64 lba, u8 *const outs[], unsigned int n);
/* CMD24: one sector. */
size_t fruitjam_sd_write(u64 lba, const u8 in[512]);
/* CMD25: n sectors, at most 16; n == 1 is a CMD24. */
size_t fruitjam_sd_write_n(u64 lba, const u8 *in, unsigned int n);
bool fruitjam_sd_shutdown(void);
void fruitjam_sd_get_info(struct fruitjam_sd_info *out);

/*
 * High speed, trained on the board at every bring-up. The card is switched by CMD6, and the receiver, at divider 1,
 * is trained rung by rung over eight consecutive sectors that toggle every data line. pass[r] bit s: sample point s
 * read every sector exact at rung r's period; run[r] is the longest run of such points and best[r] its middle, kept
 * for a run of three or more; stream[r]: the best point read the sectors as one CMD18 stream too. With keep, the card
 * stays at the highest rung whose kept point read the stream exact, and kept is that rung's period; otherwise, or
 * when no rung held, both are put back: restored says the sectors read exact at default speed after, and left_fast
 * that they did not, so the card is read through the trained receiver instead. sum[] holds the sectors' checksums
 * at default speed.
 */
#define FRUITJAM_SD_HS_RUNGS 4
#define FRUITJAM_SD_HS_SECTORS 8
struct fruitjam_sd_hs {
	bool switched, restored, left_fast;
	unsigned int kept;
	bool tx_fast;			/* writes at the kept rung: a sector written there read back exact */
	enum fruitjam_sd_error tx_error;
	enum fruitjam_sd_error error, back_error;
	u64 base;
	u32 us;
	unsigned int rungs;
	u8 period[FRUITJAM_SD_HS_RUNGS], run[FRUITJAM_SD_HS_RUNGS], best[FRUITJAM_SD_HS_RUNGS];
	u16 pass[FRUITJAM_SD_HS_RUNGS];
	bool stream[FRUITJAM_SD_HS_RUNGS];
	u32 sum[FRUITJAM_SD_HS_SECTORS];
};
/*
 * scratch: FRUITJAM_SD_HS_SECTORS * 512 bytes. write_lba: a sector no filesystem owns, where the transmitter's speed
 * is tried (its contents are not kept); 0 keeps writes at the default timing. True when the card ends readable: at
 * default speed, or with keep at the kept rung.
 */
bool fruitjam_sd_hs_train(u8 *scratch, bool keep, u64 write_lba);
void fruitjam_sd_hs_get(struct fruitjam_sd_hs *out);

#endif
