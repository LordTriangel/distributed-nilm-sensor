/*
 * Umsetzung zu pages.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * Aufteilung jeder Seite: Zeilen 0 bis 6 Kopf, Zeile 8 Linie mit der Lage der
 * Seite, ab Zeile 10 Inhalt.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "pages.h"

#define TOP      10             /* erste Zeile des Inhalts */
#define SQRT2_F  1.41421356f
#define TWO_PI   6.28318531f
#define UP       "\xE2\x96\xB2" /* Dreieck nach oben */
#define DOWN     "\xE2\x96\xBC"
#define DOT_ON   "\xE2\x97\x8F"
#define DOT_OFF  "\xE2\x97\x8B"
#define APPROX   "\xE2\x89\x88"
#define ATMOST   "\xE2\x89\xA4"

static const struct {
	const char *title, *hint;
} info[APP_PAGES] = {
	[PAGE_CLAMP] = { "ZANGE", "OK Halten  lang Null" },
	[PAGE_SCOPE] = { "WELLENFORM", "OK Halten  lang Sinus" },
	[PAGE_HARM] = { "OBERWELLEN", "OK linear/dB" },
	[PAGE_EVENT] = { "EREIGNIS", "OK ältere  lang Lernen" },
	[PAGE_DEVS] = { "GERÄTE", "OK wählen lang Vergessen" },
	[PAGE_TREND] = { "VERLAUF", "OK Zeitraum" },
	[PAGE_GRID] = { "NETZ", "Netzfrequenz aus Strom" },
	[PAGE_ENERGY] = { "LEISTUNG", "OK lang: Zähler auf 0" },
	[PAGE_CHANS] = { "KANÄLE", "OK nächster  lang Auto" },
	[PAGE_BATT] = { "AKKU", "OK Helligkeit  lang Demo" },
};

const char *page_hint(uint8_t page)
{
	return info[page].hint;
}

/**
 * @brief Zahl auf einen Bereich begrenzen.
 *
 * @param[in] v Zahl
 * @param[in] lo kleinster Wert
 * @param[in] hi größter Wert
 * @return begrenzte Zahl
 */
