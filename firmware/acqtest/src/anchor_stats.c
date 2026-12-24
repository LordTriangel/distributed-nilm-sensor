/*
 * Ankerauswertung, Beschreibung in anchor_stats.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "anchor_stats.h"

void as_hist_init(struct as_hist *h)
{
	memset(h, 0, sizeof(*h));
	h->min = INT32_MAX;
	h->max = INT32_MIN;
}

void as_hist_add(struct as_hist *h, int32_t dev)
{
	if (dev < -AS_HIST_HALF) {
		h->under++;
	} else if (dev > AS_HIST_HALF) {
		h->over++;
	} else {
		h->bin[dev + AS_HIST_HALF]++;
	}
	h->n++;
	h->sum += dev;
	h->sumsq += (uint64_t)((int64_t)dev * dev);
	if (dev < h->min) {
		h->min = dev;
	}
	if (dev > h->max) {
		h->max = dev;
	}
}

void as_hist_mean_std(const struct as_hist *h, double *mean, double *std)
{
	*mean = 0.0;
	*std = 0.0;
	if (h->n == 0u) {
		return;
	}
	*mean = (double)h->sum / (double)h->n;
	if (h->n < 2u) {
		return;
	}
	/* Verschiebungssatz; Rundung kann var knapp unter 0 drücken, deshalb die Abfrage unten */
	double var = ((double)h->sumsq - (double)h->n * *mean * *mean) / (double)(h->n - 1u);

	*std = var > 0.0 ? sqrt(var) : 0.0;
}

bool as_fit_at(const uint64_t *t, const uint8_t *valid, uint32_t j, uint32_t w, double *est_rel)
{
	uint32_t first = (j + 1u >= w) ? j + 1u - w : 0u;
	double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
	uint32_t n = 0u;

	/* x relativ zu j, y relativ zu t[j]: bleibt auch nach Stunden genau */
	for (uint32_t i = first; i <= j; i++) {
		if (valid != NULL && !valid[i]) {
			continue;
		}
		double x = (double)i - (double)j;
		double y = (double)(int64_t)(t[i] - t[j]);

		sx += x;
		sy += y;
		sxx += x * x;
		sxy += x * y;
		n++;
	}
	if (n < 3u) {
		return false;
	}
	double den = (double)n * sxx - sx * sx;

	if (den == 0.0) {
		return false;
	}
	double b = ((double)n * sxy - sx * sy) / den;
	double a = (sy - b * sx) / (double)n;

	*est_rel = a; /* Gerade an x = 0, also an der Stelle j */
	return true;
}
