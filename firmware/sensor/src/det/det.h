/*
 * Modul det: Verbraucher der Blöcke von acq (Softwareplan 4.5). Ein Thread
 * prüft die Rahmen, führt den Rechenkern (det_core) und gibt Events,
 * 1-s-Werte und Rohdatenfenster an rec weiter.
 *
 * Thread "det", präemptiv mit Priorität 1. main() startet ihn; die Abfragen
 * unten kommen aus anderen Threads (Shell, ui, Status im net-Thread).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DET_H
#define NILM_DET_H

#include <stdint.h>
#include <zephyr/kernel.h>

#include "det_core.h"

/**
 * @brief Rechenkern mit der Konfiguration aus cfg anlegen und den Thread starten. Einmal beim
 *     Start.
 */
void det_start(void);

/**
 * @brief Nach dem Anhalten der Erfassung warten, bis det alles an rec übergeben hat.
 *
 * det bemerkt den Stillstand nach gut 1 s ohne Block. Es schließt dann offene Übergänge ab und gibt
 * die letzten Events weiter; erst danach lohnt sich rec_sync().
 *
 * @param[in] timeout höchste Wartezeit, mehr als 1 s
 * @return 0 oder -EAGAIN, wenn det noch Blöcke verarbeitet
 */
int det_idle_wait(k_timeout_t timeout);

/** Stand der Erkennung für Status, Log und Shell. */
struct det_info {
	struct det_stats core; /**< Zähler des Rechenkerns */
	uint32_t lost_blocks;  /**< verworfene Blöcke: Lücken, Ankerfehler, zu langsam */
	uint32_t max_us;       /**< längste Rechenzeit eines Blocks */
	float offset[DET_CH];  /**< nachgeführter Offset je Kanal in LSB */
};

/**
 * @brief Zähler und Offsets der Erkennung kopieren.
 *
 * @param[out] info Zähler, längste Rechenzeit, Offset je Kanal
 */
void det_info_get(struct det_info *info);

/**
 * @brief Laufende 20-ms-Effektivwerte holen (Anzeige).
 *
 * @param[out] ma Strom je Kanal in mA; 0 bei gesperrtem Kanal
 */
void det_rms_get(float ma[DET_CH]);

/**
 * @brief Auf den nächsten vollständigen 1-s-Wert warten (Kalibrierung).
 *
 * @param[out] ma Effektivwert je Kanal in mA; nur bei Rückgabe 0 gesetzt
 * @param[in] timeout höchste Wartezeit
 * @return 0 oder -EAGAIN, wenn keiner kam (kein Messbetrieb)
 */
int det_rms_1s_wait(float ma[DET_CH], k_timeout_t timeout);

#endif /* NILM_DET_H */
