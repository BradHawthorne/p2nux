// SPDX-License-Identifier: Apache-2.0
// Copyright (C) 2026 Brad Hawthorne
/*
 * c6-nic: the C6 side of the link (the register map and frame header in nic_core.h, as the host's fruitjam_c6
 * driver reads them). SPI2 as an SPI-HD slave, the mode measured clean on the Fruit Jam's wires (mode 3, one data line, 8-bit
 * command, address and dummy). The shared registers (nic_core.h) carry the identity and the counters. Two tasks:
 *
 *   rx  keeps NIC_RX_ARMED_MAX receive buffers armed and takes each frame as it lands: ECHO is handed to tx (and its
 *       buffer re-armed once tx has copied it), SINK is counted and dropped, SOURCE starts a stream, anything else
 *       is an error;
 *   tx  keeps up to NIC_TXQ_MAX frames queued for the host - an echo, or the next of a SOURCE stream - with READY
 *       (IO18) high while any waits: a level the host samples, never an edge it must catch.
 *
 * tx_ready and rx_armed count transfers the driver has loaded into the DMA (its dma_ready callbacks), never those
 * merely queued: it holds one each way and loads the next only when the host ends the current one, so a count taken
 * at queueing ran ahead of the hardware, and a host reading the second of two queued frames straight after the first
 * could beat the reload (w1lap2-20261020: 7 of 4,000 small SOURCE frames wrong). tx_len is the oldest queued
 * frame's length (nic_txq), the one in the hardware. The station (link version 1): DATA from the host goes to the
 * radio (wifi.c), the radio's frames come back as DATA, a CMD is answered by a REPLY, and the station's events ride
 * as EVENT frames. No IP runs here (one IP stack, Linux's).
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_slave_hd.h"
#include "esp_heap_caps.h"
#include "esp_private/wifi.h"
#include "nic_core.h"
#include "wifi.h"
#ifdef NIC_LAB
void lab_battery(const char *build);	/* the bench's lab image only: never built from this repository */
#endif

#ifndef NIC_BUILD
#define NIC_BUILD "unknown"
#endif

#define HOST		SPI2_HOST
#define PIN_CS		7	/* the RP2350's GPIO46 */
#define PIN_SCK		22	/* GPIO30 */
#define PIN_MOSI	21	/* GPIO31 */
#define PIN_MISO	6	/* GPIO28, through IC1 (driven while CS is low) */
#define PIN_READY	18	/* GPIO3: high while a frame waits for the host */
#define BUF_BYTES	((NIC_FRAME_MAX + 3u) & ~3u)	/* a receive length must be a multiple of 4 */

/* a job for tx: an echo of the frame at src, a SOURCE stream, a radio frame (src, freed by eb after the copy), or a
 * REPLY or EVENT carried in small */
struct job {
	uint8_t type;
	const uint8_t *src;
	uint32_t len, count;
	uint8_t depth;		/* SOURCE: frames queued at once */
	void *eb;
	uint8_t small[64];
};

static struct nic_regs regs;
static struct nic_txq txq;
static SemaphoreHandle_t regs_lock;
static QueueHandle_t jobs;
static TaskHandle_t rx_task, pub_task;
static volatile uint32_t tx_loaded, rx_loaded;	/* transfers the driver has given the DMA: the ISR's alone to write */
static uint8_t *rxbuf[NIC_RX_ARMED_MAX], *txbuf[NIC_TXQ_MAX];
static spi_slave_hd_data_t rxd[NIC_RX_ARMED_MAX], txd[NIC_TXQ_MAX];

/* the registers to the shared buffer, tx_len from the queue and READY from its count, under the lock both tasks take */
static void publish(void)
{
	uint8_t b[NIC_REGS_BYTES];

	xSemaphoreTake(regs_lock, portMAX_DELAY);
	regs.tx_ready = tx_loaded;
	regs.rx_armed = rx_loaded;
	regs.tx_len = nic_txq_head(&txq);
	nic_regs_pack(&regs, b);
	spi_slave_hd_write_buffer(HOST, 0, b, sizeof(b));	/* void in ESP-IDF v5.5 */
	gpio_set_level(PIN_READY, txq.count ? 1 : 0);
	xSemaphoreGive(regs_lock);
}

static void arm(unsigned int k)
{
	rxd[k] = (spi_slave_hd_data_t){ .data = rxbuf[k], .len = BUF_BYTES, .arg = (void *)(uintptr_t)k };
	ESP_ERROR_CHECK(spi_slave_hd_queue_trans(HOST, SPI_SLAVE_CHAN_RX, &rxd[k], portMAX_DELAY));
}

/* the driver's ISR: a transfer is in the DMA now; the publisher puts the counts out */
static bool loaded(void *arg, spi_slave_hd_event_t *ev, BaseType_t *awoken)
{
	if (ev->event == SPI_EV_SEND_DMA_READY)
		tx_loaded++;
	else
		rx_loaded++;
	(void)arg;
	vTaskNotifyGiveFromISR(pub_task, awoken);
	return true;
}

