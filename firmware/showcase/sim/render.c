/*
 * Zeichnet alle Bildschirme am PC in Dateien, mit nachgebildeten Lasten und
 * demselben Code wie auf der Einheit. Aufruf und Umwandlung in PNG: render.py.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "demo.h"

#define N 80

static struct meter m;
static struct app app;
static struct demo dem;
static struct app_sys sys = { .analog = APP_AN_OK, .vbat_mv = 3910, .soc_pct = 70, .ibat_ma = -19,
			      .temp_c = 27, .tariff_ct = 35, .fw = "0.1.0" };
static uint32_t ms;
static uint64_t us;

/**
 * @brief Zeit laufen lassen: je 20 ms ein Block, dazu ein Bild.
 *
 * @param[in] dur Dauer in ms
 */
static void run(uint32_t dur)
{
	static int32_t x[N * 8];
	static struct gfx_fb fb;

	for (uint32_t t = 0; t < dur; t += 20u) {
		demo_block(&dem, x);
		us += 20000u;
		ms += 20u;
		m.up_s = ms / 1000u;
		meter_block(&m, x, NULL, us - 20000u, us);
		if (t % 100u == 0u) {
			app_render(&app, &sys, ms, &fb);
		}
	}
}

/**
 * @brief Aktuelles Bild als PBM schreiben.
 *
 * @param[in] dir Zielordner
 * @param[in] name Dateiname ohne Endung
 */
static void shot(const char *dir, const char *name)
{
	static struct gfx_fb fb;
	char path[512];
	FILE *f;

	app_render(&app, &sys, ms, &fb);
	(void)snprintf(path, sizeof(path), "%s/%s.pbm", dir, name);
	f = fopen(path, "w");
	if (f == NULL) {
		perror(path);
		return;
	}
	(void)fprintf(f, "P1\n%d %d\n", GFX_W, GFX_H);
	for (int y = 0; y < GFX_H; y++) {
		for (int x = 0; x < GFX_W; x++) {
			(void)fputs(gfx_get(&fb, x, y) ? "1 " : "0 ", f);
		}
		(void)fputc('\n', f);
	}
	(void)fclose(f);
}

/**
 * @brief Befehl geben.
 *
 * @param[in] k Befehl
 */
static void key(enum key_cmd k)
{
	app_key(&app, k, &sys, ms);
}

/**
 * @brief Nächste Seite aufschlagen und warten, bis Bewegung und Hinweis vorbei sind.
 */
static void next(void)
{
	key(KEY_NEXT);
	run(3000);
}

/**
 * @brief Verbraucher schalten, Ereignis abwarten.
 *
 * @param[in] l Verbraucher
 * @param[in] on einschalten
 */
static void sw(enum demo_load l, bool on)
{
	demo_switch(&dem, l, on);
	run(4000);
}

/**
 * @brief Letztes Ereignis unter dem richtigen Namen lernen, über die Namensliste.
 *
 * @param[in] l Verbraucher
 */
static void learn(enum demo_load l)
{
	static const uint8_t name[DEMO_LOADS] = { 0, 13, 7, 8, 11, 12 };

	key(KEY_OK_LONG);
	while (app.pick && app.pick_i != name[l]) {
		key(KEY_NEXT);
	}
	key(KEY_OK);
}

/**
 * @brief Alle Bilder erzeugen und die erkannten Ereignisse ausgeben.
 *
 * @param[in] argc Zahl der Argumente
 * @param[in] argv argv[1] = Zielordner
 * @return 0 oder 1 bei falschem Aufruf
 */
