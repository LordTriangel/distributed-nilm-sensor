/*
 * Umsetzung zu ui_core.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ui_core.h"

enum ui_action ui_key_event(struct ui_fsm *f, enum ui_key k, bool down, int64_t now)
{
	bool short_press = !down && f->down[k] && !f->used[k] && now - f->since[k] < UI_LONG_MS;

	f->last_key = now;
	if (down) {
		if (!f->down[k]) {
			f->since[k] = now;
			f->used[k] = false;
		}
		f->down[k] = true;
		return UI_NONE;
	}
	f->down[k] = false;
	if (!short_press || k != UI_KEY_NEXT) {
		return UI_NONE;
	}
	if (f->on) {
		f->page = (uint8_t)((f->page + 1u) % UI_PAGES);
	}
	f->on = true;
	return UI_REDRAW;
}

enum ui_action ui_tick(struct ui_fsm *f, int64_t now)
{
	bool both = f->down[UI_KEY_NEXT] && f->down[UI_KEY_OK];

	if (both) {
		int64_t since = f->since[UI_KEY_NEXT] > f->since[UI_KEY_OK] ? f->since[UI_KEY_NEXT]
									    : f->since[UI_KEY_OK];

		if (now - since >= UI_STORAGE_MS && !f->used[UI_KEY_NEXT]) {
			f->used[UI_KEY_NEXT] = true;
			f->used[UI_KEY_OK] = true;
			f->on = false; /* used gesetzt: das Loslassen danach löst nichts mehr aus */
			return UI_STORAGE;
		}
		return UI_NONE;
	}
	if (f->on && f->page == 1u && f->down[UI_KEY_OK] && !f->used[UI_KEY_OK] &&
	    now - f->since[UI_KEY_OK] >= UI_LONG_MS) {
		f->used[UI_KEY_OK] = true;
		return UI_SEND_NOW;
	}
	if (f->on && !f->down[UI_KEY_NEXT] && !f->down[UI_KEY_OK] &&
	    now - f->last_key >= UI_TIMEOUT_MS) {
		f->on = false;
		f->page = 0;
		return UI_OFF;
	}
	return UI_NONE;
}

/**
 * @brief Eine Zeile wie printf füllen und mit Leerzeichen auf UI_COLS auffüllen.
 *
 * @param[out] row Zeile
 * @param[in] fmt Format wie printf
 * @param ... Werte zum Format
 */
static void line(char row[UI_COLS + 1u], const char *fmt, ...)
{
	va_list ap;
	size_t n;

	va_start(ap, fmt);
	(void)vsnprintf(row, UI_COLS + 1u, fmt, ap);
	va_end(ap);
	n = strlen(row);
	memset(&row[n], ' ', UI_COLS - n);
	row[UI_COLS] = '\0';
}

/**
 * @brief Alter als kurzen Text ausgeben, z. B. "vor 12s".
 *
 * @param[out] buf Ziel
 * @param[in] len Größe von buf in Byte
 * @param[in] s Alter in s, negativ = nie
 */
static void age(char *buf, size_t len, int32_t s)
{
	if (s < 0) {
		(void)snprintf(buf, len, "nie");
	} else if (s < 600) {
		(void)snprintf(buf, len, "vor %ds", (int)s);
	} else if (s < 6000) {
		(void)snprintf(buf, len, "vor %dmin", (int)(s / 60));
	} else {
		(void)snprintf(buf, len, "vor %dh", (int)(s / 3600));
	}
}

/**
 * @brief Seite 0: je Kanal Strom und Balken, "1  12.34A ######".
 *
 * Der Balken steigt logarithmisch von 30 mA bis 30 A.
 *
 * @param[in] d anzuzeigende Werte
 * @param[out] out Zeilen
 */
static void page_current(const struct ui_data *d, char out[UI_ROWS][UI_COLS + 1u])
{
	for (unsigned int i = 0; i < UI_ROWS; i++) {
		unsigned int ma = (unsigned int)lrintf(d->rms_ma[i]);
		int bar = ma < 30u ? 0 : 1 + (int)(log10f(d->rms_ma[i] / 30.0f) * 2.0f);

		if (!((d->ch_enabled >> i) & 1u)) {
			line(out[i], "%u   aus", i + 1u);
			continue;
		}
		if (!d->measuring) {
			line(out[i], "%u    --", i + 1u);
			continue;
		}
		bar = bar < 0 ? 0 : bar > 6 ? 6 : bar;
		line(out[i], "%u %3u.%02uA %.*s", i + 1u, ma / 1000u, ma % 1000u / 10u, bar, "######");
	}
}

void ui_render(uint8_t page, const struct ui_data *d, char out[UI_ROWS][UI_COLS + 1u])
{
	char a[16], b[16];

	for (unsigned int i = 0; i < UI_ROWS; i++) {
		line(out[i], "%s", "");
	}
	switch (page) {
	case 0:
		page_current(d, out);
		break;
	case 1:
		age(a, sizeof(a), d->ack_age_s);
		age(b, sizeof(b), d->sync_age_s);
		line(out[0], "FUNK");
		line(out[1], "%s", d->net);
		if (d->rssi_dbm != 127) {
			line(out[2], "RSSI  %d dBm", d->rssi_dbm);
		} else {
			line(out[2], "RSSI  --");
		}
		line(out[4], "Pi    %s", a);
		line(out[5], "Zeit  %s", b);
		line(out[7], "OK lang: senden");
		break;
	case 2:
		line(out[0], "%s", d->state);
		if (d->soc_pct <= 100u) {
			line(out[1], "Akku %u.%02uV %u%%", d->vbat_mv / 1000u, d->vbat_mv % 1000u / 10u,
			     d->soc_pct);
		} else {
			line(out[1], "Akku %u.%02uV%s", d->vbat_mv / 1000u, d->vbat_mv % 1000u / 10u,
			     d->usb ? " USB" : "");
		}
		line(out[2], "Ernte %s", d->eh_on ? "aktiv" : "aus");
		if (!d->measuring) {
			line(out[3], "Anlauf noetig!");
		}
		line(out[4], "Speicher E %3u%%", d->fill_pct[0]);
		line(out[5], "R %3u%%  W %3u%%", d->fill_pct[1], d->fill_pct[2]);
		if (d->utc_s != 0u) {
			line(out[7], "%02u:%02u:%02u UTC", (unsigned int)(d->utc_s / 3600u % 24u),
			     (unsigned int)(d->utc_s / 60u % 60u), (unsigned int)(d->utc_s % 60u));
		} else {
			line(out[7], "Uhr: --");
		}
		break;
	default:
		line(out[0], "EINHEIT %u", d->unit_id);
		line(out[2], "FW  %s", d->fw);
		line(out[3], "Konfig %u", d->cfg_ver);
		line(out[4], "Boot %08x", (unsigned int)d->boot_id);
		line(out[7], "NEXT+OK 5s:Lager");
		break;
	}
}
