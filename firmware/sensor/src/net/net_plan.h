/*
 * Sendeplanung (Softwareplan 4.8) ohne Zephyr und ohne Netz: Was ist als
 * Nächstes dran, und wann wird die nächste Entscheidung fällig? net führt
 * immer genau einen Austausch aus und fragt danach wieder. Läuft im
 * net-Thread, ohne Sperre.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_NET_PLAN_H
#define NILM_NET_PLAN_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

#define NET_EV_BUNDLE 14u  /**< Events je Nachricht (Plan 4.8); 15 passen */

/** Aufgabe für net. Die Rangfolge steht in net_plan_next(). */
enum net_action {
	NET_WAIT = 0, /**< nichts fällig, *wait_ms warten */
	NET_STATUS,   /**< Statusmeldung (POST s) */
	NET_CONFIG,   /**< Konfiguration holen (GET c) */
	NET_EVENTS,   /**< Events (POST e) */
	NET_SYNC,     /**< Zeitabgleich (UDP 5690) */
	NET_RMS,      /**< Effektivwerte (POST r) */
	NET_RAW,      /**< Stück eines Rohdatenfensters (POST w) */
};

/** Ausgang eines Austauschs, Eingabe für net_plan_done(). */
enum net_result {
	NET_OK = 0,    /**< quittiert oder nichts zu tun */
	NET_NO_ANSWER, /**< Zeitüberschreitung: sofort wiederholen, nie verwerfen */
	NET_REJECTED,  /**< 4.xx: nach NET_REJECT_MAX Versuchen verwerfen */
	NET_LATER,     /**< 5.xx oder Quittung ohne Fortschritt: nach NET_LATER_MS wieder */
};

#define NET_REJECT_MAX 3u     /**< Ablehnungen, nach denen eine Nachricht verworfen wird */
#define NET_LATER_MS   10000u /**< Sendepause nach NET_LATER in ms */

/** Abstände aus der Konfiguration in ms und größte Nutzlast in Byte. */
struct net_plan_cfg {
	uint32_t bundle_ms, sync_ms, status_ms;
	uint16_t max_payload;
};

/** Zustand der Sendeplanung. Zeiten in ms wie k_uptime_get(). */
struct net_plan {
	/* Bestand, vor jeder Entscheidung vom Aufrufer gesetzt */
	uint32_t pending_ev, pending_rms, pending_raw;
	/* Anforderungen, bis zur Erledigung gesetzt */
	bool want_status, want_sync, want_config, want_send;
	/* intern */
	bool ev_waiting;      /**< es warten Events, ev_since gilt */
	/** Beginn der Bündelzeit, nächste Termine, Ende einer Sendepause (NET_LATER) */
	int64_t ev_since, next_sync, next_status, hold_until;
	uint8_t rejects;      /**< Ablehnungen der aktuellen Aufgabe in Folge */
	enum net_action last; /**< zuletzt gewählte Aufgabe, zu ihr gehört rejects */
};

/**
 * @brief Sendeplanung zurücksetzen; Status und Zeitabgleich sind sofort fällig.
 *
 * @param[out] p Zustand der Sendeplanung
 * @param[in] now_ms aktuelle Zeit in ms
 */
void net_plan_init(struct net_plan *p, int64_t now_ms);

/**
 * @brief Nächste Aufgabe wählen. Vorher den Bestand (pending_*) in p setzen.
 *
 * @param[in,out] p Zustand der Sendeplanung
 * @param[in] c Abstände und Paketgröße
 * @param[in] now_ms aktuelle Zeit in ms
 * @param[out] wait_ms bei NET_WAIT: Zeit bis zur nächsten Entscheidung in ms, sonst 0
 * @return Aufgabe oder NET_WAIT
 */
enum net_action net_plan_next(struct net_plan *p, const struct net_plan_cfg *c, int64_t now_ms,
			      uint32_t *wait_ms);

/**
 * @brief Ergebnis einer Aufgabe eintragen und den nächsten Termin setzen.
 *
 * @param[in,out] p Zustand der Sendeplanung
 * @param[in] c Abstände und Paketgröße
 * @param[in] a ausgeführte Aufgabe
 * @param[in] res Ergebnis des Austauschs
 * @param[in] now_ms aktuelle Zeit in ms
 * @return true, wenn die Nachricht zu verwerfen ist (NET_REJECT_MAX-mal abgelehnt)
 */
bool net_plan_done(struct net_plan *p, const struct net_plan_cfg *c, enum net_action a,
		   enum net_result res, int64_t now_ms);

/**
 * @brief Wie viele Events in eine Nachricht passen.
 *
 * @param[in] max_payload größte Nutzlast in Byte
 * @return 1 bis NET_EV_BUNDLE
 */
uint8_t net_plan_ev_max(uint16_t max_payload);

/**
 * @brief Wie viele Abtastwerte in eine Nachricht passen.
 *
 * @param[in] max_payload größte Nutzlast in Byte
 * @return 1 bis NILM_RAW_MAX_COUNT
 */
uint16_t net_plan_raw_max(uint16_t max_payload);

/**
 * @brief Wartezeit bis zum nächsten Anmeldeversuch im Zustand GETRENNT: 10 s verdoppelnd bis 5 min.
 *
 * @param[in] attempt bisherige Versuche, ab 0
 * @return Wartezeit in ms
 */
uint32_t net_plan_backoff_ms(uint32_t attempt);

#endif /* NILM_NET_PLAN_H */
