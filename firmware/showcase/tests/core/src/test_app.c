/*
 * Tasten, Zahlenformat und Seiten.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/ztest.h>

#include "app.h"
#include "demo.h"

static struct meter m;
static struct app a;
static struct keys k;
static struct gfx_fb fb;
static struct app_sys sys;

/**
 * @brief Vor jedem Test: Startbild vorbei, Analogteil läuft, nichts gemessen.
 *
 * @param[in] x unbenutzt
 */
static void before(void *x)
{
	const struct meter_cfg cfg = { .fdata_mhz = 4000000, .n_block = 80, .filter_delay_us = 413,
				       .lsb_ma = 0.00894f, .mains_v = 230.0f };

	ARG_UNUSED(x);
	memset(&k, 0, sizeof(k));
	meter_init(&m, &cfg, 0);
	app_init(&a, &m, 0);
	sys = (struct app_sys){ .analog = APP_AN_OK, .soc_pct = 255, .tariff_ct = 35, .fw = "0" };
	app_render(&a, &sys, 5000, &fb);
}

ZTEST(app, test_keys)
{
	/* kurz, lang */
	zassert_equal(keys_event(&k, KEY_BTN_NEXT, true, 0), KEY_NONE);
	zassert_equal(keys_event(&k, KEY_BTN_NEXT, false, 100), KEY_NEXT);
	(void)keys_event(&k, KEY_BTN_OK, true, 1000);
	zassert_equal(keys_tick(&k, 1599), KEY_NONE);
	zassert_equal(keys_tick(&k, 1600), KEY_OK_LONG);
	zassert_equal(keys_event(&k, KEY_BTN_OK, false, 1700), KEY_NONE, "nur einmal je Druck");
	/* beide kurz: erst beim Loslassen der zweiten, kein NEXT oder OK dazu */
	(void)keys_event(&k, KEY_BTN_NEXT, true, 2000);
	(void)keys_event(&k, KEY_BTN_OK, true, 2050);
	zassert_equal(keys_tick(&k, 2900), KEY_NONE);
	zassert_equal(keys_event(&k, KEY_BTN_NEXT, false, 3000), KEY_NONE);
	zassert_equal(keys_event(&k, KEY_BTN_OK, false, 3050), KEY_BOTH);
	/* beide lang: ausschalten */
	(void)keys_event(&k, KEY_BTN_NEXT, true, 4000);
	(void)keys_event(&k, KEY_BTN_OK, true, 4100);
	zassert_equal(keys_power_pct(&k, 5600), 50);
	zassert_equal(keys_tick(&k, 7099), KEY_NONE);
	zassert_equal(keys_tick(&k, 7100), KEY_POWER);
	zassert_equal(keys_event(&k, KEY_BTN_OK, false, 7200), KEY_NONE);
	zassert_equal(keys_event(&k, KEY_BTN_NEXT, false, 7300), KEY_NONE);
	/* ein Taster für alles */
	(void)keys_event(&k, KEY_BTN_XIAO, true, 8000);
	zassert_equal(keys_event(&k, KEY_BTN_XIAO, false, 8200), KEY_NEXT);
	(void)keys_event(&k, KEY_BTN_XIAO, true, 9000);
	zassert_equal(keys_event(&k, KEY_BTN_XIAO, false, 9700), KEY_OK);
	(void)keys_event(&k, KEY_BTN_XIAO, true, 10000);
	zassert_equal(keys_tick(&k, 11300), KEY_OK_LONG);
}

ZTEST(app, test_format)
{
	static const struct {
		float ma;
		const char *txt;
	} t[] = { { 0.0f, "0,0 mA" },     { 1.26f, "1,3 mA" },   { 99.96f, "100 mA" },
		  { 999.4f, "999 mA" },   { 999.6f, "1,00 A" },  { 8310.0f, "8,31 A" },
		  { 9996.0f, "10,0 A" },  { 52000.0f, "52,0 A" }, { -45.2f, "-45,2 mA" } };
	char b[16];

	for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
		app_fmt_amp(b, t[i].ma);
		zassert_str_equal(b, t[i].txt);
	}
	app_fmt_num(b, -0.004f, 2);
	zassert_str_equal(b, "0,00");
	app_fmt_num(b, 49.9871f, 3);
	zassert_str_equal(b, "49,987");
}

ZTEST(app, test_page_cycle)
{
	for (uint32_t i = 1; i <= APP_PAGES; i++) {
		app_key(&a, KEY_NEXT, &sys, 6000 + i * 1000);
		app_render(&a, &sys, 6500 + i * 1000, &fb);
		zassert_equal(a.page, i % APP_PAGES);
	}
	app_key(&a, KEY_BACK, &sys, 30000);
	zassert_equal(a.page, APP_PAGES - 1);
}

ZTEST(app, test_actions)
{
	app_key(&a, KEY_POWER, &sys, 6000);
	zassert_equal(app_actions(&a), APP_ACT_POWER);
	zassert_equal(app_actions(&a), 0);
	/* ohne Analogteil bietet jede Messseite den Demobetrieb an, statt etwas zu verstellen */
	sys.analog = APP_AN_OFF;
	app_key(&a, KEY_OK_LONG, &sys, 7000);
	zassert_equal(app_actions(&a), APP_ACT_DEMO);
	zassert_equal(m.null_ma[0], 0.0f);
}

/* Ein Tag mit allen Lasten, jede Seite in jedem Zustand: nichts darf abstürzen */
ZTEST(app, test_render_all)
{
	static const enum key_cmd cmds[] = { KEY_OK, KEY_OK_LONG, KEY_NEXT, KEY_OK, KEY_NEXT,
					     KEY_OK_LONG, KEY_NEXT, KEY_BACK, KEY_NEXT, KEY_BOTH,
					     KEY_BOTH };
	static struct demo d;
	static int32_t x[80 * 8];
	uint32_t ms = 6000;
	uint64_t us = 0;

	demo_init(&d, 4000.0f, 80, 0.00894f, 0, true);
	for (uint32_t i = 0; i < 9000u; i++) {
		demo_block(&d, x);
		us += 20000u;
		ms += 20u;
		m.up_s = ms / 1000u;
		meter_block(&m, x, NULL, us - 20000u, us);
		if (i % 5u == 0u) {
			app_render(&a, &sys, ms, &fb);
		}
		if (i % 37u == 0u) {
			app_key(&a, cmds[(i / 37u) % ARRAY_SIZE(cmds)], &sys, ms);
		}
	}
	zassert_true(m.ev_n > 20u, "%u Ereignisse", m.ev_n);
}

ZTEST_SUITE(app, NULL, NULL, before, NULL, NULL);
