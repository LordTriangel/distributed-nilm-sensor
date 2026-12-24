/*
 * Bedienung der Messzange, siehe app.h. Die Inhalte der Seiten stehen in
 * pages.c.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "pages.h"

#define SPLASH_MS  1800u
#define SLIDE_MS   170u
#define TOAST_MS   1500u
#define HINT_MS    2500u
#define HINT_SHOWS 2u    /* so oft zeigt eine Seite ihren Hinweis */
#define POPUP_MS   2600u

void app_init(struct app *a, struct meter *m, uint32_t now)
{
	memset(a, 0, sizeof(*a));
	a->m = m;
	a->t0 = now;
	a->now = now;
	a->last_key = now;
	a->splash = true;
	a->scope_ref = 0;
	a->contrast = 1;
	a->ev_seen = m->ev_n;
}

/**
 * @brief Kurze Meldung am unteren Rand zeigen.
 *
 * @param[in,out] a Zustand
 * @param[in] s Text, höchstens 25 Zeichen
 * @param[in] ms Dauer
 */
static void toast(struct app *a, const char *s, uint32_t ms)
{
	(void)snprintf(a->toast, sizeof(a->toast), "%s", s);
	a->toast_until = a->now + ms;
}

/**
 * @brief Seite wechseln, mit Bewegung und beim ersten Mal mit Hinweis auf die OK-Taste.
 *
 * @param[in,out] a Zustand
 * @param[in] page neue Seite
 * @param[in] dir +1 = nach rechts, -1 = nach links
 */
static void go(struct app *a, uint8_t page, int8_t dir)
{
	a->from = a->page;
	a->page = page;
	a->dir = dir;
	a->anim_t = a->now;
	a->ev_back = 0;
	a->toast_until = 0;
	a->pop_until = 0;
	if (a->seen[page] < HINT_SHOWS) {
		a->seen[page]++;
		toast(a, page_hint(page), HINT_MS);
	}
}

/**
 * @brief Nächstes belegtes Gerät in der Liste wählen.
 *
 * @param[in,out] a Zustand
 */
static void dev_next(struct app *a)
{
	for (uint32_t i = 1; i <= SIG_DEVS; i++) {
		uint8_t s = (uint8_t)((a->dev_sel + i) % SIG_DEVS);

		if (a->m->dev[s].used) {
			a->dev_sel = s;
			return;
		}
	}
}

/**
 * @brief OK kurz auf der aktuellen Seite.
 *
 * @param[in,out] a Zustand
 */
static void ok_short(struct app *a)
{
	struct meter *m = a->m;

	switch (a->page) {
	case PAGE_CLAMP:
	case PAGE_SCOPE:
		a->hold = !a->hold;
		a->held = m->live;
		break;
	case PAGE_HARM:
		a->harm_db ^= 1u;
		toast(a, a->harm_db ? "Skala: Dezibel" : "Skala: linear", TOAST_MS);
		break;
	case PAGE_EVENT:
		a->ev_back = meter_ev_get(m, a->ev_back + 1u) != NULL ? a->ev_back + 1u : 0u;
		break;
	case PAGE_DEVS:
		dev_next(a);
		break;
	case PAGE_TREND:
		a->zoom = (uint8_t)((a->zoom + 1u) % 3u);
		break;
	case PAGE_CHANS:
		meter_ch_set(m, (uint8_t)((m->ch + 1u) % MET_CH));
		a->hold = false;
		a->actions |= APP_ACT_SAVE;
		break;
	case PAGE_BATT:
		a->contrast = (uint8_t)((a->contrast + 1u) % 3u);
		a->actions |= APP_ACT_CONTRAST;
		toast(a, a->contrast == 0u ? "Helligkeit: niedrig" :
			 a->contrast == 1u ? "Helligkeit: mittel" : "Helligkeit: hoch", TOAST_MS);
		break;
	default:
		break;
	}
}

/**
 * @brief OK lang auf der aktuellen Seite.
 *
 * @param[in,out] a Zustand
 * @param[in] sys Werte des Geräts
 */
