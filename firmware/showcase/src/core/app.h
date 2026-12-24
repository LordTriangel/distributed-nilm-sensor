/*
 * Bedienung und Bildschirme der Messzange. app_key() ändert den Zustand,
 * app_render() zeichnet ein Bild. Reines C ohne Zephyr: Dieselben Dateien
 * laufen auf der Einheit, im Simulator und in den Tests.
 *
 * NEXT kurz: weiter, NEXT lang: zurück. OK kurz und lang haben je Seite eine
 * eigene Bedeutung, die beim Aufschlagen unten eingeblendet wird.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_APP_H
#define SHOW_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "gfx.h"
#include "keys.h"
#include "meter.h"

/** Seiten in der Reihenfolge des Blätterns. */
enum app_page { PAGE_CLAMP = 0, PAGE_SCOPE, PAGE_HARM, PAGE_EVENT, PAGE_DEVS, PAGE_TREND,
		PAGE_GRID, PAGE_ENERGY, PAGE_CHANS, PAGE_BATT, APP_PAGES };

/** Zustand des Analogteils. */
enum app_analog { APP_AN_START = 0, APP_AN_OK, APP_AN_OFF, APP_AN_FAULT };

/** Werte des Geräts, die nicht aus der Messung kommen. */
struct app_sys {
	enum app_analog analog; /**< Analogteil */
	bool demo;              /**< nachgebildete statt gemessener Werte */
	uint16_t vbat_mv;       /**< Akkuspannung, 0 = nicht lesbar */
	uint8_t soc_pct;        /**< geschätzter Ladestand, 255 = unbekannt */
	int16_t ibat_ma;        /**< Akkustrom, positiv = Laden */
	bool usb;               /**< USB steckt */
	bool charging;          /**< lädt gerade */
	bool harvest;           /**< Ernte aktiv (EH_ON) */
	int8_t temp_c;          /**< Chiptemperatur */
	uint8_t tariff_ct;      /**< Strompreis in ct/kWh */
	const char *fw;         /**< Version */
};

/** Aufträge an das Gerät, siehe app_actions(). */
#define APP_ACT_POWER    (1u << 0) /**< ausschalten */
#define APP_ACT_SAVE     (1u << 1) /**< Kanal und gelernte Geräte speichern */
#define APP_ACT_DEMO     (1u << 2) /**< Demobetrieb umschalten */
#define APP_ACT_CONTRAST (1u << 3) /**< Helligkeit app.contrast einstellen */

/** Zustand der Bedienung. */
struct app {
	struct meter *m;        /**< Rechenkern */
	uint8_t page;           /**< aktuelle Seite, enum app_page */
	uint8_t contrast;       /**< Helligkeitsstufe 0 bis 2 */
	/* intern */
	uint32_t actions;
	uint32_t t0;            /* Beginn des Startbilds */
	uint32_t now;
	bool splash;
	bool hold;
	struct meter_live held; /* eingefrorene Werte bei HOLD */
	uint8_t from;           /* Seite, von der geblättert wird */
	int8_t dir;             /* Richtung, 0 = keine Bewegung */
	uint32_t anim_t;
	uint8_t seen[APP_PAGES]; /* wie oft der Hinweis schon stand */
	char toast[32];
	uint32_t toast_until;
	uint32_t last_key;
	uint8_t harm_db;        /* Oberschwingungen logarithmisch */
	uint8_t scope_ref;      /* Grundschwingung einblenden */
	uint8_t zoom;           /* Verlauf: 2, 15, 60 min */
	uint8_t ev_back;        /* gewähltes Ereignis, 0 = letztes */
	uint8_t dev_sel;        /* gewähltes Gerät */
	bool pick;              /* Namensliste offen */
	uint8_t pick_i;
	uint32_t pick_seq;
	uint32_t ev_seen;       /* zuletzt gemeldetes Ereignis */
	uint32_t pop_until;     /* Meldung eines Ereignisses einblenden */
	bool egg;
	uint8_t power_pct;
	bool amp_unit;          /* Einheit der großen Anzeige: A statt mA */
	float needle;           /* gedämpfter Zeiger der Netzfrequenz */
};

/**
 * @brief Bedienung anlegen; beginnt mit dem Startbild.
 *
 * @param[out] a Zustand
 * @param[in] m Rechenkern
 * @param[in] now Zeit in ms
 */
void app_init(struct app *a, struct meter *m, uint32_t now);

/**
 * @brief Bedienbefehl ausführen.
 *
 * @param[in,out] a Zustand
 * @param[in] k Befehl
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
void app_key(struct app *a, enum key_cmd k, const struct app_sys *sys, uint32_t now);

/**
 * @brief Bild zeichnen.
 *
 * @param[in,out] a Zustand
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 * @param[out] fb Bildspeicher
 */
void app_render(struct app *a, const struct app_sys *sys, uint32_t now, struct gfx_fb *fb);

/**
 * @brief Aufträge abholen und löschen.
 *
 * @param[in,out] a Zustand
 * @return ODER der APP_ACT_*
 */
uint32_t app_actions(struct app *a);

/**
 * @brief Prüfen, ob gerade etwas in Bewegung ist und schneller gezeichnet werden soll.
 *
 * @param[in] a Zustand
 * @param[in] now Zeit in ms
 * @return true während Blättern, Startbild und Einblendungen
 */
bool app_animating(const struct app *a, uint32_t now);

/**
 * @brief Strom mit drei Stellen und Einheit formatieren, z. B. "8,31 A" oder "45,2 mA".
 *
 * @param[out] buf Ziel, mindestens 16 Byte
 * @param[in] ma Strom in mA
 */
void app_fmt_amp(char *buf, float ma);

/**
 * @brief Zahl mit Dezimalkomma formatieren.
 *
 * @param[out] buf Ziel, mindestens 16 Byte
 * @param[in] v Zahl, Betrag unter 2 Millionen
 * @param[in] dec Nachkommastellen, 0 bis 3
 */
void app_fmt_num(char *buf, float v, int dec);

#endif /* SHOW_APP_H */
