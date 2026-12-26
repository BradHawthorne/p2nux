// SPDX-License-Identifier: Apache-2.0
// Copyright (C) 2026 Brad Hawthorne
/*
 * c6-nic: the station (link version 1). ESP-IDF's Wi-Fi in STA mode with nothing
 * stored: no NVS, configuration in RAM, PHY calibration not kept. Station frames reach the radio and the host through
 * the frame hooks ESP-Hosted's firmware uses (esp_wifi_internal_reg_rxcb, esp_wifi_internal_tx); no IP runs here.
 * main.c owns the link: wifi.c posts DATA and EVENT payloads to it (nic_post_data, nic_post_event) and answers the
 * CMDs main.c parsed (wifi_cmd). The passphrase lives in the driver's RAM configuration from a JOIN to the next LEAVE.
 *
 * A link once up is wanted until LEAVE: lost (the access point rebooted, went out of range, dropped the station), it is
 * joined again from that configuration, 1 s after the loss and doubling to 32 s between tries, each try's failure a
 * LINK_DOWN with its reason. A JOIN that never came up is not tried again: a wrong key or a missing network is the
 * host's to report, and an access point is not asked again and again with a key it refused.
 */
#include <string.h>
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"
#include "nic_core.h"
#include "wifi.h"

#define REJOIN_FIRST_US	1000000
#define REJOIN_LAST_US	32000000

static struct nic_regs *regs;		/* main.c's, under its lock: link, reason, mac */
static void (*locked)(void (*fn)(void *), void *arg);
static esp_timer_handle_t rejoin;
/* JOIN to LEAVE (main.c's task) and the link's events (the event loop's) each write their own; a word apiece */
static volatile uint8_t wanted, was_up;
static volatile uint16_t loss_reason, losses;	/* a link that was up: its last loss, and how many */
static uint32_t rejoin_us = REJOIN_FIRST_US;	/* the event loop's alone */

static void set_link(void *arg)
{
	uint32_t v = (uint32_t)(uintptr_t)arg;

	regs->link = (uint8_t)v;
	if (v >> 8)
		regs->reason = (uint8_t)(v >> 8);
}

static void link_to(uint8_t link, uint8_t reason)
{
	locked(set_link, (void *)(uintptr_t)(link | (uint32_t)reason << 8));
}

static esp_err_t from_radio(void *buffer, uint16_t len, void *eb)
{
	nic_post_data(buffer, len, eb);		/* main.c copies it and frees eb (or drops it when full) */
	return ESP_OK;
}

static void scan_done(void)
{
	uint16_t n = 0, i;
	wifi_ap_record_t ap;
	uint8_t f[48];

	esp_wifi_scan_get_ap_num(&n);
	for (i = 0; i < n; i++) {
		size_t sl;

		if (esp_wifi_scan_get_ap_record(&ap) != ESP_OK)
			break;
		sl = strnlen((const char *)ap.ssid, 32);
		memcpy(f, ap.bssid, 6);
		f[6] = ap.primary;
		f[7] = (uint8_t)ap.rssi;
		f[8] = (uint8_t)ap.authmode;
		f[9] = (uint8_t)sl;
		memcpy(f + 10, ap.ssid, sl);
		nic_post_event(NIC_EV_SCAN_ENTRY, f, 10 + sl);
	}
	esp_wifi_clear_ap_list();
	f[0] = (uint8_t)i;
	f[1] = (uint8_t)(i >> 8);
	nic_post_event(NIC_EV_SCAN_DONE, f, 2);
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	uint8_t f[12];

	(void)arg;
	(void)base;
	if (id == WIFI_EVENT_STA_CONNECTED) {
		const wifi_event_sta_connected_t *e = data;
		wifi_ap_record_t ap = { 0 };

		esp_wifi_sta_get_ap_info(&ap);
		memcpy(f, e->bssid, 6);
		f[6] = e->channel;
		f[7] = (uint8_t)ap.rssi;
		f[8] = (uint8_t)e->authmode;
		esp_wifi_internal_reg_rxcb(WIFI_IF_STA, from_radio);
		was_up = 1;
		rejoin_us = REJOIN_FIRST_US;
		link_to(NIC_LINK_UP, 0);
		nic_post_event(NIC_EV_LINK_UP, f, 9);
	} else if (id == WIFI_EVENT_STA_DISCONNECTED) {
		const wifi_event_sta_disconnected_t *e = data;

		esp_wifi_internal_reg_rxcb(WIFI_IF_STA, NULL);
		if (regs->link == NIC_LINK_UP && wanted) {	/* a loss, not this side's leave */
			losses++;
			loss_reason = e->reason;
		}
		link_to(NIC_LINK_DOWN, (uint8_t)e->reason);
		f[0] = (uint8_t)e->reason;
		f[1] = (uint8_t)(e->reason >> 8);
		nic_post_event(NIC_EV_LINK_DOWN, f, 2);
		if (wanted && was_up) {
			esp_timer_start_once(rejoin, rejoin_us);
			rejoin_us = rejoin_us * 2 > REJOIN_LAST_US ? REJOIN_LAST_US : rejoin_us * 2;
		}
	} else if (id == WIFI_EVENT_SCAN_DONE) {
		scan_done();
	}
}