static void ok_long(struct app *a, const struct app_sys *sys)
{
	struct meter *m = a->m;
	const struct meter_ev *ev;
	int r;

	if (sys->analog != APP_AN_OK && !sys->demo && a->page != PAGE_BATT) {
		a->actions |= APP_ACT_DEMO; /* der Hinweis "Analogteil aus" bietet das an */
		return;
	}
	switch (a->page) {
	case PAGE_CLAMP:
		r = meter_null_toggle(m);
		toast(a, r > 0 ? "Null gesetzt" : r == 0 ? "Null gelöscht" : "Strom zu groß für Null",
		      TOAST_MS);
		break;
	case PAGE_SCOPE:
		a->scope_ref ^= 1u;
		toast(a, a->scope_ref ? "Grundschwingung ein" : "Grundschwingung aus", TOAST_MS);
		break;
	case PAGE_EVENT:
		ev = meter_ev_get(m, a->ev_back);
		if (ev == NULL || !ev->sig.valid) {
			toast(a, "Kein Fingerabdruck", TOAST_MS);
			break;
		}
		a->pick = true;
		a->pick_seq = ev->seq;
		a->pick_i = ev->dev >= 0 ? ev->dev_name : sig_suggest(&ev->sig);
		break;
	case PAGE_DEVS:
		if (m->dev[a->dev_sel].used) {
			meter_forget(m, a->dev_sel);
			dev_next(a);
			a->actions |= APP_ACT_SAVE;
			toast(a, "Gerät vergessen", TOAST_MS);
		}
		break;
	case PAGE_ENERGY:
		meter_energy_reset(m);
		toast(a, "Zähler auf null", TOAST_MS);
		break;
	case PAGE_CHANS:
		meter_ch_set(m, meter_ch_strongest(m));
		a->hold = false;
		a->actions |= APP_ACT_SAVE;
		toast(a, "Stärkster Kanal gewählt", TOAST_MS);
		break;
	case PAGE_BATT:
		a->actions |= APP_ACT_DEMO;
		break;
	default:
		break;
	}
}

/**
 * @brief Tasten in der Namensliste: NEXT blättert, OK lernt, OK lang bricht ab.
 *
 * @param[in,out] a Zustand
 * @param[in] k Befehl
 */
static void pick_key(struct app *a, enum key_cmd k)
{
	switch (k) {
	case KEY_NEXT:
		a->pick_i = (uint8_t)((a->pick_i + 1u) % SIG_NAMES);
		break;
	case KEY_BACK:
		a->pick_i = (uint8_t)((a->pick_i + SIG_NAMES - 1u) % SIG_NAMES);
		break;
	case KEY_OK: {
		int slot = meter_learn(a->m, a->pick_seq, a->pick_i);

		a->pick = false;
		if (slot >= 0) {
			a->dev_sel = (uint8_t)slot;
			a->actions |= APP_ACT_SAVE;
			toast(a, "Gelernt!", TOAST_MS);
		} else {
			toast(a, "Liste voll (8 Geräte)", TOAST_MS);
		}
		break;
	}
	default:
		a->pick = false;
		break;
	}
}

void app_key(struct app *a, enum key_cmd k, const struct app_sys *sys, uint32_t now)
{
	if (k == KEY_NONE) {
		return;
	}
	a->now = now;
	a->last_key = now;
	if (k == KEY_POWER) {
		a->actions |= APP_ACT_POWER;
		return;
	}
	if (a->splash) {
		a->splash = false;
		return;
	}
	if (a->egg || k == KEY_BOTH) {
		a->egg = !a->egg;
		return;
	}
	if (a->pick) {
		pick_key(a, k);
		return;
	}
	if (a->now < a->pop_until && k == KEY_OK) {
		go(a, PAGE_EVENT, 1); /* OK auf eine Meldung öffnet das Ereignis */
		return;
	}
	switch (k) {
	case KEY_NEXT:
		go(a, (uint8_t)((a->page + 1u) % APP_PAGES), 1);
		break;
	case KEY_BACK:
		go(a, (uint8_t)((a->page + APP_PAGES - 1u) % APP_PAGES), -1);
		break;
	case KEY_OK:
		ok_short(a);
		break;
	case KEY_OK_LONG:
		ok_long(a, sys);
		break;
	default:
		break;
	}
}

