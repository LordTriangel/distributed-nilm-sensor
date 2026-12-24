/*
 * Sammelt 1-s-Effektivwerte zu einem Eintrag für rms_log (= ein Funkpaket
 * POST r, Softwareplan 4.7). Ohne Zephyr und ohne Sperre; benutzt nur vom
 * Thread rec.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_RMS_PACK_H
#define NILM_RMS_PACK_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

/** Zeitpunkte je Eintrag; mit 8 Kanälen 504 Byte Nutzlast (FORMAT.md 4) */
#define RMS_PACK_POINTS 30u

/** Zustand des Sammlers. */
struct rms_pack {
	struct nilm_rms out;   /**< fertiger Eintrag, wenn eine Funktion true liefert */
	uint16_t interval_ms;  /**< Vielfaches von 1000 */
	uint8_t n, n_ch, mask; /**< fertige Zeitpunkte, Zahl der Kanäle, Kanalmaske */
	uint8_t n_sec;         /**< Sekunden im laufenden Intervall */
	uint64_t t_last_us;    /**< letzter Wert, zur Lückenerkennung */
	uint64_t t_point_us;   /**< Ende des letzten vollständigen Intervalls */
	double sq[NILM_N_CH];  /**< Summe der Quadrate im laufenden Intervall, mA² */
	/** Werte in mA, Anordnung wie in nilm_rms */
	uint16_t values[NILM_RMS_MAX_VALUES];
};

/**
 * @brief Sammler leeren.
 *
 * @param[out] p Sammler
 * @param[in] interval_ms Mittelungsdauer je Zeitpunkt, Vielfaches von 1000
 */
void rms_pack_init(struct rms_pack *p, uint16_t interval_ms);

/**
 * @brief Einen 1-s-Wert aufnehmen.
 *
 * Lücke, andere Kanalmaske oder anderes Intervall schließen die bisherige Reihe ab.
 *
 * @param[in,out] p Sammler
 * @param[in] t_us Ende der Sekunde, Einheitenzeit in us
 * @param[in] ma Effektivwert je Kanal in mA
 * @param[in] mask freigegebene Kanäle, Bit k = Kanal k
 * @param[in] interval_ms Mittelungsdauer je Zeitpunkt, Vielfaches von 1000
 * @return true, wenn p->out eine fertige Reihe enthält, die zu schreiben ist
 */
bool rms_pack_add(struct rms_pack *p, uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t mask,
		  uint16_t interval_ms);

/**
 * @brief Angefangene Reihe abschließen.
 *
 * Ein noch unvollständiges Intervall wird verworfen.
 *
 * @param[in,out] p Sammler
 * @return true, wenn p->out zu schreiben ist; false, wenn nichts gesammelt war
 */
bool rms_pack_flush(struct rms_pack *p);

#endif /* NILM_RMS_PACK_H */