static int clampi(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/**
 * @brief Dauer als "12 s", "3:05" oder "1:02:03" formatieren.
 *
 * @param[out] buf Ziel, mindestens 16 Byte
 * @param[in] s Dauer in s
 */
static void fmt_time(char *buf, uint32_t s)
{
	unsigned int h = (unsigned int)(s / 3600u % 10000u), m = (unsigned int)(s / 60u % 60u);
	unsigned int r = (unsigned int)(s % 60u);

	if (s < 60u) {
		(void)snprintf(buf, 16, "%u s", r);
	} else if (h == 0u) {
		(void)snprintf(buf, 16, "%u:%02u", m, r);
	} else {
		(void)snprintf(buf, 16, "%u:%02u:%02u", h, m, r);
	}
}

/**
 * @brief Akkusymbol zeichnen; beim Laden läuft die Füllung nach oben.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] x linke Spalte
 * @param[in] y oberste Zeile
 * @param[in] w Breite ohne Pol
 * @param[in] h Höhe
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
static void battery(struct gfx_fb *fb, int x, int y, int w, int h, const struct app_sys *sys,
		    uint32_t now)
{
	int pad = h > 10 ? 3 : 2, in = w - 2 * pad;
	int fill = sys->soc_pct <= 100u ? in * sys->soc_pct / 100 : 0;

	if (sys->charging) {
		fill = in * (int)(now / 250u % 6u) / 5;
	} else if (sys->usb) {
		fill = in;
	}
	gfx_rect(fb, x, y, w, h, GFX_ON);
	gfx_fill(fb, x + w, y + h / 3, h > 10 ? 3 : 1, h - 2 * (h / 3), GFX_ON);
	gfx_fill(fb, x + pad, y + pad, fill, h - 2 * pad, GFX_ON);
}

/**
 * @brief Kopfzeile: Titel, Zustände, Akku, Linie mit der Lage der Seite.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] page Seite
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
static void header(struct gfx_fb *fb, const struct app *a, uint8_t page,
		   const struct app_sys *sys, uint32_t now)
{
	int x = 112, seg = GFX_W / (int)APP_PAGES;

	(void)gfx_text(fb, &font_s, 0, 0, info[page].title, GFX_ON);
	battery(fb, 114, 0, 13, 7, sys, now);
	if (sys->demo) {
		gfx_text_r(fb, &font_s, x, 0, "DEMO", GFX_ON);
		x -= 23;
	}
	if (a->hold && (page == PAGE_CLAMP || page == PAGE_SCOPE)) {
		gfx_fill(fb, x - 23, 0, 22, 7, GFX_ON);
		gfx_text_r(fb, &font_s, x - 1, 0, "HOLD", GFX_OFF);
	}
	for (int i = 0; i < GFX_W; i += 2) {
		gfx_px(fb, i, 8, GFX_ON);
	}
	gfx_fill(fb, 4 + page * seg, 7, seg, 2, GFX_ON);
}

/**
 * @brief Waagrechte gepunktete Linie.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] y Zeile
 * @param[in] step Abstand der Punkte
 */
static void dots(struct gfx_fb *fb, int y, int step)
{
	for (int x = 0; x < GFX_W; x += step) {
		gfx_px(fb, x, y, GFX_ON);
	}
}

/**
 * @brief Nächstgrößere runde Skala.
 *
 * @param[in] v Wert in mA
 * @param[out] txt Skala als Text, mindestens 16 Byte
 * @return Skala in mA, mindestens 10 mA
 */
static float scale_for(float v, char *txt)
{
	static const float step[] = { 1.0f, 1.5f, 2.0f, 3.0f, 5.0f, 7.0f };
	float dec = 10.0f, s = dec;

	for (uint32_t i = 1; s < v && i < 36u; i++) {
		dec *= i % 6u == 0u ? 10.0f : 1.0f;
		s = dec * step[i % 6u];
	}
	/* 1,5 A braucht eine Stelle, alle anderen Skalen sind ganze Zahlen */
	app_fmt_num(txt, s >= 999.0f ? s / 1000.0f : s, s > 1499.0f && s < 1501.0f ? 1 : 0);
	(void)strcat(txt, s >= 999.0f ? " A" : " mA");
	return s;
}

/* ------------------------------------------------------------ Seiten */

/**
 * @brief Lage eines Stroms auf dem logarithmischen Balken von 10 mA bis 50 A.
 *
 * @param[in] ma Strom in mA
 * @return Spalte 0 bis 127
 */
static int log_x(float ma)
{
	return ma <= 10.0f ? 0 : clampi((int)(log10f(ma / 10.0f) * 127.0f / 3.699f), 0, 127);
}

/**
 * @brief Seite ZANGE: großer Effektivwert, Balken, Minimum, Maximum, Scheitelfaktor, Frequenz.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in,out] a Zustand der Bedienung
 * @param[in] now Zeit in ms
 */
static void draw_clamp(struct gfx_fb *fb, struct app *a, uint32_t now)
{
	const struct meter_live *l = a->hold ? &a->held : &a->m->live;
	float ma = l->rms_ma, v;
	char b[16], s[40];

	/* ruhige Last: das 1-s-Mittel zappelt weniger */
	if (fabsf(ma - l->avg_ma) < 0.02f * ma + 0.3f) {
		ma = l->avg_ma;
	}
	a->amp_unit = ma >= (a->amp_unit ? 950.0f : 999.5f);
	v = a->amp_unit ? ma / 1000.0f : ma;
	app_fmt_num(b, v, a->amp_unit ? 2 : v < 99.95f ? 1 : 0);
	gfx_text_r(fb, &font_xl, 86, TOP, b, GFX_ON);
	(void)gfx_text(fb, &font_l, 91, 18, a->amp_unit ? "A" : "mA", GFX_ON);
	(void)snprintf(s, sizeof(s), "CH%u%s", a->m->ch + 1u,
		       a->m->null_ma[a->m->ch] > 0.0f ? " \xCE\x94" : "");
	gfx_text_r(fb, &font_s, 128, TOP + 1, s, GFX_ON);

	gfx_fill(fb, 0, 43, log_x(l->rms_ma) + 1, 5, GFX_ON);
	gfx_fill(fb, log_x(l->max_ma), 42, 1, 7, GFX_ON);
	for (float t = 100.0f; t < 20000.0f; t *= 10.0f) {
		gfx_fill(fb, log_x(t), 45, 1, 1, GFX_INV);
	}
	dots(fb, 48, 4);

	if (l->clip) {
		if (now / 300u % 2u) {
			gfx_fill(fb, 0, 50, GFX_W, 14, GFX_ON);
			gfx_text_c(fb, &font_s, 53, "ÜBERSTEUERT", GFX_OFF);
		}
		return;
	}
	if (l->min_ma < 1e8f) {
		app_fmt_amp(b, l->min_ma);
		(void)snprintf(s, sizeof(s), "min %s", b);
		(void)gfx_text(fb, &font_s, 0, 50, s, GFX_ON);
		app_fmt_amp(b, l->max_ma);
		(void)snprintf(s, sizeof(s), "max %s", b);
		gfx_text_r(fb, &font_s, 128, 50, s, GFX_ON);
	}
	if (l->cf > 0.0f) {
		app_fmt_num(b, l->cf, 2);
		(void)snprintf(s, sizeof(s), "Scheitel %s", b);
		(void)gfx_text(fb, &font_s, 0, 57, s, GFX_ON);
	}
	if (a->m->freq_ok) {
		app_fmt_num(b, a->m->freq_hz, 2);
		(void)snprintf(s, sizeof(s), "%s Hz", b);
		gfx_text_r(fb, &font_s, 128, 57, s, GFX_ON);
	}
}

/**
 * @brief Seite WELLENFORM: zwei Netzperioden, wahlweise mit der Grundschwingung zum Vergleich.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
static void draw_scope(struct gfx_fb *fb, const struct app *a)
{
	const struct meter_live *l = a->hold ? &a->held : &a->m->live;
	const int mid = 36, half = 26;
	float top = 0.0f, sc;
	char b[16], s[24];
	int y0 = 0;

	for (uint32_t i = 0; i < MET_SCOPE_W; i++) {
		top = fmaxf(top, fabsf(l->scope[i]));
	}
	sc = scale_for(top, b);
	(void)snprintf(s, sizeof(s), "\xC2\xB1%s", b);
	dots(fb, mid, 4);
	for (int x = 32; x < GFX_W; x += 32) {
		for (int y = TOP; y < GFX_H; y += 4) {
			gfx_px(fb, x, y, GFX_ON);
		}
	}
	if (a->scope_ref) {
		for (int x = 0; x < GFX_W; x += 3) {
			float r = l->h_ma[0] * SQRT2_F * sinf(TWO_PI * (float)x / 64.0f);

			gfx_px(fb, x, mid - (int)lrintf(r / sc * (float)half), GFX_ON);
		}
	}
	for (int x = 0; x < GFX_W; x++) {
		int y = mid - (int)lrintf(l->scope[x] / sc * (float)half);

		if (x > 0) {
			gfx_line(fb, x - 1, y0, x, y, GFX_ON);
		}
		y0 = y;
	}
	gfx_fill(fb, 0, TOP, gfx_text_w(&font_s, s) + 1, 8, GFX_OFF);
	(void)gfx_text(fb, &font_s, 0, TOP, s, GFX_ON);
	app_fmt_amp(b, l->rms_ma);
	gfx_fill(fb, 127 - gfx_text_w(&font_s, b), 56, 40, 8, GFX_OFF);
	gfx_text_r(fb, &font_s, 128, 57, b, GFX_ON);
}

/**
 * @brief Seite OBERWELLEN: Balken der Harmonischen 1 bis 15, bezogen auf die größte.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
static void draw_harm(struct gfx_fb *fb, const struct app *a)
{
	const struct meter_live *l = &a->m->live;
	const int base = 54, hmax = base - TOP - 1;
	float ref = 1.0f;
	char b[16], s[24];

	for (uint32_t i = 0; i < MET_H; i++) {
		ref = fmaxf(ref, l->h_ma[i]);
	}
	for (uint32_t i = 0; i < MET_H; i++) {
		float r = l->h_ma[i] / ref;
		int x = (int)i * 8 + 4, h;

		if (a->harm_db) { /* 0 bis -60 dB */
			r = r > 0.001f ? 1.0f + log10f(r) / 3.0f : 0.0f;
		}
		h = l->thd > 0.0f ? (int)lrintf(r * (float)hmax) : 0;
		gfx_fill(fb, x, base - h, 5, h, GFX_ON);
		if (i % 2u == 0u) {
			(void)snprintf(s, sizeof(s), "%u", (unsigned int)i + 1u);
			(void)gfx_text(fb, &font_s, x + 2 - gfx_text_w(&font_s, s) / 2, 57, s, GFX_ON);
		}
	}
	gfx_fill(fb, 0, base, GFX_W, 1, GFX_ON);
	if (l->thd <= 0.0f) {
		gfx_text_c(fb, &font_s, 28, "zu wenig Strom", GFX_ON);
		return;
	}
	app_fmt_num(b, l->thd * 100.0f, l->thd < 0.1f ? 1 : 0);
	(void)snprintf(s, sizeof(s), "THD %s %%", b);
	gfx_fill(fb, 126 - gfx_text_w(&font_s, s), TOP, 60, 9, GFX_OFF);
	gfx_text_r(fb, &font_s, 128, TOP + 1, s, GFX_ON);
	if (a->harm_db) {
		gfx_fill(fb, 84, TOP + 9, 44, 8, GFX_OFF);
		gfx_text_r(fb, &font_s, 128, TOP + 10, "0..-60 dB", GFX_ON);
	}
}

