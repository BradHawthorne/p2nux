/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#pragma once
#include <stdbool.h>
#include <stdint.h>
struct fj_sd_hw { int sm, dma; unsigned offset; };
uint64_t fj_hw_now(void);
uint8_t *fj_hw_out_prepare(uint8_t *);
void fj_hw_out_done(void);
uint32_t fj_hw_sys_hz(void);
void fj_hw_delay2(void);
void fj_hw_delay_data(void);
void fj_hw_clock(bool);
void fj_hw_cmd_put(bool);
void fj_hw_cmd_output(bool);
bool fj_hw_cmd_get(void);
int fj_hw_cmd_pio(struct fj_sd_hw *, const uint8_t frame[6], uint8_t resp[6]);
bool fj_hw_dat0_get(void);
void fj_hw_dat_put(uint8_t);
void fj_hw_dat_output(bool);
uint8_t fj_hw_dat_get(void);
void fj_hw_wire_init(void);
bool fj_hw_acquire(struct fj_sd_hw *);
void fj_hw_stop(struct fj_sd_hw *);
void fj_hw_prepare(struct fj_sd_hw *);
void fj_hw_prepare_status(struct fj_sd_hw *);
void fj_hw_rx_default(struct fj_sd_hw *);
bool fj_hw_rx_timing(struct fj_sd_hw *, unsigned period, unsigned high, unsigned sample);
void fj_hw_rx_apply(struct fj_sd_hw *);
void fj_hw_tx_default(struct fj_sd_hw *);
bool fj_hw_tx_timing(struct fj_sd_hw *, unsigned low, unsigned high);
#define FRUITJAM_SD_RX_STATUS_NIBBLES 145	/* fruitjam_sd_rx_instr.h's */
#define FRUITJAM_SD_RX_STATUS_WORDS 19
void fj_hw_start(struct fj_sd_hw *);
bool fj_hw_dma_busy(struct fj_sd_hw *);
bool fj_hw_dma_aborting(struct fj_sd_hw *);
void fj_hw_dma_abort(struct fj_sd_hw *);
void fj_hw_dma_disable(struct fj_sd_hw *);
void fj_hw_dma_start(struct fj_sd_hw *, uint32_t *, unsigned);
void fj_hw_dma_chain_fire(struct fj_sd_hw *, uint32_t *, unsigned);
bool fj_hw_dma_wait(struct fj_sd_hw *, uint64_t);
uint32_t fj_hw_dma_moved(struct fj_sd_hw *, const uint32_t *);
uint32_t fj_hw_dma_remaining(struct fj_sd_hw *);
bool fj_hw_dma_error(struct fj_sd_hw *);
void fj_hw_release(struct fj_sd_hw *);
void fj_hw_info(struct fj_sd_hw *, struct fruitjam_sd_info *);
/* Host capture buffers (two: a stream fills one while the other is decoded) replace the RP2350 SRAM bounce. */
extern uint32_t fj_test_capture[262];
#define FJ_HW_CAPTURE fj_test_capture
