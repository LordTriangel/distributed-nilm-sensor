/*
 * Zeitabgleich mit dem Pi, Seite der Einheit (proto/FORMAT.md 8, Softwareplan
 * 8.3/8.4). Reine Buchführung ohne Zephyr und ohne Netz: net baut damit die
 * Pakete und reicht die Antworten mit ihrer Empfangszeit herein. Gerechnet
 * wird auf dem Pi; die Einheit kennt ihre UTC-Zeit nicht.
 *
 * Ohne eigene Sperre: Anfragen baut der net-Thread, Antworten kommen aus der
 * Workqueue von OpenThread. net schützt beides mit der OpenThread-Sperre.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_TSYNC_H
#define NILM_TSYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

#define TSYNC_PORT      5690u /**< UDP-Port auf dem Pi */
#define TSYNC_N         8u    /**< Anfragen je Serie (Plan 8.4) */
#define TSYNC_GAP_MS    150u  /**< Grundabstand der Anfragen einer Serie in ms */
#define TSYNC_JITTER_MS 20u   /**< gegen gleichbleibende Lage zum Poll-Takt */
#define TSYNC_POLL_MS   20u   /**< Poll-Periode während der Serie */

/** Zustand des Zeitabgleichs eines Starts. */
struct tsync {
	uint16_t unit_id;        /**< Kennung der Einheit */
	uint32_t boot_id;        /**< Epoche; Antworten mit anderer zählen nicht */
	uint32_t seq;            /**< nächste Nummer, je Epoche ab 0 */
	uint32_t prev_seq;       /**< letzter beantworteter Austausch */
	uint64_t prev_t4_us;     /**< Empfangszeit der Antwort auf prev_seq */
	uint32_t sent, answered; /**< Anfragen und angenommene Antworten seit dem Start */
	uint64_t last_ok_us;     /**< Empfang der letzten Antwort, 0 = nie */
	uint64_t last_utc_ns;    /**< Pi-Uhr in dieser Antwort (t3), nur zur Anzeige */
};

/**
 * @brief Zeitabgleich für diesen Start beginnen.
 *
 * @param[out] s Zustand des Zeitabgleichs
 * @param[in] unit_id Kennung der Einheit
 * @param[in] boot_id Kennung dieses Starts
 */
void tsync_init(struct tsync *s, uint16_t unit_id, uint32_t boot_id);

/**
 * @brief Anfrage bauen.
 *
 * @param[in,out] s Zustand des Zeitabgleichs
 * @param[in] t1_us Sendezeit; unmittelbar vor dem Aufruf mit diag_now_us() nehmen
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int tsync_request(struct tsync *s, uint64_t t1_us, uint8_t *buf, size_t cap);

/**
 * @brief Nachtrag am Ende der Serie bauen: bringt die Empfangszeit t4 der letzten Antwort zum Pi.
 *
 * @param[in,out] s Zustand des Zeitabgleichs
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge in Byte, 0 = nichts zu senden, negativ = Fehler NILM_PROTO_E_*
 */
int tsync_followup(struct tsync *s, uint8_t *buf, size_t cap);

/**
 * @brief Antwort des Pi auswerten und ihre Empfangszeit merken.
 *
 * @param[in,out] s Zustand des Zeitabgleichs
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der Bytes
 * @param[in] t4_us Empfangszeit in us
 * @return true, wenn sie zu dieser Einheit und diesem Start gehört und neu ist
 */
bool tsync_response(struct tsync *s, const uint8_t *buf, size_t len, uint64_t t4_us);

#endif /* NILM_TSYNC_H */
