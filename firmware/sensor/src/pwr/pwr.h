/*
 * Modul pwr: Betriebszustände und Energie (Softwareplan 4.9). Liest
 * Akkuspannung und USB am nPM1300, zählt die Erntezeit an EH_ON, plant neue
 * Startversuche des Analogteils und fährt die Einheit bei leerem Akku und
 * für das Lager herunter.
 *
 * Abweichung vom Plan: In INBETRIEBNAHME (kein Thread-Datensatz) läuft die
 * Erfassung weiter, damit Einheiten ohne Funk am Labortisch messen können.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_PWR_H
#define NILM_PWR_H

#include <stdbool.h>
#include <stdint.h>

#include "pwr_core.h"

/* Startversuch; liefert 0 oder den Fehler von acq_start() */
typedef int (*pwr_start_fn)(void);

struct pwr_info {
	enum pwr_state state;
	enum pwr_analog analog;
	uint16_t vbat_mv;     /* geglättet, 0 = nicht lesbar */
	uint8_t soc_pct;
	uint8_t eh_on_pct;    /* seit dem letzten Lesen mit reset_eh */
	bool eh_on;
	int8_t temp_c;        /* Chiptemperatur des nRF */
	uint8_t flags;        /* NILM_PWR_* */
};

void pwr_init(pwr_start_fn start);

/* Meldung von acq; bei OFF/FAULT plant pwr einen neuen Startversuch */
void pwr_report_analog(enum pwr_analog state);

enum pwr_analog pwr_analog_get(void);
const char *pwr_analog_str(enum pwr_analog state);

void pwr_info_get(struct pwr_info *info, bool reset_eh);

/* LAGER: alles aus, System OFF, Wecken mit Taste OK (Plan 4.9). Kehrt zurück, bevor es losgeht. */
void pwr_storage_request(void);

#endif /* NILM_PWR_H */
