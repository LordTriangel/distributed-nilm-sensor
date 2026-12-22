/*
 * Brücke für test_c_vs_ref.py: Rechenkern der Firmware (det_core.c) als
 * Bibliothek am PC. Kopiert Events, 1-s-Werte und Rohdatenfenster in flache
 * Felder, die ctypes direkt lesen kann.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include "det_core.h"

struct host_event {
	double t_start_us, i_pre, i_post, i_os, i_peak;
	int32_t start, dur_ms, ch, kind, flags;
	int32_t raw_n, raw_first;   /* raw_n = 0: ohne Fenster */
	double raw_t_us;
};

struct host_out {
	struct host_event *ev;
	int32_t *raw;               /* je Event DET_RAW_MAX Werte */
	float *rms;                 /* je Sekunde DET_CH Werte */
	int32_t max_ev, n_ev, max_rms, n_rms;
	int32_t keep_slots;         /* 1 = Fenster nie freigeben (voller Flash) */
};

static void on_event(void *user, const struct det_event *e, struct det_slot *s)
{
	struct host_out *o = user;
	struct host_event *h;

	if (o->n_ev >= o->max_ev) {
		abort();
	}
	h = &o->ev[o->n_ev];
	*h = (struct host_event){
		.t_start_us = (double)e->t_start_us, .i_pre = e->i_pre_ma, .i_post = e->i_post_ma,
		.i_os = e->i_os_ma, .i_peak = e->i_peak_ma, .start = (int32_t)e->start,
		.dur_ms = e->dur_ms, .ch = e->ch, .kind = e->kind, .flags = e->flags,
	};
	if (s != NULL) {
		h->raw_n = s->n;
		h->raw_first = (int32_t)s->first;
		h->raw_t_us = (double)s->t_first_us;
		for (uint32_t i = 0; i < s->n; i++) {
			const uint8_t *p = &s->data[3u * i];
			uint32_t u = p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);

			o->raw[(size_t)o->n_ev * DET_RAW_MAX + i] = (int32_t)(u << 8) >> 8;
		}
		if (!o->keep_slots) {
			s->state = DET_SLOT_FREE;
		}
	}
	o->n_ev++;
}

static void on_rms(void *user, uint64_t t_us, const float ma[DET_CH])
{
	struct host_out *o = user;

	(void)t_us;
	if (o->n_rms < o->max_rms) {
		memcpy(&o->rms[(size_t)o->n_rms++ * DET_CH], ma, DET_CH * sizeof(float));
	}
}

/* x: n_blk * n_block * DET_CH Rohwerte, gap[b] != 0 = Lücke vor Block b */
int host_run(uint32_t fdata_mhz, uint16_t n_half, uint16_t n_rms_1s, float lsb_ma, uint32_t raw_max,
	     const int32_t *x, const uint8_t *bad, const uint8_t *gap, uint32_t n_blk,
	     struct host_out *o, uint32_t stats[6])
{
	static struct det_core d;
	const struct det_raster r = { fdata_mhz, n_half, n_rms_1s, 0 };
	const struct det_ops ops = { on_event, on_rms, o };
	double blk_us = 2.0 * n_half * 1e9 / fdata_mhz;
	uint32_t nb = 2u * n_half;
	struct det_params p;

	det_params_default(&p, lsb_ma);
	p.raw_max_per_hour = (uint16_t)raw_max;
	if (!det_params_ok(&p)) {
		return -1;
	}
	det_core_init(&d, &r, &p, &ops);
	for (uint32_t b = 0; b < n_blk; b++) {
		if (gap[b]) {
			det_core_gap(&d);
		}
		det_core_block(&d, &x[(size_t)b * nb * DET_CH], &bad[(size_t)b * nb],
			       1000000u + (uint64_t)(b * blk_us), 1000000u + (uint64_t)((b + 1) * blk_us));
	}
	memcpy(stats, &d.stats, sizeof(d.stats));
	return 0;
}

uint32_t host_core_size(void)
{
	return sizeof(struct det_core);
}
