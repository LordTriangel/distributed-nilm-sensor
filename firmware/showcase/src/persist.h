/*
 * Speichert Kanal, Helligkeit und gelernte Geräte im internen Flash, damit
 * die Zange ihre Geräte nach dem Ausschalten noch kennt. Eigener Schlüssel
 * "show/state"; die Einstellungen der Hauptfirmware ("nilm/...") bleiben
 * unberührt.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_PERSIST_H
#define SHOW_PERSIST_H

#include <stdint.h>

#include "sig.h"

/** Gespeicherter Zustand. Bei jeder Änderung des Aufbaus PERSIST_VER erhöhen. */
struct persist {
	uint16_t ver;                 /**< PERSIST_VER */
	uint8_t ch;                   /**< Kanal der Zange */
	uint8_t contrast;             /**< Helligkeitsstufe */
	struct sig_dev dev[SIG_DEVS]; /**< gelernte Geräte */
};
#define PERSIST_VER 1u /**< Aufbau von struct persist */

/**
 * @brief Gespeicherten Zustand lesen.
 *
 * @param[out] p Zustand; ohne passenden Eintrag Startwerte
 */
void persist_load(struct persist *p);

/**
 * @brief Zustand speichern.
 *
 * @param[in,out] p Zustand; ver setzt die Funktion selbst
 * @return 0 oder Fehler der Settings
 */
int persist_save(struct persist *p);

#endif /* SHOW_PERSIST_H */