/**
 * @brief Bezeichnung eines Ereignisses: erkanntes Gerät oder Vermutung.
 *
 * @param[out] s Text
 * @param[in] len Größe von s
 * @param[in] ev Ereignis
 */
static void ev_label(char *s, size_t len, const struct meter_ev *ev)
{
	if (ev->dev >= 0) {
		(void)snprintf(s, len, "%s %u%%", sig_name(ev->dev_name), ev->match_pct);
	} else {
		enum sig_class c = sig_classify(&ev->sig);

		(void)snprintf(s, len, c == SIG_UNKNOWN ? "%s" : "%s?", sig_class_str(c));
	}
}

/**
 * @brief Sprunghöhe mit Vorzeichen formatieren.
 *
 * @param[out] s Text, mindestens 20 Byte
 * @param[in] ev Ereignis
 */
static void ev_step(char s[20], const struct meter_ev *ev)
{
	char b[16];

	app_fmt_amp(b, fabsf(ev->post_ma - ev->pre_ma));
	(void)snprintf(s, 20, "%c%s", ev->rising ? '+' : '-', b);
}

/**
 * @brief Seite EREIGNIS: Sprunghöhe, Gerät, Stromverlauf, Pegel, Spitze, Dauer.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] now Zeit in ms
 */
static void draw_event(struct gfx_fb *fb, const struct app *a, uint32_t now)
{
	const struct meter_ev *ev = meter_ev_get(a->m, a->ev_back);
	const int mid = 46, half = 9;
	char b[16], c[16], s[48];
	uint32_t n;

	if (ev == NULL) {
		int r = (int)(now / 40u % 32u);

		gfx_text_c(fb, &font_s, 17, "Warte auf Schaltvorgang", GFX_ON);
		for (int x = 0; x < GFX_W; x++) { /* Puls läuft über die Grundlinie */
			int d = x - r * 5 + 16;
			int y = d > 0 && d < 16 ? (int)(10.0f * sinf((float)d * 0.785f) *
							(1.0f - (float)d / 16.0f)) : 0;

			gfx_px(fb, x, 42 - y, GFX_ON);
		}
		return;
	}
	ev_step(s, ev);
	(void)gfx_text(fb, &font_s, 0, 15, ev->rising ? UP : DOWN, GFX_ON);
	(void)gfx_text(fb, &font_m, 8, TOP + 1, s, GFX_ON);
	n = a->m->ev_n < MET_EV ? a->m->ev_n : MET_EV;
	(void)snprintf(s, sizeof(s), "%u/%u", a->ev_back + 1u, (unsigned int)n);
	gfx_text_r(fb, &font_s, 128, TOP + 1, s, GFX_ON);
	fmt_time(b, a->m->up_s - ev->t_s);
	(void)snprintf(s, sizeof(s), "vor %s", b);
	gfx_text_r(fb, &font_s, 128, TOP + 9, s, GFX_ON);
	ev_label(s, sizeof(s), ev);
	(void)gfx_text(fb, &font_s, 0, 28, s, GFX_ON);
	if (ev->has_thumb) {
		for (int x = 0; x < GFX_W; x++) {
			int y1 = mid - ev->hi[x] * half / 127, y2 = mid - ev->lo[x] * half / 127;

			gfx_fill(fb, x, y1, 1, y2 - y1 + 1, GFX_ON);
		}
		gfx_fill(fb, ev->mark, mid - half - 1, 1, 1, GFX_ON);
		gfx_fill(fb, ev->mark, mid + half + 1, 1, 1, GFX_ON);
	}
	app_fmt_amp(b, ev->peak_ma);
	if (ev->dur_ms == DET_DUR_TIMEOUT) {
		(void)snprintf(c, sizeof(c), "> 5 s");
	} else {
		(void)snprintf(c, sizeof(c), "%u ms", ev->dur_ms);
	}
	(void)snprintf(s, sizeof(s), "Spitze %s", b);
	(void)gfx_text(fb, &font_s, 0, 57, s, GFX_ON);
	gfx_text_r(fb, &font_s, 128, 57, c, GFX_ON);
}

