/*
 * Simulator der Showcase im Browser: src/core als WebAssembly, dazu die
 * nachgebildeten Lasten. Bauen mit build.py.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "demo.h"

#define API(name) __attribute__((export_name(#name)))

#define N       80
#define BLK_US  20000u
#define LED_MS  300u

static struct meter m;
static struct app app;
static struct demo dem;
static struct keys keys;
static struct gfx_fb fb;
static struct app_sys sys = { .analog = APP_AN_OK, .vbat_mv = 3910, .soc_pct = 70, .ibat_ma = -19,
			      .temp_c = 23, .tariff_ct = 35, .fw = "0.1.0" };
static uint32_t ui_ms, led_until, ev_seen;
static uint64_t us;
static bool off;

/* ------------------------------------------------------------ libc */

void *memset(void *d, int c, size_t n)
{
	unsigned char *p = d;

	while (n-- > 0u) {
		*p++ = (unsigned char)c;
	}
	return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
	unsigned char *p = d;
	const unsigned char *q = s;

	while (n-- > 0u) {
		*p++ = *q++;
	}
	return d;
}

size_t strlen(const char *s)
{
	size_t n = 0;

	while (s[n] != '\0') {
		n++;
	}
	return n;
}

char *strcat(char *d, const char *s)
{
	memcpy(d + strlen(d), s, strlen(s) + 1u);
	return d;
}

int snprintf(char *d, size_t len, const char *f, ...)
{
	size_t n = 0;
	va_list ap;

#define PUT(c) do { if (n + 1u < len) { d[n] = (c); } n++; } while (0)
	va_start(ap, f);
	for (; *f != '\0'; f++) {
		char tmp[12];
		int width = 0, k = 0;
		unsigned int v;
		bool neg = false;

		if (*f != '%') {
			PUT(*f);
			continue;
		}
		f++;
		if (*f == '0') { /* Breite nur zusammen mit führender Null */
			f++;
			if (*f == '*') {
				width = va_arg(ap, int);
				f++;
			} else {
				width = *f++ - '0';
			}
		}
		if (*f == 's') {
			for (const char *s = va_arg(ap, const char *); *s != '\0'; s++) {
				PUT(*s);
			}
			continue;
		}
		if (*f == 'c') {
			PUT((char)va_arg(ap, int));
			continue;
		}
		if (*f == '%') {
			PUT('%');
			continue;
		}
		v = va_arg(ap, unsigned int);
		if (*f == 'd' && (int)v < 0) {
			neg = true;
			v = 0u - v;
		}
		do {
			tmp[k++] = (char)('0' + v % 10u);
			v /= 10u;
		} while (v != 0u);
		while (k < width && k < (int)sizeof(tmp)) {
			tmp[k++] = '0';
		}
		if (neg) {
			PUT('-');
		}
		while (k > 0) {
			PUT(tmp[--k]);
		}
	}
	va_end(ap);
#undef PUT
	if (len > 0u) {
		d[n < len ? n : len - 1u] = '\0';
	}
	return (int)n;
}

/* ------------------------------------------------------------ Ablauf */

/**
 * @brief Messung um ganze Blöcke zu 20 ms weiterrechnen.
 *
 * @param[in] blocks Zahl der Blöcke
 */
API(blocks) void web_blocks(uint32_t blocks)
{
	static int32_t x[N * MET_CH];

	while (!off && blocks-- > 0u) {
		demo_block(&dem, x);
		us += BLK_US;
		m.up_s = (uint32_t)(us / 1000000u);
		meter_block(&m, x, NULL, us - BLK_US, us);
	}
}

/**
 * @brief Einheit einschalten: Startbild, Bedienung von vorn.
 */
static void boot(void)
{
	memset(&keys, 0, sizeof(keys));
	app_init(&app, &m, ui_ms);
	ev_seen = m.ev_n;
	off = false;
}

/**
 * @brief Alles anlegen und einige Geräte vorab lernen, damit es gleich etwas zu erkennen gibt.
 */
