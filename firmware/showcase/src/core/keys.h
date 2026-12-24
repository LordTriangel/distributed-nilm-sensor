/*
 * Tasten der Messzange in Bedienbefehle übersetzen: kurz, lang, beide
 * zusammen. Reines C ohne Zephyr, Zeiten in ms.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_KEYS_H
#define SHOW_KEYS_H

#include <stdbool.h>
#include <stdint.h>

#define KEYS_LONG_MS 600u  /**< ab hier gilt ein Druck als lang */
#define KEYS_ONE_OK_MS 400u /**< XIAO-Taster: ab hier OK statt NEXT */
#define KEYS_ONE_LONG_MS 1300u /**< XIAO-Taster: ab hier OK lang */
#define KEYS_POWER_MS 3000u /**< beide Tasten so lange: ausschalten */

/** Tasten der Einheit. */
enum key_btn { KEY_BTN_NEXT = 0, KEY_BTN_OK, KEY_BTN_XIAO, KEY_BTNS };

/** Bedienbefehle. */
enum key_cmd {
	KEY_NONE = 0,
	KEY_NEXT,    /**< NEXT kurz: nächste Seite */
	KEY_BACK,    /**< NEXT lang: vorige Seite */
	KEY_OK,      /**< OK kurz */
	KEY_OK_LONG, /**< OK lang */
	KEY_BOTH,    /**< beide kurz zusammen */
	KEY_POWER,   /**< beide lang: ausschalten */
};

/** Zustand der Tasten, mit 0 beginnen. */
struct keys {
	bool down[KEY_BTNS];      /**< gedrückt */
	uint32_t since[KEY_BTNS]; /**< Beginn des Drucks */
	bool used[KEY_BTNS];      /**< Druck hat schon etwas ausgelöst */
	bool chord;               /**< beide waren zusammen gedrückt */
};

/**
 * @brief Druck oder Loslassen auswerten.
 *
 * @param[in,out] k Zustand
 * @param[in] b Taste
 * @param[in] down true = gedrückt
 * @param[in] now Zeit in ms
 * @return Befehl oder KEY_NONE
 */
enum key_cmd keys_event(struct keys *k, enum key_btn b, bool down, uint32_t now);

/**
 * @brief Lange Drücke erkennen; regelmäßig aufrufen, solange eine Taste gedrückt ist.
 *
 * @param[in,out] k Zustand
 * @param[in] now Zeit in ms
 * @return Befehl oder KEY_NONE
 */
enum key_cmd keys_tick(struct keys *k, uint32_t now);

/**
 * @brief Fortschritt des Ausschaltens, solange beide Tasten gedrückt sind.
 *
 * @param[in] k Zustand
 * @param[in] now Zeit in ms
 * @return 0 bis 100 %, 0 = nicht gedrückt oder unter einer halben Sekunde
 */
uint8_t keys_power_pct(const struct keys *k, uint32_t now);

#endif /* SHOW_KEYS_H */