/**
 * @brief Seite GERÄTE: gelernte Geräte mit Zustand, Strom und Zahl der Einschaltungen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
static void draw_devs(struct gfx_fb *fb, const struct app *a)
{
	uint8_t idx[SIG_DEVS];
	int n = 0, sel = 0, top;
	char b[16], s[40];
	const struct sig_dev *d;

	for (uint8_t i = 0; i < SIG_DEVS; i++) {
		if (a->m->dev[i].used) {
			sel = i == a->dev_sel ? n : sel;
			idx[n++] = i;
		}
	}
	if (n == 0) {
		gfx_text_c(fb, &font_s, 14, "Noch nichts gelernt.", GFX_ON);
		gfx_text_c(fb, &font_s, 28, "Gerät einschalten, dann", GFX_ON);
		gfx_text_c(fb, &font_s, 37, "auf der Seite EREIGNIS", GFX_ON);
		gfx_text_c(fb, &font_s, 46, "OK lang drücken.", GFX_ON);
		return;
	}
	top = clampi(sel - 3, 0, n);
	for (int r = 0; r < 4 && top + r < n; r++) {
		int y = TOP + 1 + r * 10;
		bool on = top + r == sel;
		enum gfx_col c = on ? GFX_OFF : GFX_ON;

		d = &a->m->dev[idx[top + r]];
		if (on) {
			gfx_fill(fb, 0, y - 1, GFX_W, 9, GFX_ON);
		}
		(void)gfx_text(fb, &font_s, 1, y, d->on ? DOT_ON : DOT_OFF, c);
		(void)gfx_text(fb, &font_s, 9, y, sig_name(d->name), c);
		app_fmt_amp(b, d->s.amp_ma);
		gfx_text_r(fb, &font_s, 107, y, b, c);
		(void)snprintf(s, sizeof(s), "%u\xC3\x97", d->count);
		gfx_text_r(fb, &font_s, 127, y, s, c);
	}
	d = &a->m->dev[idx[sel]];
	fmt_time(b, d->on_s + (d->on ? a->m->up_s - d->since_s : 0u));
	(void)snprintf(s, sizeof(s), "%s  Laufzeit %s", d->on ? "läuft" : "aus", b);
	(void)gfx_text(fb, &font_s, 0, 56, s, GFX_ON);
}

/**
 * @brief Seite VERLAUF: Effektivwert über 2, 15 oder 60 Minuten mit Marken der Ereignisse.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
static void draw_trend(struct gfx_fb *fb, const struct app *a)
{
	static const struct {
		uint8_t s_per_px;
		const char *name;
	} z[] = { { 1, "2 min" }, { 7, "15 min" }, { 28, "60 min" } };
	const struct meter *m = a->m;
	uint32_t step = z[a->zoom].s_per_px;
	uint32_t have = m->trend_n < MET_TREND ? m->trend_n : MET_TREND;
	const int base = 62, hmax = base - 22;
	float top = 1.0f, sc;
	char b[16], scale[16];

	for (uint32_t i = 0; i < have && i < step * GFX_W; i++) {
		top = fmaxf(top, m->trend[(m->trend_n - 1u - i) % MET_TREND]);
	}
	sc = scale_for(top, scale);
	for (uint32_t col = 0; col < GFX_W; col++) {
		float lo = 1e9f, hi = -1.0f;
		uint8_t ev = 0;
		int x = GFX_W - 1 - (int)col, y1, y2;

		/* Gruppen an festen Sekunden ausrichten, sonst flimmert die Kurve beim Laufen */
		for (uint32_t i = 0; i < step; i++) {
			uint32_t back = col * step + i + 1u;

			if (back > have) {
				break;
			}
			lo = fminf(lo, m->trend[(m->trend_n - back) % MET_TREND]);
			hi = fmaxf(hi, m->trend[(m->trend_n - back) % MET_TREND]);
			ev |= m->trend_ev[(m->trend_n - back) % MET_TREND];
		}
		if (hi < 0.0f) {
			break;
		}
		y1 = base - (int)lrintf(hi / sc * (float)hmax);
		y2 = base - (int)lrintf(lo / sc * (float)hmax);
		gfx_fill(fb, x, y1, 1, y2 - y1 + 1, GFX_ON);
		for (int y = y2 + 1; y < base; y++) {
			if ((x + 2 * y) % 4 == 0) {
				gfx_px(fb, x, y, GFX_ON);
			}
		}
		if (ev) {
			gfx_fill(fb, x, 19, 1, 3, GFX_ON);
		}
	}
	gfx_fill(fb, 0, base + 1, GFX_W, 1, GFX_ON);
	(void)gfx_text(fb, &font_s, 0, TOP + 1, scale, GFX_ON);
	gfx_text_c(fb, &font_s, TOP + 1, z[a->zoom].name, GFX_ON);
	app_fmt_amp(b, m->live.avg_ma);
	gfx_text_r(fb, &font_s, 128, TOP + 1, b, GFX_ON);
}

