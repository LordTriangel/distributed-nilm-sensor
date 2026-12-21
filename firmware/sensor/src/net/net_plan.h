/*
 * Sendeplanung (Softwareplan 4.8) ohne Zephyr und ohne Netz: Was ist als
 * Nächstes dran, und wann wird die nächste Entscheidung fällig? net führt
 * immer genau einen Austausch aus und fragt danach wieder.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_NET_PLAN_H
#define NILM_NET_PLAN_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

#define NET_EV_BUNDLE 14u  /* Events je Nachricht (Plan 4.8); 15 passen */

enum net_action {
	NET_WAIT = 0,   /* nichts fällig, *wait_ms warten */
	NET_STATUS,
	NET_CONFIG,
	NET_EVENTS,
	NET_SYNC,
	NET_RMS,
	NET_RAW,
};

enum net_result {
	NET_OK = 0,
	NET_NO_ANSWER,  /* Zeitüberschreitung: sofort wiederholen, nie verwerfen */
	NET_REJECTED,   /* 4.xx: nach NET_REJECT_MAX Versuchen verwerfen */
	NET_LATER,      /* 5.xx oder Quittung ohne Fortschritt: nach NET_LATER_MS wieder */
};

#define NET_REJECT_MAX 3u
#define NET_LATER_MS   10000u

struct net_plan_cfg {
	uint32_t bundle_ms, sync_ms, status_ms;
	uint16_t max_payload;
};

struct net_plan {
	/* Bestand, vor jeder Entscheidung vom Aufrufer gesetzt */
	uint32_t pending_ev, pending_rms, pending_raw;
	/* Anforderungen, bis zur Erledigung gesetzt */
	bool want_status, want_sync, want_config, want_send;
	/* intern */
	bool ev_waiting;
	int64_t ev_since, next_sync, next_status, hold_until;
	uint8_t rejects;
	enum net_action last;
};

void net_plan_init(struct net_plan *p, int64_t now_ms);
enum net_action net_plan_next(struct net_plan *p, const struct net_plan_cfg *c, int64_t now_ms,
			      uint32_t *wait_ms);
/* Ergebnis des Austauschs a; true: die Nachricht ist zu verwerfen (dreimal abgelehnt) */
bool net_plan_done(struct net_plan *p, const struct net_plan_cfg *c, enum net_action a,
		   enum net_result res, int64_t now_ms);

/* Wie viele Events bzw. Abtastwerte in max_payload Byte passen */
uint8_t net_plan_ev_max(uint16_t max_payload);
uint16_t net_plan_raw_max(uint16_t max_payload);

/* Wartezeit bis zum nächsten Anmeldeversuch im Zustand GETRENNT: 10 s verdoppelnd bis 5 min */
uint32_t net_plan_backoff_ms(uint32_t attempt);

#endif /* NILM_NET_PLAN_H */
