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

void net_plan_attached(struct net_plan *p)
{
	p->hold_until = 0;
	p->unanswered = 0;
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

/**
 * @brief Gesetzte Bits zählen.
 *
 * @param[in] mask Kanalmaske
 * @return Zahl der Kanäle
 */
static uint8_t n_channels(uint8_t mask)
{
	uint8_t n = 0;

	for (; mask != 0u; mask &= (uint8_t)(mask - 1u)) {
		n++;
	}
	return n;
}

uint8_t net_plan_rms_max(uint16_t max_payload, uint8_t ch_mask)
{
	uint32_t point = 2u * n_channels(ch_mask);
	uint32_t n = max_payload > NILM_RMS_FIXED_LEN && point > 0u
			     ? (max_payload - NILM_RMS_FIXED_LEN) / point : 0u;

	return (uint8_t)(n < 1u ? 1u : n > UINT8_MAX ? UINT8_MAX : n);
}

void net_plan_rms_part(const struct nilm_rms *all, uint8_t first, uint8_t max_points,
		       struct nilm_rms *part)
{
	uint32_t k = n_channels(all->ch_mask);
	uint8_t left = (uint8_t)(all->n - first);

	part->unit_id = all->unit_id;
	part->boot_id = all->boot_id;
	part->seq = all->seq;
	part->interval_ms = all->interval_ms;
	part->ch_mask = all->ch_mask;
	part->n = left < max_points ? left : max_points;
	/* t_last_us gehört zum letzten Zeitpunkt des Teils, nicht der Reihe */
	part->t_last_us = all->t_last_us -
			  (uint64_t)(left - part->n) * all->interval_ms * 1000u;
	memcpy(part->values, &all->values[first * k], part->n * k * sizeof(part->values[0]));
}

uint32_t net_plan_backoff_ms(uint32_t attempt)
{
	return attempt >= 5u ? 300000u : 10000u << attempt;
}

/**
 * @brief Früheren von zwei Zeitpunkten bestimmen.
 *
 * @param[in] a Zeit in ms
 * @param[in] b Zeit in ms
 * @return kleinere der beiden
 */
static int64_t earlier(int64_t a, int64_t b)
{
	return a < b ? a : b;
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
	 * Rangfolge: Hello vor allem anderen, der Pi braucht die Kalibrierung zu den Daten. Dann
	 * der Status, er bringt mit der Quittung neue Aufträge (Konfiguration,
	 * Zeitabgleich). Events vor dem Zeitabgleich, weil sie der Zweck der Einheit sind.
	 * Zeitabgleich vor RMS und Rohdaten, sonst käme er beim Nachsenden eines vollen Speichers
	 * stundenlang nicht dran.
	 */
	due = earlier(p->next_status, p->next_sync);
	if (now < p->hold_until) {
		due = p->hold_until;
	} else if (p->want_hello) {
		a = NET_HELLO;
	} else if (p->want_status || now >= p->next_status) {
		a = NET_STATUS;
	} else if (p->want_config) {
		a = NET_CONFIG;
	} else if (p->ev_waiting && now >= p->skip_until[NET_EVENTS] &&
		   (p->want_send || now - p->ev_since >= c->bundle_ms ||
		    p->pending_ev >= net_plan_ev_max(c->max_payload))) {
		a = NET_EVENTS;
	} else if ((p->want_sync && now >= p->sync_hold) || now >= p->next_sync) {
		a = NET_SYNC;
	} else if (p->pending_rms > 0u && now >= p->skip_until[NET_RMS]) {
		a = NET_RMS;
	} else if (p->pending_raw > 0u && now >= p->skip_until[NET_RAW]) {
		a = NET_RAW;
	} else {
		p->want_send = false; /* alles Verlangte ist gesendet */
		if (p->ev_waiting) {
			int64_t t = p->ev_since + c->bundle_ms;

			/* pausierte Events: sonst läge der Termin schon in der Vergangenheit */
			due = earlier(due, t > p->skip_until[NET_EVENTS]
						   ? t : p->skip_until[NET_EVENTS]);
		}
		/* wartet hier noch etwas, dann nur wegen der Pause seiner Datenart */
		if (p->pending_rms > 0u) {
			due = earlier(due, p->skip_until[NET_RMS]);
		}
		if (p->pending_raw > 0u) {
			due = earlier(due, p->skip_until[NET_RAW]);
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
			p->next_sync = now + NET_LATER_MS;
			/*
			 * Ohne Zeitdienst fordert der Pi mit jeder Quittung einen Zeitabgleich
			 * an; ohne Sperre folgte dann auf jede Nachricht eine leere Serie.
			 */
			p->sync_hold = p->next_sync;
			return false;
		}
		/* Serien zählen nicht mit: Zeitdienst und CoAP-Dienst sind zwei Programme */
		if (p->unanswered < NET_SILENT_AFTER) {
			p->unanswered++;
		}
		if (p->unanswered >= NET_SILENT_AFTER) {
			p->hold_until = now + NET_SILENT_MS;
		}
		return false;
	}
	if (res == NET_UNREADABLE) {
		/* Fehler im eigenen Flash; alles andere hat damit nichts zu tun */
		p->skip_until[a] = now + NET_LATER_MS;
		return false;
	}
	if (a != NET_SYNC) {
		p->unanswered = 0;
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
	case NET_HELLO:
	case NET_STATUS:
		p->want_hello = false; /* bei NET_STATUS ohnehin schon false */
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