static void pub_loop(void *unused)
{
	(void)unused;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		publish();
	}
}

/* fn under the register lock, then the registers out (wifi.c's link changes) */
static void with_lock(void (*fn)(void *), void *arg)
{
	xSemaphoreTake(regs_lock, portMAX_DELAY);
	fn(arg);
	xSemaphoreGive(regs_lock);
	publish();
}

void nic_post_data(void *buffer, uint16_t len, void *eb)
{
	struct job j = { .type = NIC_DATA, .src = buffer, .len = len, .eb = eb };

	if (len > NIC_PAYLOAD_MAX || xQueueSend(jobs, &j, 0) != pdTRUE)
		esp_wifi_internal_free_rx_buffer(eb);	/* the host is not keeping up: the frame is dropped here */
}

static void bump_events(void *unused)
{
	(void)unused;
	regs.events++;
}

void nic_post_event(uint8_t event, const uint8_t *fields, size_t n)
{
	struct job j = { .type = NIC_EVENT };

	j.len = (uint32_t)nic_event_build(j.small, sizeof(j.small), event, fields, n);
	if (j.len && xQueueSend(jobs, &j, pdMS_TO_TICKS(100)) == pdTRUE)
		with_lock(bump_events, NULL);
}

static void count(uint32_t *field)
{
	xSemaphoreTake(regs_lock, portMAX_DELAY);
	(*field)++;
	xSemaphoreGive(regs_lock);
}

static void rx_loop(void *unused)
{
	unsigned int k;

	(void)unused;
	for (k = 0; k < NIC_RX_ARMED_MAX; k++)
		arm(k);
	publish();
	for (;;) {
		spi_slave_hd_data_t *done;
		struct nic_frame f;
		struct job j = { 0 };

		ESP_ERROR_CHECK(spi_slave_hd_get_trans_res(HOST, SPI_SLAVE_CHAN_RX, &done, portMAX_DELAY));
		k = (unsigned int)(uintptr_t)done->arg;
		if (nic_frame_parse(rxbuf[k], done->trans_len, &f)) {
			count(&regs.errors);
		} else if (f.type == NIC_ECHO) {
			j = (struct job){ .type = NIC_ECHO, .src = rxbuf[k], .len = (uint32_t)nic_frame_total(&f) };
			xQueueSend(jobs, &j, portMAX_DELAY);
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);	/* tx has copied it: the buffer is ours again */
			count(&regs.rx_frames);
		} else if (f.type == NIC_SINK) {
			count(nic_sink_ok(f.payload, f.len) ? &regs.rx_frames : &regs.errors);
		} else if (f.type == NIC_DATA) {
			count(f.len >= 14 && !wifi_tx(f.payload, f.len) ? &regs.rx_frames : &regs.errors);
		} else if (f.type == NIC_CMD) {
			struct nic_cmd c;
			uint8_t fields[16];
			size_t n = 0;
			int16_t status = -1;

			int bad = nic_cmd_parse(f.payload, f.len, &c);

			if (!bad)
				status = wifi_cmd(&c, fields, &n);
			count(bad ? &regs.errors : &regs.rx_frames);
			j.type = NIC_REPLY;
			j.len = (uint32_t)nic_reply_build(j.small, sizeof(j.small), f.len ? f.payload[0] : 0,
							  f.len > 1 ? f.payload[1] : 0, status, fields, n);
			memset(&c, 0, sizeof(c));
			xQueueSend(jobs, &j, portMAX_DELAY);
		} else if (f.type == NIC_SOURCE) {
			uint16_t len;

			if (nic_source_parse(f.payload, f.len, &j.count, &len, &j.depth)) {
				count(&regs.errors);
			} else {
				j.type = NIC_SOURCE;
				j.len = len;
				xQueueSend(jobs, &j, portMAX_DELAY);
				count(&regs.rx_frames);
			}
		} else {
			count(&regs.errors);
		}
		arm(k);
		publish();
	}
}

/* the next frame into txbuf[slot]: its length, header included */
static uint32_t fill(unsigned int slot, const struct job *j, uint32_t seq)
{
	uint8_t *b = txbuf[slot];
	uint32_t n, i;

	if (j->type == NIC_ECHO) {
		n = j->len;
		memcpy(b, j->src, n);
	} else if (j->type != NIC_SOURCE) {		/* DATA from the radio, or a REPLY or EVENT */
		n = NIC_HDR + j->len;
		b[0] = (uint8_t)j->len;
		b[1] = (uint8_t)(j->len >> 8);
		b[2] = j->type;
		b[3] = (uint8_t)seq;
		memcpy(b + NIC_HDR, j->type == NIC_DATA ? j->src : j->small, j->len);
		if (j->type == NIC_DATA)
			esp_wifi_internal_free_rx_buffer(j->eb);
	} else {
		n = NIC_HDR + j->len;
		b[0] = (uint8_t)j->len;
		b[1] = (uint8_t)(j->len >> 8);
		b[2] = NIC_SOURCE;
		b[3] = (uint8_t)seq;
		for (i = 0; i < j->len; i++)
			b[NIC_HDR + i] = nic_source_byte(seq, i);
	}
	return n;
}