/**
 * @brief Seite NETZ: Netzfrequenz groß, Zeiger von -100 bis +100 mHz, Deutung.
 *
 * Bis 10 mHz Abweichung greift die Primärregelung im europäischen Verbundnetz nicht ein
 * [prüfen, übliche Angabe der Übertragungsnetzbetreiber].
 *
 * @param[in,out] fb Bildspeicher
 * @param[in,out] a Zustand der Bedienung
 */
static void draw_grid(struct gfx_fb *fb, struct app *a)
{
	const struct meter *m = a->m;
	float d;
	char b[16];
	int x;

	if (!m->freq_ok) {
		gfx_text_c(fb, &font_l, 14, "--,---", GFX_ON);
		gfx_text_c(fb, &font_s, 44, "Braucht eine laufende", GFX_ON);
		gfx_text_c(fb, &font_s, 53, "Last ab 20 mA.", GFX_ON);
		a->needle = 0.0f;
		return;
	}
	app_fmt_num(b, m->freq_hz, 3);
	(void)gfx_text(fb, &font_xl, 6, TOP, b, GFX_ON);
	(void)gfx_text(fb, &font_m, 102, 24, "Hz", GFX_ON);
	d = (m->freq_hz - 50.0f) * 1000.0f;
	a->needle += 0.25f * (d - a->needle);
	for (int i = -100; i <= 100; i += 10) {
		x = 64 + i * 60 / 100;
		gfx_fill(fb, x, 52, 1, i % 50 == 0 ? 4 : 2, GFX_ON);
	}
	gfx_fill(fb, 58, 54, 13, 1, GFX_ON); /* Bereich ohne Regelung */
	x = clampi(64 + (int)lrintf(a->needle * 0.6f), 2, 125);
	for (int i = 0; i < 5; i++) {
		gfx_fill(fb, x - 4 + i, 45 + i, 9 - 2 * i, 1, GFX_ON);
	}
	gfx_text_c(fb, &font_s, 57,
		   fabsf(d) <= 10.0f ? "im Gleichgewicht" :
		   d < 0.0f ? "mehr Last als Erzeugung" : "mehr Erzeugung als Last", GFX_ON);
}

