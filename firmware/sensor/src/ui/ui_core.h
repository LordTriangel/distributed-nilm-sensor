/*
 * Anzeige und Tasten ohne Zephyr (Softwareplan 4.10): Tastenlogik und Text
 * der vier Seiten. Die Schrift kennt nur ASCII, deshalb ohne Umlaute.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_UI_CORE_H
#define NILM_UI_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define UI_ROWS       8u
#define UI_COLS       16u
#define UI_PAGES      4u
#define UI_TIMEOUT_MS 30000
#define UI_LONG_MS    1000
#define UI_STORAGE_MS 5000

enum ui_key { UI_KEY_NEXT = 0, UI_KEY_OK, UI_KEYS };

enum ui_action {
	UI_NONE = 0,
	UI_REDRAW,    /* Seite gewechselt oder Anzeige gerade eingeschaltet */
	UI_OFF,       /* 30 s ohne Taste */
	UI_SEND_NOW,  /* OK lang auf der Funkseite: Status und Zeitabgleich */
	UI_STORAGE,   /* NEXT + OK 5 s: Lager */
};

struct ui_fsm {
	bool on;
	uint8_t page;
	bool down[UI_KEYS];
	bool used[UI_KEYS];         /* dieser Druck hat schon etwas ausgelöst */
	int64_t since[UI_KEYS];
	int64_t last_key;
};

/**
 * @brief Tastendruck oder Loslassen auswerten. Ein kurzer Druck auf NEXT schaltet ein oder
 *     blättert.
 *
 * @param[in,out] f Zustand von Tasten und Anzeige
 * @param[in] k Taste
 * @param[in] down true = gedrückt, false = losgelassen
 * @param[in] now_ms aktuelle Zeit in ms
 * @return UI_REDRAW oder UI_NONE
 */
enum ui_action ui_key_event(struct ui_fsm *f, enum ui_key k, bool down, int64_t now_ms);

/**
 * @brief Zeitabhängiges auswerten: langer Druck, beide Tasten, Abschalten nach 30 s.
 *
 * Regelmäßig aufrufen, solange die Anzeige an oder eine Taste gedrückt ist.
 *
 * @param[in,out] f Zustand von Tasten und Anzeige
 * @param[in] now_ms aktuelle Zeit in ms
 * @return auszuführende Aktion oder UI_NONE
 */
enum ui_action ui_tick(struct ui_fsm *f, int64_t now_ms);

struct ui_data {
	float rms_ma[8];
	uint8_t ch_enabled;       /* Bitmaske */
	bool measuring;
	const char *state;        /* Betriebszustand */
	const char *net;          /* Zustand des Funks */
	int8_t rssi_dbm;          /* 127 = unbekannt */
	int32_t ack_age_s, sync_age_s;   /* < 0: noch nie */
	uint16_t vbat_mv;
	uint8_t soc_pct;          /* 255 = unbekannt */
	bool eh_on, usb;
	uint8_t fill_pct[3];
	uint32_t utc_s;           /* 0 = unbekannt */
	uint16_t unit_id, cfg_ver;
	const char *fw;
	uint32_t boot_id;
};

/**
 * @brief Text einer Seite erzeugen.
 *
 * @param[in] page Seite 0 bis UI_PAGES - 1: Ströme, Funk, Zustand, Einheit
 * @param[in] d anzuzeigende Werte
 * @param[out] out Zeilen, mit Leerzeichen auf UI_COLS aufgefüllt
 */
void ui_render(uint8_t page, const struct ui_data *d, char out[UI_ROWS][UI_COLS + 1u]);

#endif /* NILM_UI_CORE_H */
