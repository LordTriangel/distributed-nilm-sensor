/*
 * Umsetzung zu rms_pack.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "rms_pack.h"

/*
 * Der Pi rechnet die Zeiten eines Pakets aus t_last und dem Intervall
 * zurück (FORMAT.md 4). Ein Paket endet deshalb an jeder Lücke; 100 ms
 * Toleranz deckt die 0,06 ms je Sekunde bei 3906,25 SPS ab.
 */
#define GAP_TOL_US 100000

void rms_pack_init(struct rms_pack *p, uint16_t interval_ms)
{
	memset(p, 0, sizeof(*p));
	p->interval_ms = interval_ms;
}

bool rms_pack_flush(struct rms_pack *p)
{
	bool any = p->n > 0u;

	if (any) {
		p->out = (struct nilm_rms){
			.t_last_us = p->t_point_us, .interval_ms = p->interval_ms, .n = p->n,
			.ch_mask = p->mask,
		};
		memcpy(p->out.values, p->values, (size_t)p->n * p->n_ch * sizeof(p->values[0]));
	}
	p->n = 0;
	p->n_sec = 0;
	memset(p->sq, 0, sizeof(p->sq));
	return any;
}

bool rms_pack_add(struct rms_pack *p, uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t mask,
		  uint16_t interval_ms)
{
	int64_t dt = (int64_t)(t_us - p->t_last_us) - 1000000;
	bool done = false;

	if (mask != p->mask || interval_ms != p->interval_ms || dt > GAP_TOL_US || dt < -GAP_TOL_US) {
		done = rms_pack_flush(p);
		p->mask = mask;
		p->interval_ms = interval_ms;
		p->n_ch = 0;
		for (unsigned int i = 0; i < NILM_N_CH; i++) {
			p->n_ch += (mask >> i) & 1u;
		}
	}
	p->t_last_us = t_us;
	if (mask == 0u) {
		return done;
	}
	/* Mittelwert der Quadrate, nicht der Ströme: nur so ist das Ergebnis ein Effektivwert */
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		p->sq[i] += (double)ma[i] * ma[i];
	}
	if (++p->n_sec * 1000u < p->interval_ms) {
		return done;
	}
	for (unsigned int i = 0, k = (unsigned int)p->n * p->n_ch; i < NILM_N_CH; i++) {
		if ((mask >> i) & 1u) {
			p->values[k++] = (uint16_t)lrint(sqrt(p->sq[i] / p->n_sec));
		}
		p->sq[i] = 0.0;
	}
	p->n_sec = 0;
	p->t_point_us = t_us;
	p->n++;
	/* done und voll zugleich geht nicht: nach dem Leeren ist n = 1 */
	return p->n == RMS_PACK_POINTS ? rms_pack_flush(p) : done;
}
