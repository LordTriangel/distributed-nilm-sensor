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

/* Histogramm von Abweichungen in us; n, sum, sumsq, min und max zählen auch die Ausreißer mit */
struct as_hist {
	uint32_t bin[AS_HIST_BINS]; /* bin[i]: Abweichung i - AS_HIST_HALF us */
	uint32_t under;             /* Abweichung < -AS_HIST_HALF */
	uint32_t over;              /* Abweichung > +AS_HIST_HALF */
	uint32_t n;                 /* alle Werte, auch under und over */
	int64_t sum;                /* us */
	uint64_t sumsq;             /* us^2 */
	int32_t min;                /* us; INT32_MAX, solange n = 0 */
	int32_t max;                /* us; INT32_MIN, solange n = 0 */
};

/**
 * @brief Histogramm leeren. Vor dem ersten as_hist_add() nötig.
 *
 * @param[out] h Histogramm
 */
void as_hist_init(struct as_hist *h);

/**
 * @brief Eine Abweichung vom Sollwert eintragen.
 *
 * Werte außerhalb von ±AS_HIST_HALF zählen in under bzw. over und gehen trotzdem in Mittelwert und
 * Streuung ein.
 *
 * @param[in,out] h Histogramm
 * @param[in] dev Abweichung in us
 */
void as_hist_add(struct as_hist *h, int32_t dev);

/**
 * @brief Mittelwert und Standardabweichung (Stichprobe, n - 1) ausrechnen.
 *
 * @param[in] h Histogramm
 * @param[out] mean Mittelwert in us; 0 bei n = 0
 * @param[out] std Standardabweichung in us; 0 bei n < 2
 */
void as_hist_mean_std(const struct as_hist *h, double *mean, double *std);

/**
 * @brief Ausgleichsgerade über die gültigen Punkte j-w+1 ... j legen und an der Stelle j auswerten.
 *
 * Bei j + 1 < w beginnt das Fenster bei 0. Der geglättete Zeitpunkt ist t[j] + *est_rel; *est_rel
 * ist also das negative Residuum des Punkts j.
 *
 * @param[in] t Zeitpunkte je Block in us
 * @param[in] valid 0 = Punkt auslassen; NULL = alle gültig
 * @param[in] j Block, an dem die Gerade ausgewertet wird
 * @param[in] w Fensterlänge in Blöcken
 * @param[out] est_rel Wert der Geraden an der Stelle j minus t[j] in us; nur bei true gesetzt
 * @return false, wenn weniger als 3 gültige Punkte im Fenster liegen
 */
bool as_fit_at(const uint64_t *t, const uint8_t *valid, uint32_t j, uint32_t w, double *est_rel);

#endif /* ACQTEST_ANCHOR_STATS_H */