/**
 * @brief Seite LEISTUNG: geschätzte Scheinleistung, Energie und Kosten.
 *
 * Ohne Spannungsmessung ist nur die Scheinleistung bei angenommener Netzspannung möglich. Die
 * Wirkarbeit liegt darunter oder ist gleich, deshalb "höchstens".
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] sys Werte des Geräts
 */
static void draw_energy(struct gfx_fb *fb, const struct app *a, const struct app_sys *sys)
{
	const struct meter *m = a->m;
	float va = m->live.avg_ma * m->cfg.mains_v / 1000.0f, kwh = (float)(m->vah / 1000.0);
	float eur = (float)sys->tariff_ct / 100.0f;
	char b[16], c[16], s[48];
	int x;

	app_fmt_num(b, va >= 999.5f ? va / 1000.0f : va, va >= 999.5f ? 2 : va < 9.95f ? 1 : 0);
	x = gfx_text(fb, &font_m, 0, 16, "~", GFX_ON);
	x = gfx_text(fb, &font_l, x + 2, TOP, b, GFX_ON);
	(void)gfx_text(fb, &font_l, x + 6, TOP, va >= 999.5f ? "kVA" : "VA", GFX_ON);
	(void)snprintf(s, sizeof(s), "geschätzt mit %d V", (int)lrintf(m->cfg.mains_v));
	(void)gfx_text(fb, &font_s, 0, 35, s, GFX_ON);
	app_fmt_num(b, kwh, kwh < 10.0f ? 3 : 1);
	fmt_time(c, m->up_s - m->energy_s0);
	(void)snprintf(s, sizeof(s), ATMOST " %s kWh", b);
	(void)gfx_text(fb, &font_s, 0, 46, s, GFX_ON);
	gfx_text_r(fb, &font_s, 128, 46, c, GFX_ON);
	app_fmt_num(b, kwh * eur, 2);
	app_fmt_num(c, va / 1000.0f * eur, 2);
	(void)snprintf(s, sizeof(s), ATMOST " %s \xE2\x82\xAC", b);
	(void)gfx_text(fb, &font_s, 0, 56, s, GFX_ON);
	(void)snprintf(s, sizeof(s), "%s \xE2\x82\xAC/h", c);
	gfx_text_r(fb, &font_s, 128, 56, s, GFX_ON);
}

