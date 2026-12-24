/*
 * Umsetzung zu net_plan.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "net_plan.h"

void net_plan_init(struct net_plan *p, int64_t now_ms)
{
	memset(p, 0, sizeof(*p));
	p->next_status = now_ms;
	p->next_sync = now_ms;
}

uint8_t net_plan_ev_max(uint16_t max_payload)
{
	uint32_t n = max_payload > NILM_EV_FIXED_LEN
			     ? (max_payload - NILM_EV_FIXED_LEN) / NILM_EV_REC_SIZE : 0u;

	return (uint8_t)(n < 1u ? 1u : n > NET_EV_BUNDLE ? NET_EV_BUNDLE : n);
}

uint16_t net_plan_raw_max(uint16_t max_payload)
{
	uint32_t n = max_payload > NILM_RAW_FIXED_LEN ? (max_payload - NILM_RAW_FIXED_LEN) / 3u : 0u;

	return (uint16_t)(n < 1u ? 1u : n > NILM_RAW_MAX_COUNT ? NILM_RAW_MAX_COUNT : n);
}

uint32_t net_plan_backoff_ms(uint32_t attempt)
{
	return attempt >= 5u ? 300000u : 10000u << attempt;
}

enum net_action net_plan_next(struct net_plan *p, const struct net_plan_cfg *c, int64_t now,
			      uint32_t *wait_ms)
{
	enum net_action a = NET_WAIT;
	int64_t due;

	/* Die Bündelzeit läuft ab dem ersten wartenden Event, weitere verlängern sie nicht */
	if (p->pending_ev == 0u) {
		p->ev_waiting = false;
	} else if (!p->ev_waiting) {
		p->ev_waiting = true;
		p->ev_since = now;
	}
	/*
	 * Rangfolge: Status zuerst, er bringt mit der Quittung neue Aufträge (Konfiguration,
	 * Zeitabgleich). Events vor dem Zeitabgleich, weil sie der Zweck der Einheit sind.
	 * Zeitabgleich vor RMS und Rohdaten, sonst käme er beim Nachsenden eines vollen Speichers
	 * stundenlang nicht dran.
	 */
	due = p->next_status < p->next_sync ? p->next_status : p->next_sync;
	if (now < p->hold_until) {
		due = p->hold_until;
	} else if (p->want_status || now >= p->next_status) {
		a = NET_STATUS;
	} else if (p->want_config) {
		a = NET_CONFIG;
	} else if (p->ev_waiting && (p->want_send || now - p->ev_since >= c->bundle_ms ||
				     p->pending_ev >= net_plan_ev_max(c->max_payload))) {
		a = NET_EVENTS;
	} else if (p->want_sync || now >= p->next_sync) {
		a = NET_SYNC;
	} else if (p->pending_rms > 0u) {
		a = NET_RMS;
	} else if (p->pending_raw > 0u) {
		a = NET_RAW;
	} else {
		p->want_send = false; /* alles Verlangte ist gesendet */
		if (p->ev_waiting && p->ev_since + c->bundle_ms < due) {
			due = p->ev_since + c->bundle_ms;
		}
	}
	/* Ablehnungen zählen nur, solange dieselbe Aufgabe wiederholt wird */
	if (a != p->last && a != NET_WAIT) {
		p->last = a;
		p->rejects = 0;
	}
	*wait_ms = a != NET_WAIT || due <= now ? 0u : (uint32_t)(due - now);
	return a;
}

bool net_plan_done(struct net_plan *p, const struct net_plan_cfg *c, enum net_action a,
		   enum net_result res, int64_t now)
{
	bool drop = false;

	/*
	 * Keine Antwort heißt nur, dass der Weg gestört ist, nicht dass die Nachricht falsch ist:
	 * Die Aufgabe bleibt fällig und wird nie verworfen.
	 */
	if (res == NET_NO_ANSWER) {
		if (a == NET_SYNC) {
			/* eine Serie ohne Antwort hält die Messdaten nicht auf */
			p->want_sync = false;
			p->next_sync = now + 10000;
		}
		return false;
	}
	if (res == NET_LATER) {
		p->hold_until = now + NET_LATER_MS; /* gilt für alle Aufgaben */
		return false;
	}
	if (res == NET_REJECTED) {
		drop = ++p->rejects >= NET_REJECT_MAX;
		if (!drop) {
			return false;
		}
	}
	/* Erledigt oder verworfen: für den Zeitplan ist beides dasselbe */
	p->rejects = 0;
	switch (a) {
	case NET_STATUS:
		p->want_status = false;
		p->next_status = now + c->status_ms;
		break;
	case NET_CONFIG:
		p->want_config = false;
		break;
	case NET_SYNC:
		p->want_sync = false;
		p->next_sync = now + c->sync_ms;
		break;
	case NET_EVENTS:
		p->ev_waiting = false; /* Rest beginnt eine neue Bündelzeit */
		break;
	default:
		break;
	}
	return drop;
}
