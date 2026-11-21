// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The receiver's builder: its build of 4, 2 and 1 is the shipped program, word for word and wrap for wrap; a
 * timing it cannot keep builds nothing; and every high-speed build is printed for pio_model.py to hold to the
 * assembler and execute against a card.
 */
#include <stdio.h>
#include <string.h>
#include "fruitjam_sd_rx_instr.h"
#include "fruitjam_sd_tx_instr.h"
#include "fruitjam_sd_cmd_instr.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #c); ++failures; } } while (0)

int main(void)
{
	u16 w[FRUITJAM_SD_RX_BUILD_MAX];
	unsigned wt, wr, n, period, high, sample, builds = 0;

	n = fruitjam_sd_rx_build(w, 4, 2, 1, false, &wt, &wr);
	CHECK(n == FRUITJAM_SD_RX_INSTR_COUNT && !memcmp(w, fruitjam_sd_rx_instr, sizeof(fruitjam_sd_rx_instr)));
	CHECK(wt == FRUITJAM_SD_RX_WRAP_TARGET && wr == FRUITJAM_SD_RX_WRAP);
	CHECK(!fruitjam_sd_rx_build(w, 19, 6, 3, false, &wt, &wr) && !fruitjam_sd_rx_build(w, 8, 1, 3, false, &wt, &wr));
	CHECK(!fruitjam_sd_rx_build(w, 8, 7, 3, false, &wt, &wr) && !fruitjam_sd_rx_build(w, 8, 4, 0, false, &wt, &wr));
	CHECK(!fruitjam_sd_rx_build(w, 8, 4, 7, false, &wt, &wr) && !fruitjam_sd_rx_build(w, 8, 4, 6, true, &wt, &wr));
	for (int push_after = 0; push_after < 2; ++push_after)
		for (period = 4; period <= 18; ++period)
			for (high = 2; high + 2 <= period; ++high)
				for (sample = 1; sample + 2 + (push_after && sample >= high) <= period; ++sample) {
					n = fruitjam_sd_rx_build(w, period, high, sample, push_after, &wt, &wr);
					CHECK(n == (sample > high ? 15u : 12u) + push_after && wr == n - 1);
					CHECK(n <= FRUITJAM_SD_RX_BUILD_MAX);
					printf("build %u %u %u %d %u %u", period, high, sample, push_after, wt, wr);
					for (unsigned i = 0; i < n; ++i)
						printf(" %04x", w[i]);
					printf("\n");
					++builds;
				}
	/* the transmitter's builder - the shipped words are its build of 2 and 2; every build printed */
	n = fruitjam_sd_tx_build(w, 2, 2);
	CHECK(n == FRUITJAM_SD_TX_INSTR_COUNT && !memcmp(w, fruitjam_sd_tx_instr, sizeof(fruitjam_sd_tx_instr)));
	CHECK(!fruitjam_sd_tx_build(w, 1, 2) && !fruitjam_sd_tx_build(w, 2, 0) && !fruitjam_sd_tx_build(w, 18, 2));
	for (period = 2; period <= 17; ++period)
		for (high = 1; high <= 16; ++high) {
			n = fruitjam_sd_tx_build(w, period, high);
			CHECK(n == FRUITJAM_SD_TX_INSTR_COUNT);
			printf("txbuild %u %u", period, high);
			for (unsigned i = 0; i < n; ++i)
				printf(" %04x", w[i]);
			printf("\n");
			++builds;
		}
	/* the command machine's builder - the shipped timing at offset 4, untimeable ones refused, a spread printed */
	n = fruitjam_sd_cmd_build(w, FRUITJAM_SD_CMD_OFFSET, FRUITJAM_SD_CMD_TX_LOW, FRUITJAM_SD_CMD_TX_HIGH,
				  FRUITJAM_SD_CMD_SAMPLE, FRUITJAM_SD_CMD_HIGH, FRUITJAM_SD_CMD_LOW);
	CHECK(n == FRUITJAM_SD_CMD_INSTR_COUNT && w[1] == 0x1644 && w[3] == 0x03c6 && w[5] == 0x5001 && w[6] == 0x0388 && w[7] == 0x8020);
	CHECK(!fruitjam_sd_cmd_build(w, 25, 7, 7, 8, 9, 5) && !fruitjam_sd_cmd_build(w, 4, 7, 7, 9, 9, 5));
	CHECK(!fruitjam_sd_cmd_build(w, 4, 0, 7, 8, 9, 5) && !fruitjam_sd_cmd_build(w, 4, 7, 7, 1, 9, 5));
	CHECK(!fruitjam_sd_cmd_build(w, 4, 7, 7, 8, 17, 5) && !fruitjam_sd_cmd_build(w, 4, 7, 7, 8, 9, 0));
	for (unsigned offset = 0; offset <= 24; offset += 4)
		for (sample = 2; sample <= 12; sample += 2)
			for (high = sample + 1; high <= 16; high += 3) {
				n = fruitjam_sd_cmd_build(w, offset, 1 + sample % 7, 16 - sample, sample, high, 1 + high % 5);
				CHECK(n == FRUITJAM_SD_CMD_INSTR_COUNT);
				printf("cmdbuild %u %u %u %u %u %u", offset, 1 + sample % 7, 16 - sample, sample, high, 1 + high % 5);
				for (unsigned i = 0; i < n; ++i)
					printf(" %04x", w[i]);
				printf("\n");
				++builds;
			}
	if (failures)
		return 1;
	fprintf(stderr, "PASS %u receiver builds: the shipped program is the autopush build of 4, 2 and 1, untimeable ones refused\n",
		builds);
	return 0;
}
