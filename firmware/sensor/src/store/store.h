/*
 * Speicher für Events, RMS-Reihen und Rohdatenfenster im externen Flash
 * (Softwareplan 4.7). store ist alleiniger Eigentümer der Ringe: jeder
 * Aufruf nimmt die Sperre, net bekommt Kopien und hält nie eine Position im
 * Flash über einen Funkaustausch hinweg.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_STORE_H
#define NILM_STORE_H

#include <stdint.h>

#include "proto/nilm_proto.h"

enum store_kind { STORE_EV = 0, STORE_RMS, STORE_RAW, STORE_KINDS };

struct store_raw_info {
	uint32_t raw_id;
	uint32_t boot_id;
	uint64_t t_first_us;
	float lsb_na;
	uint16_t n_samples;
	uint8_t ch;
};

struct store_stats {
	uint32_t next[STORE_KINDS];   /* nächste zu vergebende Nummer */
	uint32_t ack[STORE_KINDS];
	uint32_t lost[STORE_KINDS];   /* unquittiert überschrieben oder unlesbar */
	uint8_t fill_pct[STORE_KINDS];
	uint32_t write_errors;
	uint32_t formats;
};

/* Ringe öffnen, Nummern und Quittungsstand wiederherstellen */
int store_init(uint32_t boot_id);
uint32_t store_boot_id(void);

int store_event_put(const struct nilm_event *ev);
/* unit_id, boot_id und seq in m werden ignoriert und beim Lesen gesetzt */
int store_rms_put(const struct nilm_rms *m);
/* data: 3 * n_samples Byte int24 LE; setzt info->raw_id */
int store_raw_put(struct store_raw_info *info, const uint8_t *data);

/*
 * Nächstes Bündel ohne unit_id. Endet am Wechsel der boot_id und an jeder
 * Lücke in den Nummern (FORMAT.md 1.4). -ENOENT: nichts da.
 */
int store_events_peek(struct nilm_events *m, uint8_t max);
int store_rms_peek(struct nilm_rms *m);
int store_raw_peek(struct store_raw_info *info);
/* Stück des Fensters raw_id ab offset; -ENOENT, wenn es überschrieben wurde */
int store_raw_read(uint32_t raw_id, uint16_t offset, uint16_t count, int32_t *samples);

/* Wartende Einträge (Nummern) */
uint32_t store_pending(enum store_kind kind);
void store_ack(enum store_kind kind, uint32_t seq);

/* Fortlaufende Nummer der Statusmeldung, zählt über Neustarts weiter */
uint32_t store_status_seq_next(void);

/* Quittungsstand sofort sichern (vor System OFF) */
void store_flush(void);
void store_stats_get(struct store_stats *st);

#endif /* NILM_STORE_H */