API(init) void web_init(void)
{
	static const struct {
		uint8_t load, name;
	} known[] = { { DEMO_KETTLE, 0 }, { DEMO_VACUUM, 7 }, { DEMO_FRIDGE, 8 },
		      { DEMO_LAPTOP, 13 } };
	const struct meter_cfg cfg = { .fdata_mhz = 4000000, .n_block = N, .filter_delay_us = 413,
				       .lsb_ma = 0.00894f, .mains_v = 230.0f };

	meter_init(&m, &cfg, 0);
	demo_init(&dem, 4000.0f, N, cfg.lsb_ma, 0, false);
	web_blocks(50);
	for (uint32_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		demo_switch(&dem, (enum demo_load)known[i].load, true);
		web_blocks(150);
		(void)meter_learn(&m, m.ev_n, known[i].name);
		if (known[i].load != DEMO_LAPTOP) {
			demo_switch(&dem, (enum demo_load)known[i].load, false);
			web_blocks(150);
		}
	}
	meter_minmax_reset(&m);
	boot();
}

/**
 * @brief Befehl ausführen und Aufträge der Oberfläche erledigen.
 *
 * @param[in] k Befehl
 */
static void command(enum key_cmd k)
{
	uint32_t act;

	app_key(&app, k, &sys, ui_ms);
	act = app_actions(&app);
	if ((act & APP_ACT_DEMO) != 0u) {
		dem.script = !dem.script;
		dem.next_blk = dem.blocks + 50u;
		sys.demo = dem.script;
	}
	off = off || (act & APP_ACT_POWER) != 0u;
}

/**
 * @brief Taste drücken oder loslassen.
 *
 * @param[in] b Taste, enum key_btn
 * @param[in] down 1 = gedrückt
 */
API(key) void web_key(uint32_t b, uint32_t down)
{
	if (b >= KEY_BTNS) {
		return;
	}
	if (off) {
		if (b == KEY_BTN_OK && down != 0u) {
			boot();
			keys.used[b] = true; /* der weckende Druck bedient noch nichts */
		}
		return;
	}
	command(keys_event(&keys, (enum key_btn)b, down != 0u, ui_ms));
}

/**
 * @brief Bild zeichnen.
 *
 * @param[in] ms Zeit der Oberfläche in ms
 * @return Bildspeicher, 8 x 128 Byte, Bit 0 = oberste Zeile
 */
API(frame) const uint8_t *web_frame(uint32_t ms)
{
	ui_ms = ms;
	if (off) {
		gfx_clear(&fb);
		return fb.px[0];
	}
	command(keys_tick(&keys, ms));
	app.power_pct = keys_power_pct(&keys, ms);
	if (m.ev_n != ev_seen) {
		ev_seen = m.ev_n;
		led_until = ms + LED_MS;
	}
	app_render(&app, &sys, ms, &fb);
	return fb.px[0];
}

/**
 * @brief Seite direkt aufschlagen.
 *
 * @param[in] page Seite, enum app_page
 */
API(open) void web_open(uint32_t page)
{
	if (off || page >= APP_PAGES) {
		return;
	}
	app.pick = false;
	app.egg = false;
	app.page = (uint8_t)((page + APP_PAGES - 1u) % APP_PAGES);
	command(KEY_NEXT);
}

/**
 * @brief Verbraucher schalten.
 *
 * @param[in] l Verbraucher, enum demo_load
 * @param[in] on 1 = einschalten
 */
API(load) void web_load(uint32_t l, uint32_t on)
{
	if (l < DEMO_LOADS) {
		demo_switch(&dem, (enum demo_load)l, on != 0u);
	}
}

/**
 * @brief Zustand für die Seite außen herum.
 *
 * @return Bits 0 bis 5 Verbraucher, 8 bis 11 Seite, 12 grüne LED, 13 blaue LED, 14 ausgeschaltet
 */
API(state) uint32_t web_state(void)
{
	const struct meter_ev *e = meter_ev_get(&m, 0);
	uint32_t s = (uint32_t)app.page << 8 | (off ? 1u << 14 : 0u);

	for (uint32_t l = 0; l < DEMO_LOADS; l++) {
		s |= dem.want[l] ? 1u << l : 0u;
	}
	if (!off && ui_ms < led_until && e != NULL) {
		s |= e->rising ? 1u << 12 : 1u << 13;
	}
	return s;
}

/**
 * @brief Angezeigter Effektivwert.
 *
 * @return Strom in mA
 */
API(rms) float web_rms(void)
{
	return m.live.rms_ma;
}
