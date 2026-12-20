/*
 * Auswertung der Blockanker für T-ACQ-0 (Softwareplan 4.4/4.5), ohne
 * Zephyr-Abhängigkeit, damit sie auf native_sim getestet werden kann.
 *
 *   - Histogramm in 1-us-Klassen um einen Sollwert (z. B. A_j - A_(j-1)
 *     gegen ADC_BLOCK_US), mit Unter-/Überlauf, Mittelwert, Streuung.
 *   - Gleitende Ausgleichsgerade t = a + b * j über die letzten w Blöcke
 *     (Anker A2: ISR-Zeitstempel geglättet).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ACQTEST_ANCHOR_STATS_H
#define ACQTEST_ANCHOR_STATS_H

#include <stdbool.h>
#include <stdint.h>

#define AS_HIST_HALF 64 /* Klassen -64 ... +64 us */
#define AS_HIST_BINS (2 * AS_HIST_HALF + 1)

struct as_hist {
	uint32_t bin[AS_HIST_BINS];
	uint32_t under;  /* Abweichung < -AS_HIST_HALF */
	uint32_t over;   /* Abweichung > +AS_HIST_HALF */
	uint32_t n;
	int64_t sum;
	uint64_t sumsq;
	int32_t min;
	int32_t max;
};

void as_hist_init(struct as_hist *h);

/* Eine Abweichung vom Sollwert in us eintragen */
void as_hist_add(struct as_hist *h, int32_t dev);

/* Mittelwert und Standardabweichung (Stichprobe) in us; 0 bei n < 2 */
void as_hist_mean_std(const struct as_hist *h, double *mean, double *std);

/*
 * Ausgleichsgerade über die gültigen Punkte j-w+1 ... j von t[] (us), Schätzwert
 * der Geraden an der Stelle j in *est (us, relativ zu t[j], also est = t[j] + r
 * mit dem Residuum -r). Liefert false, wenn weniger als 3 gültige Punkte
 * im Fenster liegen. valid darf NULL sein (alle gültig).
 */
bool as_fit_at(const uint64_t *t, const uint8_t *valid, uint32_t j, uint32_t w, double *est_rel);

#endif /* ACQTEST_ANCHOR_STATS_H */