uint32_t app_actions(struct app *a)
{
	uint32_t r = a->actions;

	a->actions = 0;
	return r;
}

bool app_animating(const struct app *a, uint32_t now)
{
	return a->splash || a->egg || a->power_pct > 0u ||
	       (a->dir != 0 && now - a->anim_t < SLIDE_MS) || now < a->pop_until;
}

/**
 * @brief Zwei Bilder nebeneinander verschoben zusammensetzen.
 *
 * @param[out] out Ergebnis
 * @param[in] old bisherige Seite
 * @param[in] new neue Seite
 * @param[in] shift 0 = nur alt, GFX_W = nur neu
 * @param[in] dir +1 = neue Seite kommt von rechts
 */
static void slide(struct gfx_fb *out, const struct gfx_fb *old, const struct gfx_fb *new,
		  int shift, int dir)
{
	for (int p = 0; p < GFX_PAGES; p++) {
		for (int x = 0; x < GFX_W; x++) {
			int s = dir > 0 ? x + shift : x - shift;

			out->px[p][x] = s >= GFX_W ? new->px[p][s - GFX_W]
				      : s < 0      ? new->px[p][s + GFX_W]
						   : old->px[p][s];
		}
	}
}

void app_render(struct app *a, const struct app_sys *sys, uint32_t now, struct gfx_fb *fb)
{
	static struct gfx_fb old, new; /* zu groß für den Stack */

	a->now = now;
	if (a->splash && now - a->t0 >= SPLASH_MS) {
		a->splash = false;
		if (a->seen[a->page] == 0u) {
			go(a, a->page, 0);
		}
	}
	/* Neues Ereignis: melden, außer man sieht es ohnehin */
	if (a->m->ev_n != a->ev_seen) {
		a->ev_seen = a->m->ev_n;
		if (a->page == PAGE_EVENT) {
			a->ev_back = 0;
		} else if (!a->pick) {
			a->pop_until = now + POPUP_MS;
		}
	}
	gfx_clear(fb);
	if (a->splash) {
		page_splash(fb, now - a->t0, sys);
	} else if (a->egg) {
		page_egg(fb, a, now);
	} else if (a->pick) {
		page_pick(fb, a);
	} else if (a->dir != 0 && now - a->anim_t < SLIDE_MS) {
		float t = 1.0f - (float)(now - a->anim_t) / (float)SLIDE_MS;

		gfx_clear(&old);
		gfx_clear(&new);
		page_draw(&old, a, a->from, sys, now);
		page_draw(&new, a, a->page, sys, now);
		slide(fb, &old, &new, (int)((1.0f - t * t) * GFX_W), a->dir);
	} else {
		a->dir = 0;
		page_draw(fb, a, a->page, sys, now);
		if (now < a->pop_until) {
			page_popup(fb, a, now - (a->pop_until - POPUP_MS));
		} else if (now < a->toast_until) {
			page_toast(fb, a->toast);
		}
	}
	if (a->power_pct > 0u) {
		page_power(fb, a->power_pct);
	}
}

void app_fmt_num(char *buf, float v, int dec)
{
	static const int pow10[] = { 1, 10, 100, 1000 };
	int p = pow10[dec], n = (int)lrintf(fabsf(v) * (float)p);
	const char *sign = v < 0.0f && n != 0 ? "-" : "";

	if (dec == 0) {
		(void)snprintf(buf, 16, "%s%d", sign, n);
	} else {
		(void)snprintf(buf, 16, "%s%d,%0*d", sign, n / p, dec, n % p);
	}
}

void app_fmt_amp(char *buf, float ma)
{
	bool amps = fabsf(ma) >= 999.5f;
	float v = amps ? ma / 1000.0f : ma, m = fabsf(v);
	int dec = amps ? (m < 9.995f ? 2 : 1) : (m < 99.95f ? 1 : 0);
	size_t n;

	app_fmt_num(buf, v, dec);
	n = strlen(buf);
	(void)snprintf(buf + n, 16u - n, amps ? " A" : " mA");
}