/* the rejoin timer's (esp_timer's task): the wanted link tried again from the configuration the driver holds */
static void try_again(void *arg)
{
	(void)arg;
	if (wanted) {
		link_to(NIC_LINK_JOINING, 0);
		esp_wifi_connect();
	}
}

void wifi_init(struct nic_regs *r, void (*with_lock)(void (*fn)(void *), void *arg))
{
	const esp_timer_create_args_t t = { .callback = try_again, .name = "rejoin" };
	wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
	uint8_t mac[6];

	regs = r;
	locked = with_lock;
	ESP_ERROR_CHECK(esp_timer_create(&t, &rejoin));
	cfg.nvs_enable = 0;			/* nothing of Wi-Fi's is kept in flash */
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	ESP_ERROR_CHECK(esp_wifi_init(&cfg));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
	ESP_ERROR_CHECK(esp_wifi_start());
	ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
	memcpy(regs->mac, mac, 6);
}

int wifi_tx(const uint8_t *frame, uint16_t len)
{
	return esp_wifi_internal_tx(WIFI_IF_STA, (void *)frame, len);
}

/* explicit_bzero's job: the compiler may not drop a store to memory it then frees or reuses */
static void wipe(void *p, size_t n)
{
	volatile uint8_t *v = p;

	while (n--)
		*v++ = 0;
}

int16_t wifi_cmd(struct nic_cmd *c, uint8_t *fields, size_t *n)
{
	/* any, wpa2, wpa3. ESP-IDF reads WIFI_AUTH_OPEN (0) as unset and raises it to WPA2 once a passphrase is set, so
	 * "any" asks for WIFI_AUTH_WEP, the lowest threshold that lets WEP and WPA networks in too. */
	static const wifi_auth_mode_t floor[3] = { WIFI_AUTH_WEP, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA3_PSK };
	wifi_config_t sta;
	wifi_ap_record_t ap;
	esp_err_t err = ESP_OK;

	*n = 0;
	switch (c->op) {
	case NIC_OP_SCAN:
		err = esp_wifi_scan_start(NULL, false);
		break;
	case NIC_OP_JOIN:
		memset(&sta, 0, sizeof(sta));
		memcpy(sta.sta.ssid, c->ssid, c->ssid_len);
		memcpy(sta.sta.password, c->psk, c->psk_len);
		sta.sta.threshold.authmode = c->psk_len ? floor[c->auth_min] : WIFI_AUTH_OPEN;
		sta.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
		sta.sta.pmf_cfg.capable = true;
		wanted = 0;		/* the old link's loss (its own LINK_DOWN, reason 8) is not tried again */
		was_up = 0;
		esp_timer_stop(rejoin);
		esp_wifi_disconnect();
		err = esp_wifi_set_config(WIFI_IF_STA, &sta);
		wipe(&sta, sizeof(sta));
		wipe(c->psk, sizeof(c->psk));
		if (!err) {
			wanted = 1;
			link_to(NIC_LINK_JOINING, 0);
			err = esp_wifi_connect();
		}
		break;
	case NIC_OP_LEAVE:
		wanted = 0;
		esp_timer_stop(rejoin);
		err = esp_wifi_disconnect();
		memset(&sta, 0, sizeof(sta));	/* the stored passphrase goes with the link */
		esp_wifi_set_config(WIFI_IF_STA, &sta);
		break;
	case NIC_OP_STATUS:
		memset(&ap, 0, sizeof(ap));
		esp_wifi_sta_get_ap_info(&ap);
		fields[0] = regs->link;
		fields[1] = (uint8_t)ap.rssi;
		fields[2] = ap.primary;
		memcpy(fields + 3, ap.bssid, 6);
		fields[9] = (uint8_t)ap.authmode;
		fields[10] = (uint8_t)loss_reason;
		fields[11] = (uint8_t)(loss_reason >> 8);
		fields[12] = (uint8_t)losses;
		fields[13] = (uint8_t)(losses >> 8);
		*n = 14;
		break;
	default:
		err = -1;
	}
	return (int16_t)err;
}