/**
 * @brief Seite KANÄLE: alle acht Eingänge mit Balken, der Kanal der Zange ist hervorgehoben.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
static void draw_chans(struct gfx_fb *fb, const struct app *a)
{
	char b[16], s[8];

	for (uint32_t i = 0; i < MET_CH; i++) {
		int x = i < 4u ? 0 : 66, y = TOP + 1 + (int)(i % 4u) * 13;
		bool sel = i == a->m->ch;

		if (sel) {
			gfx_fill(fb, x, y, 9, 11, GFX_ON);
		} else {
			gfx_rect(fb, x, y, 9, 11, GFX_ON);
		}
		(void)snprintf(s, sizeof(s), "%u", (unsigned int)i + 1u);
		(void)gfx_text(fb, &font_s, x + 2, y + 2, s, sel ? GFX_OFF : GFX_ON);
		app_fmt_amp(b, a->m->live.ch_ma[i]);
		gfx_text_r(fb, &font_s, x + 62, y, b, GFX_ON);
		gfx_fill(fb, x + 11, y + 9, log_x(a->m->live.ch_ma[i]) * 51 / 127, 2, GFX_ON);
	}
}

/**
 * @brief Seite AKKU: Ladestand, Spannung, Strom, Ernte, Temperatur, Betriebszeit.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
static void draw_batt(struct gfx_fb *fb, const struct app *a, const struct app_sys *sys,
		      uint32_t now)
{
	char b[16], s[48];

	battery(fb, 2, TOP + 3, 46, 22, sys, now);
	if (sys->vbat_mv == 0u) {
		(void)snprintf(s, sizeof(s), "--");
	} else if (sys->charging) {
		(void)snprintf(s, sizeof(s), "lädt");
	} else if (sys->soc_pct <= 100u) {
		(void)snprintf(s, sizeof(s), "~%u %%", sys->soc_pct);
	} else {
		(void)snprintf(s, sizeof(s), "USB");
	}
	(void)gfx_text(fb, &font_m, 58, TOP + 1, s, GFX_ON);
	app_fmt_num(b, (float)sys->vbat_mv / 1000.0f, 2);
	(void)snprintf(s, sizeof(s), "%s V %d mA", b, sys->ibat_ma);
	(void)gfx_text(fb, &font_s, 58, 29, s, GFX_ON);
	(void)snprintf(s, sizeof(s), "Ernte %s", sys->harvest ? "aktiv" : "aus");
	(void)gfx_text(fb, &font_s, 0, 41, s, GFX_ON);
	(void)snprintf(s, sizeof(s), "%d \xC2\xB0" "C", sys->temp_c);
	gfx_text_r(fb, &font_s, 128, 41, s, GFX_ON);
	fmt_time(b, a->m->up_s);
	(void)snprintf(s, sizeof(s), "an seit %s", b);
	(void)gfx_text(fb, &font_s, 0, 49, s, GFX_ON);
	(void)snprintf(s, sizeof(s), "Showcase %s", sys->fw);
	(void)gfx_text(fb, &font_s, 0, 57, s, GFX_ON);
}

/**
 * @brief Hinweis statt einer Messseite, solange der Analogteil keine Werte liefert.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
static void draw_no_analog(struct gfx_fb *fb, const struct app_sys *sys, uint32_t now)
{
	static const char *const dotsn[] = { "", ".", "..", "..." };
	char s[32];

	if (sys->analog == APP_AN_START) {
		(void)snprintf(s, sizeof(s), "Messung startet%s", dotsn[now / 300u % 4u]);
		(void)gfx_text(fb, &font_s, 20, 32, s, GFX_ON);
		return;
	}
	gfx_text_c(fb, &font_s, 13, sys->analog == APP_AN_OFF ? "Analogteil ohne Strom"
							      : "ADC antwortet falsch", GFX_ON);
	if (sys->analog == APP_AN_OFF) {
		gfx_text_c(fb, &font_s, 25, "Anlaufhilfe: C21 und C20", GFX_ON);
		gfx_text_c(fb, &font_s, 33, "kurz überbrücken", GFX_ON);
	}
	(void)snprintf(s, sizeof(s), "neuer Versuch läuft%s", dotsn[now / 300u % 4u]);
	(void)gfx_text(fb, &font_s, 10, 44, s, GFX_ON);
	gfx_fill(fb, 0, 54, GFX_W, 10, GFX_ON);
	gfx_text_c(fb, &font_s, 56, "OK lang: Demo starten", GFX_OFF);
}

void page_draw(struct gfx_fb *fb, struct app *a, uint8_t page, const struct app_sys *sys,
	       uint32_t now)
{
	header(fb, a, page, sys, now);
	if (sys->analog != APP_AN_OK && !sys->demo && page != PAGE_BATT) {
		draw_no_analog(fb, sys, now);
		return;
	}
	switch (page) {
	case PAGE_CLAMP:
		draw_clamp(fb, a, now);
		break;
	case PAGE_SCOPE:
		draw_scope(fb, a);
		break;
	case PAGE_HARM:
		draw_harm(fb, a);
		break;
	case PAGE_EVENT:
		draw_event(fb, a, now);
		break;
	case PAGE_DEVS:
		draw_devs(fb, a);
		break;
	case PAGE_TREND:
		draw_trend(fb, a);
		break;
	case PAGE_GRID:
		draw_grid(fb, a);
		break;
	case PAGE_ENERGY:
		draw_energy(fb, a, sys);
		break;
	case PAGE_CHANS:
		draw_chans(fb, a);
		break;
	default:
		draw_batt(fb, a, sys, now);
		break;
	}
}

/* ------------------------------------------------------------ Einblendungen */

void page_toast(struct gfx_fb *fb, const char *s)
{
	int w = gfx_text_w(&font_s, s) + 6, x = (GFX_W - w) / 2;

	gfx_fill(fb, x - 1, 53, w + 2, 11, GFX_OFF);
	gfx_fill(fb, x, 54, w, 10, GFX_ON);
	gfx_text_c(fb, &font_s, 56, s, GFX_OFF);
}

void page_popup(struct gfx_fb *fb, const struct app *a, uint32_t t)
{
	const struct meter_ev *ev = meter_ev_get(a->m, 0);
	int y = 37 + (t < 150u ? (int)(150u - t) * 27 / 150 : 0);
	char s[48];

	if (ev == NULL) {
		return;
	}
	gfx_fill(fb, 0, y - 1, GFX_W, GFX_H - y + 1, GFX_OFF);
	gfx_fill(fb, 0, y, GFX_W, GFX_H - y, GFX_ON);
	ev_step(s, ev);
	(void)gfx_text(fb, &font_s, 4, y + 6, ev->rising ? UP : DOWN, GFX_OFF);
	(void)gfx_text(fb, &font_m, 13, y + 1, s, GFX_OFF);
	gfx_text_r(fb, &font_s, 125, y + 6, ev->rising ? "EIN" : "AUS", GFX_OFF);
	ev_label(s, sizeof(s), ev);
	(void)gfx_text(fb, &font_s, 4, y + 18, s, GFX_OFF);
}

