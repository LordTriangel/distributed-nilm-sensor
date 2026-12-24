/*
 * Tastenlogik und Seitentexte (ui_core).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/ztest.h>

#include "ui_core.h"

static struct ui_fsm f;
static char out[UI_ROWS][UI_COLS + 1];

/**
 * @brief Vor jedem Test: Anzeige aus, keine Taste gedrückt.
 *
 * @param[in] x unbenutzt
 */
static void before(void *x)
{
	ARG_UNUSED(x);
	memset(&f, 0, sizeof(f));
}

/**
 * @brief Taste 100 ms lang drücken.
 *
 * @param[in] k Taste
 * @param[in] t Beginn in ms
 * @return Aktion beim Loslassen
 */
static enum ui_action tap(enum ui_key k, int64_t t)
{
	zassert_equal(ui_key_event(&f, k, true, t), UI_NONE);
	return ui_key_event(&f, k, false, t + 100);
}

ZTEST(ui, test_pages_and_timeout)
{
	zassert_equal(tap(UI_KEY_NEXT, 1000), UI_REDRAW);
	zassert_true(f.on);
	zassert_equal(f.page, 0, "der erste Druck schaltet nur ein");
	for (int i = 1; i <= 4; i++) {
		zassert_equal(tap(UI_KEY_NEXT, 1000 + i * 500), UI_REDRAW);
		zassert_equal(f.page, i % 4);
	}
	zassert_equal(ui_tick(&f, 33099), UI_NONE);
	zassert_equal(ui_tick(&f, 33100), UI_OFF);
	zassert_false(f.on);
	zassert_equal(tap(UI_KEY_OK, 40000), UI_NONE, "OK allein schaltet nicht ein");
}

ZTEST(ui, test_ok_long_sends_only_on_radio_page)
{
	(void)tap(UI_KEY_NEXT, 0);
	(void)ui_key_event(&f, UI_KEY_OK, true, 1000);
	zassert_equal(ui_tick(&f, 2500), UI_NONE);
	(void)ui_key_event(&f, UI_KEY_OK, false, 2600);
	(void)tap(UI_KEY_NEXT, 3000);
	(void)ui_key_event(&f, UI_KEY_OK, true, 4000);
	zassert_equal(ui_tick(&f, 4900), UI_NONE);
	zassert_equal(ui_tick(&f, 5000), UI_SEND_NOW);
	zassert_equal(ui_tick(&f, 5100), UI_NONE, "nur einmal je Druck");
}

ZTEST(ui, test_storage_needs_both_keys_5s)
{
	(void)tap(UI_KEY_NEXT, 0);
	(void)tap(UI_KEY_NEXT, 500);
	(void)ui_key_event(&f, UI_KEY_OK, true, 1000);
	(void)ui_key_event(&f, UI_KEY_NEXT, true, 1500);
	zassert_equal(ui_tick(&f, 6499), UI_NONE);
	zassert_equal(ui_tick(&f, 6500), UI_STORAGE);
	zassert_equal(ui_tick(&f, 7000), UI_NONE);
	zassert_equal(ui_key_event(&f, UI_KEY_NEXT, false, 7100), UI_NONE);
	zassert_false(f.on);
}

/* Jede Zeile füllt die volle Breite, sonst bliebe auf dem OLED alter Text stehen */
ZTEST(ui, test_render)
{
	struct ui_data d = {
		.rms_ma = { 0, 30, 1234, 15999, 100000 }, .ch_enabled = 0x7F, .measuring = true,
		.state = "INBETRIEBNAHME", .net = "BETRIEB", .rssi_dbm = -71, .ack_age_s = 5,
		.sync_age_s = -1, .vbat_mv = 3805, .soc_pct = 59, .fill_pct = { 1, 2, 100 },
		.utc_s = 1766361599, .unit_id = 1, .cfg_ver = 3, .fw = "0.2.0", .boot_id = 0xAB,
	};

	for (uint8_t page = 0; page < UI_PAGES; page++) {
		ui_render(page, &d, out);
		for (unsigned int r = 0; r < UI_ROWS; r++) {
			zassert_equal(strlen(out[r]), UI_COLS, "Seite %u Zeile %u", page, r);
		}
	}
	ui_render(0, &d, out);
	zassert_str_equal(out[0], "1   0.00A       ");
	zassert_str_equal(out[1], "2   0.03A #     ");
	zassert_str_equal(out[3], "4  15.99A ######");
	zassert_str_equal(out[7], "8   aus         ");
	ui_render(1, &d, out);
	zassert_str_equal(out[2], "RSSI  -71 dBm   ");
	zassert_str_equal(out[4], "Pi    vor 5s    ");
	zassert_str_equal(out[5], "Zeit  nie       ");
	ui_render(2, &d, out);
	zassert_str_equal(out[1], "Akku 3.80V 59%  ");
	zassert_str_equal(out[7], "23:59:59 UTC    ");
	d.measuring = false;
	ui_render(2, &d, out);
	zassert_str_equal(out[3], "Anlauf noetig!  ");
	ui_render(0, &d, out);
	zassert_str_equal(out[0], "1    --         ");
}

ZTEST_SUITE(ui, NULL, NULL, before, NULL, NULL);