int main(int argc, char **argv)
{
	const struct meter_cfg cfg = { .fdata_mhz = 4000000, .n_block = N, .filter_delay_us = 413,
				       .lsb_ma = 0.00894f, .mains_v = 230.0f };
	const char *d = argc > 1 ? argv[1] : NULL;

	if (d == NULL) {
		(void)fprintf(stderr, "Aufruf: render <zielordner>\n");
		return 1;
	}
	meter_init(&m, &cfg, 0);
	demo_init(&dem, 4000.0f, N, cfg.lsb_ma, 0, false);
	app_init(&app, &m, 0);
	run(1400);
	shot(d, "00_start");
	run(600);
	run(300);
	shot(d, "01_zange_hinweis");
	run(4000);
	shot(d, "02_zange_leer");
	sys.analog = APP_AN_OFF;
	shot(d, "03_analog_aus");
	sys.analog = APP_AN_OK;
	demo_switch(&dem, DEMO_KETTLE, true);
	run(1000);
	shot(d, "04_meldung");
	run(6000);
	shot(d, "05_zange");
	next();
	shot(d, "06_welle");
	next();
	shot(d, "07_oberwellen");
	next();
	shot(d, "08_ereignis");
	key(KEY_OK_LONG);
	shot(d, "09_lernen");
	key(KEY_OK);
	for (int i = 0; i < 2; i++) {
		sw(DEMO_KETTLE, false);
		sw(DEMO_VACUUM, true);
		if (i == 0) {
			learn(DEMO_VACUUM);
		}
		sw(DEMO_KETTLE, true);
		sw(DEMO_VACUUM, false);
		sw(DEMO_FRIDGE, true);
		if (i == 0) {
			shot(d, "10_ereignis_kuehl");
			learn(DEMO_FRIDGE);
		}
		sw(DEMO_LAPTOP, true);
		if (i == 0) {
			learn(DEMO_LAPTOP);
		}
		sw(DEMO_FRIDGE, false);
		sw(DEMO_KETTLE, false);
		sw(DEMO_LAPTOP, false);
		sw(DEMO_LED, true);
		if (i == 0) {
			shot(d, "11_ereignis_led");
			learn(DEMO_LED);
		}
		sw(DEMO_LED, false);
		sw(DEMO_BULB, true);
		if (i == 0) {
			learn(DEMO_BULB);
		}
		sw(DEMO_BULB, false);
		sw(DEMO_KETTLE, true);
	}
	sw(DEMO_KETTLE, false);
	sw(DEMO_KETTLE, true);
	shot(d, "12_ereignis_erkannt");
	sw(DEMO_LAPTOP, true);
	next();
	shot(d, "13_geraete");
	next();
	shot(d, "14_verlauf");
	next();
	run(4000);
	shot(d, "15_netz");
	next();
	shot(d, "16_leistung");
	next();
	shot(d, "17_kanaele");
	next();
	shot(d, "18_akku");
	key(KEY_BOTH);
	shot(d, "19_fest");
	key(KEY_BOTH);
	sw(DEMO_KETTLE, false);
	next();
	next();
	shot(d, "20_welle_netzteil");
	next();
	shot(d, "21_oberwellen_netzteil");
	app.power_pct = 60;
	shot(d, "22_aus");
	for (uint32_t i = m.ev_n < MET_EV ? m.ev_n : MET_EV; i-- > 0u;) {
		const struct meter_ev *e = meter_ev_get(&m, i);

		(void)printf("%2u %c %7.0f -> %7.0f mA Spitze %6.0f  %5u ms  amp %6.0f thd %.2f "
			     "stoß %4.1f  %-14s %s %u%%\n", e->seq, e->rising ? '+' : '-',
			     (double)e->pre_ma, (double)e->post_ma, (double)e->peak_ma, e->dur_ms,
			     (double)e->sig.amp_ma, (double)e->sig.thd, (double)e->sig.inrush,
			     sig_class_str(sig_classify(&e->sig)),
			     e->dev >= 0 ? sig_name(e->dev_name) : "-", e->match_pct);
	}
	(void)printf("Netz %.3f Hz, nachgebildet %.3f Hz; RMS %.1f mA; Zustand %zu Byte\n",
		     (double)m.freq_hz, 50.0 + (double)dem.df, (double)m.live.rms_ma, sizeof(m));
	return 0;
}
