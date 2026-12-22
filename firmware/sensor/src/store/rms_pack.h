/*
 * Sammelt 1-s-Effektivwerte zu einem Eintrag für rms_log (= ein Funkpaket
 * POST r, Softwareplan 4.7). Ohne Zephyr.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_RMS_PACK_H
#define NILM_RMS_PACK_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

#define RMS_PACK_POINTS 30u

struct rms_pack {
	struct nilm_rms out;       /* fertiger Eintrag, wenn eine Funktion true liefert */
	uint16_t interval_ms;      /* Vielfaches von 1000 */
	uint8_t n, n_ch, mask;
	uint8_t n_sec;             /* Sekunden im laufenden Intervall */
	uint64_t t_last_us;        /* letzter Wert, zur Lückenerkennung */
	uint64_t t_point_us;       /* Ende des letzten vollständigen Intervalls */
	double sq[NILM_N_CH];
	uint16_t values[NILM_RMS_MAX_VALUES];
};

void rms_pack_init(struct rms_pack *p, uint16_t interval_ms);
/* true: p->out ist zu schreiben */
bool rms_pack_add(struct rms_pack *p, uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t mask,
		  uint16_t interval_ms);
bool rms_pack_flush(struct rms_pack *p);

#endif /* NILM_RMS_PACK_H */