static void tx_loop(void *unused)
{
	struct job j = { 0 };
	uint32_t seq = 0, left = 0;
	unsigned int slot = 0;

	(void)unused;
	for (;;) {
		/* queue what there is room for: the rest of a stream, or the next job */
		while (nic_txq_room(&txq) && (!left || j.type != NIC_SOURCE || txq.count < j.depth) &&
		       (left || xQueueReceive(jobs, &j, 0) == pdTRUE)) {
			uint32_t n;

			if (!left) {
				if (j.type == NIC_SOURCE && !j.count)
					continue;
				left = j.type == NIC_SOURCE ? j.count : 1;
				seq = 0;
			}
			n = fill(slot, &j, seq);
			if (j.type == NIC_ECHO)
				xTaskNotifyGive(rx_task);
			xSemaphoreTake(regs_lock, portMAX_DELAY);
			nic_txq_push(&txq, n);			/* before the queueing: its dma_ready may come at once */
			xSemaphoreGive(regs_lock);
			txd[slot] = (spi_slave_hd_data_t){ .data = txbuf[slot], .len = (n + 3u) & ~3u };
			ESP_ERROR_CHECK(spi_slave_hd_queue_trans(HOST, SPI_SLAVE_CHAN_TX, &txd[slot], portMAX_DELAY));
			slot = (slot + 1) % NIC_TXQ_MAX;
			seq++;
			left--;
		}
		if (txq.count) {			/* a frame the host has not read: wait for its read */
			spi_slave_hd_data_t *done;

			ESP_ERROR_CHECK(spi_slave_hd_get_trans_res(HOST, SPI_SLAVE_CHAN_TX, &done, portMAX_DELAY));
			xSemaphoreTake(regs_lock, portMAX_DELAY);
			nic_txq_pop(&txq);
			regs.tx_frames++;
			xSemaphoreGive(regs_lock);
			publish();
		} else if (xQueueReceive(jobs, &j, portMAX_DELAY) == pdTRUE) {
			xQueueSendToFront(jobs, &j, 0);	/* nothing queued: sleep until a job, then take it above */
		}
	}
}

void app_main(void)
{
	const gpio_config_t ready = { .pin_bit_mask = 1ULL << PIN_READY, .mode = GPIO_MODE_OUTPUT };
	const spi_bus_config_t bus = { .mosi_io_num = PIN_MOSI, .miso_io_num = PIN_MISO, .sclk_io_num = PIN_SCK,
				       .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = BUF_BYTES };
	const spi_slave_hd_slot_config_t slot = { .mode = 3, .spics_io_num = PIN_CS, .flags = 0, .command_bits = 8,
						  .address_bits = 8, .dummy_bits = 8,
						  .queue_size = NIC_RX_ARMED_MAX + NIC_TXQ_MAX, .dma_chan = SPI_DMA_CH_AUTO,
						  .cb_config = { .cb_send_dma_ready = loaded, .cb_recv_dma_ready = loaded } };
	unsigned int k;

#ifdef NIC_LAB
	lab_battery(NIC_BUILD);
#endif
	ESP_ERROR_CHECK(gpio_config(&ready));
	gpio_set_level(PIN_READY, 0);
	for (k = 0; k < NIC_RX_ARMED_MAX; k++)
		rxbuf[k] = heap_caps_malloc(BUF_BYTES, MALLOC_CAP_DMA);
	for (k = 0; k < NIC_TXQ_MAX; k++)
		txbuf[k] = heap_caps_malloc(BUF_BYTES, MALLOC_CAP_DMA);
	regs_lock = xSemaphoreCreateMutex();
	jobs = xQueueCreate(16, sizeof(struct job));
	for (k = 0; k < NIC_RX_ARMED_MAX; k++)
		assert(rxbuf[k]);
	for (k = 0; k < NIC_TXQ_MAX; k++)
		assert(txbuf[k]);
	assert(regs_lock && jobs);
	nic_txq_init(&txq);
	xTaskCreate(pub_loop, "nic-pub", 3072, NULL, 7, &pub_task);
	ESP_ERROR_CHECK(spi_slave_hd_init(HOST, &bus, &slot));
	nic_regs_init(&regs, NIC_BUILD);
	wifi_init(&regs, with_lock);
	xTaskCreate(rx_loop, "nic-rx", 4096, NULL, 5, &rx_task);
	xTaskCreate(tx_loop, "nic-tx", 4096, NULL, 6, NULL);
}
