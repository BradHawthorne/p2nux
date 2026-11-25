/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The Fruit Jam's SD card engine (fruitjam_sd.c); also built on the host for its tests */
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
	/* CMD6 mode 0 (query only, if the CSD lists class 10): hs offered, group1's function, its max_ma */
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

/* The engine lease: one owner per command, data and busy epoch; nests; a no-op in host builds */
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
 * High-speed training results: pass[r] bit s, sample point s read every sector exact at rung r; run[r]
 * the longest such run, best[r] its middle; stream[r], best also read the CMD18 stream exact; sum[], the
 * sectors' default-speed checksums.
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
/* scratch: FRUITJAM_SD_HS_SECTORS sectors; write_lba: unowned scratch, 0 to skip; true if readable */
bool fruitjam_sd_hs_train(u8 *scratch, bool keep, u64 write_lba);
void fruitjam_sd_hs_get(struct fruitjam_sd_hs *out);

#endif