void page_power(struct gfx_fb *fb, uint8_t pct)
{
	gfx_fill(fb, 13, 19, 102, 27, GFX_OFF);
	gfx_rect(fb, 14, 20, 100, 25, GFX_ON);
	gfx_text_c(fb, &font_s, 24, "Ausschalten", GFX_ON);
	gfx_rect(fb, 20, 34, 88, 7, GFX_ON);
	gfx_fill(fb, 22, 36, 84 * pct / 100, 3, GFX_ON);
}

void page_pick(struct gfx_fb *fb, const struct app *a)
{
	(void)gfx_text(fb, &font_s, 0, 0, "WAS WAR DAS?", GFX_ON);
	dots(fb, 8, 2);
	gfx_text_c(fb, &font_s, 14, sig_name((uint8_t)((a->pick_i + SIG_NAMES - 1u) % SIG_NAMES)),
		   GFX_ON);
	gfx_fill(fb, 4, 23, 120, 18, GFX_ON);
	gfx_text_c(fb, &font_m, 24, sig_name(a->pick_i), GFX_OFF);
	gfx_text_c(fb, &font_s, 43, sig_name((uint8_t)((a->pick_i + 1u) % SIG_NAMES)), GFX_ON);
	gfx_text_c(fb, &font_s, 57, "NEXT weiter   OK lernen", GFX_ON);
}

void page_splash(struct gfx_fb *fb, uint32_t t, const struct app_sys *sys)
{
	const int cx = 64, cy = 20;
	/* Backen öffnen sich und schließen um den Leiter */
	float open = t < 700u ? 5.0f * (1.0f - (float)t / 700.0f) : 0.0f;
	int w = t > 300u ? clampi((int)(t - 300u) / 8, 0, GFX_W) : 0;

	for (int x = 0; x < w; x++) {
		int y = cy - (int)lrintf(9.0f * sinf(TWO_PI * (float)x / 42.0f));

		if (x < cx - 24 || x > cx + 24) {
			gfx_px(fb, x, y, GFX_ON);
			gfx_px(fb, x, y + 1, GFX_ON);
		}
	}
	for (int y = -18; y <= 18; y++) {
		for (int x = -18; x <= 18; x++) {
			int r2 = x * x + y * y;

			if (r2 <= 18 * 18 && r2 >= 12 * 12 && x != 0) {
				gfx_px(fb, cx + x + (x < 0 ? -(int)open : (int)open), cy + y, GFX_ON);
			}
			if (r2 <= 16) {
				gfx_px(fb, cx + x, cy + y, GFX_ON);
			}
		}
	}
	if (t > 700u) {
		char s[32];

		gfx_text_c(fb, &font_m, 41, "NILM-ZANGE", GFX_ON);
		(void)snprintf(s, sizeof(s), "Showcase %s", sys->fw);
		gfx_text_c(fb, &font_s, 57, s, GFX_ON);
	}
}

void page_egg(struct gfx_fb *fb, const struct app *a, uint32_t now)
{
	float level = clampi(log_x(a->m->live.rms_ma), 0, 100) / 100.0f;
	char b[16];

	for (int i = 0; i < 3; i++) { /* drei Etagen */
		for (int y = 0; y < 16; y++) {
			gfx_line(fb, 64 - (y * (6 + 2 * i)) / 8, 8 + 12 * i + y,
				 64 + (y * (6 + 2 * i)) / 8, 8 + 12 * i + y,
				 y == 15 || (y + i) % 2 ? GFX_ON : GFX_OFF);
		}
	}
	gfx_fill(fb, 61, 48, 7, 7, GFX_ON);
	gfx_line(fb, 64, 1, 64, 7, GFX_ON);
	gfx_line(fb, 61, 4, 67, 4, GFX_ON);
	/* Kerzen: je mehr Strom, desto mehr brennen */
	for (int i = 0; i < 12; i++) {
		int row = i / 3, x = 64 + (i % 3 - 1) * (4 + row * 4), y = 18 + row * 9;
		bool lit = (float)i / 12.0f < level && (now / 200u + (uint32_t)i * 7u) % 5u != 0u;

		gfx_fill(fb, x - 2, y - 2, 5, 5, GFX_OFF);
		gfx_rect(fb, x - 1, y - 1, 3, 3, lit ? GFX_ON : GFX_OFF);
		gfx_px(fb, x, y, GFX_ON);
	}
	for (uint32_t i = 0; i < 26u; i++) { /* Schnee */
		uint32_t h = i * 2654435761u;
		int y = (int)((now / (30u + h % 40u) + h / 7u) % 66u);
		int x = (int)((h >> 8) % 128u) + (int)(3.0f * sinf((float)now / 700.0f + (float)i));

		gfx_px(fb, x, y, GFX_INV);
	}
	gfx_fill(fb, 0, 55, GFX_W, 1, GFX_ON);
	app_fmt_amp(b, a->m->live.rms_ma);
	(void)gfx_text(fb, &font_s, 0, 57, "Frohes Fest!", GFX_ON);
	gfx_text_r(fb, &font_s, 128, 57, b, GFX_ON);
}
