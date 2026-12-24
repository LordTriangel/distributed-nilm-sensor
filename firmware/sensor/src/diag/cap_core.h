/*
 * Rechenkern des Mitschnitts (`cap run`, `cap rms`) ohne Zephyr: Grundlinie,
 * Auslösung, Ringpuffer und Effektivwert, Rahmen für Rahmen. cap.c darüber
 * kümmert sich um Threads, Shell und Ausgabe.
 *
 * Ablauf: cap_core_run() oder cap_core_rms() legt den Auftrag an, dann je
 * Rahmen cap_core_feed(), bis es true liefert. Ohne eigene Sperre.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_CAP_CORE_H
#define NILM_CAP_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "ads131m08_ll.h"

/** Phase eines Auftrags. */
enum cap_phase {
	CAP_IDLE = 0, /**< kein Auftrag oder fertig */
	CAP_BASELINE, /**< Grundlinie vor einer Auslösung mitteln */
	CAP_RUN,      /**< Rahmen in den Ring schreiben */
	CAP_RMS,      /**< Summen für den Effektivwert bilden */
};

/** Auftrag und Fortschritt; nach dem Ende stehen hier die Ergebnisse. */
struct cap_job {
	enum cap_phase phase; /**< laufende Phase */
	uint32_t crc_err;     /**< Rahmen mit falschem CRC, ohne die der Grundlinie */

	/* Mitschnitt */
	uint8_t *buf;         /**< Ring für want Rahmen, je Rahmen 3 Byte je Kanal der Maske */
	uint8_t mask;         /**< aufgezeichnete Kanäle, Bit k = Kanal k */
	uint8_t nch;          /**< Anzahl der Kanäle in mask */
	uint32_t want;        /**< Länge des Rings in Rahmen */
	uint32_t pre;         /**< Vorlauf vor der Auslösung in Rahmen */
	uint32_t n;           /**< geschriebene Rahmen, auch überschriebene */
	uint32_t stop_n;      /**< Ende nach so vielen Rahmen */
	uint32_t base_target; /**< Rahmen für die Grundlinie */
	uint32_t base_n;      /**< davon schon gemittelt */
	int64_t base_sum[ADS_CHANNELS]; /**< Summe für die Grundlinie in LSB */
	int32_t base[ADS_CHANNELS];     /**< Grundlinie in LSB */
	int32_t thr;          /**< Auslöseschwelle in LSB, 0 = sofort */
	int32_t trig;         /**< Rahmen der Auslösung ab Beginn der Aufnahme, -1 = keine */
	uint32_t clip;        /**< Werte am Vollausschlag */

	/* Effektivwert */
	uint32_t rms_target;  /**< Rahmen insgesamt, auch fehlerhafte */
	uint32_t rms_frames;  /**< gültige Rahmen */
	int64_t sum[ADS_CHANNELS]; /**< Summe in LSB */
	int64_t sq[ADS_CHANNELS];  /**< Summe der Quadrate; reicht für 10 s Vollausschlag */
	int32_t min[ADS_CHANNELS]; /**< kleinster Wert in LSB */
	int32_t max[ADS_CHANNELS]; /**< größter Wert in LSB */
};

/** Effektivwert eines Kanals in LSB, ohne Gleichanteil. */
struct cap_rms {
	double mean; /**< Gleichanteil */
	double rms;  /**< Effektivwert */
	double peak; /**< größte Abweichung vom Gleichanteil */
};

/**
 * @brief Mitschnitt anlegen.
 *
 * Mit thr > 0 läuft der Ring nach der Grundlinie, bis ein Kanal um mehr als thr davon abweicht,
 * und danach noch want - pre Rahmen.
 *
 * @param[out] j Auftrag
 * @param[in] buf Ring, mindestens want * 3 * Anzahl der Kanäle Byte
 * @param[in] mask Kanäle, nicht 0
 * @param[in] want Länge in Rahmen, mindestens 1
 * @param[in] thr Auslöseschwelle in LSB, 0 = sofort
 * @param[in] pre Vorlauf in Rahmen, kleiner als want; nur mit thr > 0
 * @param[in] base_frames Rahmen für die Grundlinie, mindestens 1; nur mit thr > 0
 */
void cap_core_run(struct cap_job *j, uint8_t *buf, uint8_t mask, uint32_t want, int32_t thr,
		  uint32_t pre, uint32_t base_frames);

/**
 * @brief Messung der Effektivwerte aller Kanäle anlegen.
 *
 * @param[out] j Auftrag
 * @param[in] frames Anzahl der Rahmen, mindestens 1
 */
void cap_core_rms(struct cap_job *j, uint32_t frames);

/**
 * @brief Einen Rahmen verarbeiten.
 *
 * @param[in,out] j Auftrag
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 * @return true, wenn der Auftrag fertig ist; weitere Rahmen bleiben ohne Wirkung
 */
bool cap_core_feed(struct cap_job *j, const uint8_t *f);

/**
 * @brief Lage des fertigen Mitschnitts im Ring bestimmen.
 *
 * @param[in] j fertiger Auftrag
 * @param[out] frames gültige Rahmen
 * @param[out] start Ringplatz des ältesten Rahmens
 * @param[out] trig Rahmen der Auslösung, gezählt ab dem ältesten, -1 = keine
 */
void cap_core_span(const struct cap_job *j, uint32_t *frames, uint32_t *start, int32_t *trig);

/**
 * @brief Ergebnis eines Kanals nach cap_core_rms() ausrechnen.
 *
 * @param[in] j fertiger Auftrag mit rms_frames > 0
 * @param[in] ch Kanal 0 bis 7
 * @return Gleichanteil, Effektivwert und Spitze in LSB
 */
struct cap_rms cap_core_rms_get(const struct cap_job *j, unsigned int ch);

#endif /* NILM_CAP_CORE_H */
