/*
 * Modul pwr: Betriebszustände und Energie (Softwareplan 4.9). Liest
 * Akkuspannung und USB am nPM1300, zählt die Erntezeit an EH_ON, plant neue
 * Startversuche des Analogteils und fährt die Einheit bei leerem Akku und
 * für das Lager herunter.
 *
 * Abweichung vom Plan: In INBETRIEBNAHME (kein Thread-Datensatz) läuft die
 * Erfassung weiter, damit Einheiten ohne Funk am Labortisch messen können.
 *
 * Alle Zustandswechsel laufen in einer eigenen Workqueue mit niedrigster
 * Priorität. Die Funktionen hier lesen nur oder geben ihr Aufträge; acq
 * meldet den Analogteil, ui verlangt das Lager, net liest für den Status.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_PWR_H
#define NILM_PWR_H

#include <stdbool.h>
#include <stdint.h>

#include "pwr_core.h"

/**
 * @brief Startversuch des Analogteils.
 *
 * @return 0 oder der Fehler von acq_start()
 */
typedef int (*pwr_start_fn)(void);

/** Aktueller Stand für Status, Anzeige und Shell. */
struct pwr_info {
	enum pwr_state state; /**< Betriebszustand */
	enum pwr_analog analog; /**< Zustand des Analogteils */
	uint16_t vbat_mv;     /**< geglättet, 0 = nicht lesbar */
	uint8_t soc_pct;      /**< geschätzter Ladestand in %, 255 = unbekannt */
	uint8_t eh_on_pct;    /**< Zeitanteil mit Ernte in %, seit dem letzten Lesen mit reset_eh */
	bool eh_on;           /**< Ernte gerade aktiv */
	int8_t temp_c;        /**< Chiptemperatur des nRF */
	uint8_t flags;        /**< NILM_PWR_* */
};

/**
 * @brief Ernte-Eingang und Messung einrichten und die Zustandslogik starten. Einmal beim Start.
 *
 * @param[in] start Startversuch für den Analogteil (acq_start); NULL, wenn der ADC nicht
 *     ansprechbar ist
 */
void pwr_init(pwr_start_fn start);

/**
 * @brief Zustand des Analogteils melden (von acq).
 *
 * Bei PWR_ANALOG_OFF und PWR_ANALOG_FAULT plant pwr einen neuen Startversuch.
 *
 * @param[in] state neuer Zustand
 */
void pwr_report_analog(enum pwr_analog state);

/**
 * @brief Zuletzt gemeldeten Zustand des Analogteils lesen.
 *
 * @return Zustand
 */
enum pwr_analog pwr_analog_get(void);

/**
 * @brief Zustand des Analogteils als Text.
 *
 * @param[in] state Zustand
 * @return Text
 */
const char *pwr_analog_str(enum pwr_analog state);

/**
 * @brief Betriebszustand, Akku und Ernte lesen.
 *
 * @param[out] info aktuelle Werte
 * @param[in] reset_eh true = Zeitfenster für eh_on_pct danach neu beginnen
 */
void pwr_info_get(struct pwr_info *info, bool reset_eh);

/**
 * @brief In LAGER wechseln: alles aus, System OFF, Wecken mit Taste OK (Plan 4.9).
 *
 * Kehrt zurück, bevor es losgeht.
 */
void pwr_storage_request(void);

#endif /* NILM_PWR_H */
