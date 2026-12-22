/*
 * Zeitabgleich mit dem Pi, Seite der Einheit (proto/FORMAT.md 8, Softwareplan
 * 8.3/8.4). Reine Buchführung ohne Zephyr und ohne Netz: net baut damit die
 * Pakete und reicht die Antworten mit ihrer Empfangszeit herein. Gerechnet
 * wird auf dem Pi; die Einheit kennt ihre UTC-Zeit nicht.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_TSYNC_H
#define NILM_TSYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

#define TSYNC_PORT      5690u
#define TSYNC_N         8u     /* Anfragen je Serie (Plan 8.4) */
#define TSYNC_GAP_MS    150u
#define TSYNC_JITTER_MS 20u    /* gegen gleichbleibende Lage zum Poll-Takt */
#define TSYNC_POLL_MS   20u    /* Poll-Periode während der Serie */

struct tsync {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;            /* nächste Nummer, je Epoche ab 0 */
	uint32_t prev_seq;       /* letzter beantworteter Austausch */
	uint64_t prev_t4_us;
	uint32_t sent, answered;
	uint64_t last_ok_us;     /* Empfang der letzten Antwort, 0 = nie */
	uint64_t last_utc_ns;    /* Pi-Uhr in dieser Antwort (t3), nur zur Anzeige */
};

void tsync_init(struct tsync *s, uint16_t unit_id, uint32_t boot_id);

/* Anfrage bauen; t1_us unmittelbar vor dem Aufruf nehmen */
int tsync_request(struct tsync *s, uint64_t t1_us, uint8_t *buf, size_t cap);
/* Nachtrag am Ende der Serie: bringt t4 der letzten Antwort zum Pi; 0 = nichts zu senden */
int tsync_followup(struct tsync *s, uint8_t *buf, size_t cap);
/* true, wenn die Antwort zu dieser Einheit und Epoche gehört und neu ist */
bool tsync_response(struct tsync *s, const uint8_t *buf, size_t len, uint64_t t4_us);

#endif /* NILM_TSYNC_H */
