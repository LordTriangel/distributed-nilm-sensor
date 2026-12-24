/*
 * Ankerauswertung von T-ACQ-0 (firmware/acqtest/src/anchor_stats.c):
 * Histogramm mit Unter-/Überlauf und Streuung, Ausgleichsgerade für A2.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "anchor_stats.h"

ZTEST_SUITE(anchor_stats, NULL, NULL, NULL, NULL, NULL);

/* Randklassen gehören noch ins Histogramm; Ausreißer zählen in under/over und im Mittelwert */
ZTEST(anchor_stats, test_hist_bins_and_overflow)
{
	struct as_hist h;
	double mean, std;

	as_hist_init(&h);
	as_hist_add(&h, 0);
	as_hist_add(&h, -1);
	as_hist_add(&h, -1);
	as_hist_add(&h, AS_HIST_HALF);
	as_hist_add(&h, AS_HIST_HALF + 1);
	as_hist_add(&h, -AS_HIST_HALF - 5);
	zassert_equal(h.n, 6);
	zassert_equal(h.bin[AS_HIST_HALF], 1);
	zassert_equal(h.bin[AS_HIST_HALF - 1], 2);
	zassert_equal(h.bin[AS_HIST_BINS - 1], 1);
	zassert_equal(h.over, 1);
	zassert_equal(h.under, 1);
	zassert_equal(h.min, -AS_HIST_HALF - 5);
	zassert_equal(h.max, AS_HIST_HALF + 1);
	as_hist_mean_std(&h, &mean, &std);
	zassert_within(mean, (0.0 - 2.0 + 64.0 + 65.0 - 69.0) / 6.0, 1e-9);
	zassert_true(std > 0.0);
}

ZTEST(anchor_stats, test_hist_std_known)
{
	struct as_hist h;
	double mean, std;

	/* -1, 0, +1 je 100-mal: Mittel 0, Stichproben-Streuung sqrt(200/299) */
	as_hist_init(&h);
	for (int i = 0; i < 100; i++) {
		as_hist_add(&h, -1);
		as_hist_add(&h, 0);
		as_hist_add(&h, 1);
	}
	as_hist_mean_std(&h, &mean, &std);
	zassert_within(mean, 0.0, 1e-12);
	zassert_within(std, 0.8178608, 1e-6);
}

/* Ohne Werte: 0 statt Division durch 0 */
ZTEST(anchor_stats, test_hist_empty)
{
	struct as_hist h;
	double mean = 1.0, std = 1.0;

	as_hist_init(&h);
	as_hist_mean_std(&h, &mean, &std);
	zassert_equal(mean, 0.0);
	zassert_equal(std, 0.0);
}

/* Große Absolutzeiten dürfen die Rechnung nicht ungenau machen */
ZTEST(anchor_stats, test_fit_on_exact_line)
{
	/* Block 20 ms, Start nach 1 h Laufzeit: Gerade trifft exakt */
	static uint64_t t[100];
	double est;

	for (uint32_t i = 0; i < 100; i++) {
		t[i] = 3600000000ull + 20000ull * i;
	}
	zassert_true(as_fit_at(t, NULL, 99, 50, &est));
	zassert_within(est, 0.0, 1e-6);
}

ZTEST(anchor_stats, test_fit_removes_late_isr)
{
	/*
	 * A2 = wahre Zeit + Latenz 10 us + gelegentlich 100 us mehr (Funk).
	 * Die Gerade liegt nahe an wahrer Zeit + mittlerer Latenz; ein später
	 * Ausreißer am Ende wird zum großen Teil herausgerechnet.
	 */
	static uint64_t t[50];
	double est;

	for (uint32_t i = 0; i < 50; i++) {
		t[i] = 1000000ull + 20000ull * i + 10u + ((i % 10u) == 3u ? 100u : 0u);
	}
	t[49] += 100u;
	zassert_true(as_fit_at(t, NULL, 49, 50, &est));
	/* Geradenwert an j = 49 relativ zu t[49]: etwa -100 us (Ausreißer) + Mittel der Zusatzlatenz */
	zassert_within(t[49] + est, 1000000.0 + 20000.0 * 49 + 10.0 + 22.0, 15.0);
}

ZTEST(anchor_stats, test_fit_skips_invalid_and_needs_three)
{
	static uint64_t t[10];
	static uint8_t ok[10];
	double est = 0.0;

	for (uint32_t i = 0; i < 10; i++) {
		t[i] = 20000ull * i;
		ok[i] = 0;
	}
	ok[9] = 1;
	ok[8] = 1;
	zassert_false(as_fit_at(t, ok, 9, 10, &est), "nur zwei gültige Punkte");
	ok[2] = 1;
	t[5] += 5000u; /* ungültiger Punkt darf nicht eingehen */
	zassert_true(as_fit_at(t, ok, 9, 10, &est));
	zassert_within(est, 0.0, 1e-6);
}

ZTEST(anchor_stats, test_fit_window_start)
{
	static uint64_t t[3] = { 0, 20000, 40000 };
	double est;

	/* j < w: Fenster beginnt bei 0 */
	zassert_true(as_fit_at(t, NULL, 2, 50, &est));
	zassert_within(est, 0.0, 1e-9);
}
