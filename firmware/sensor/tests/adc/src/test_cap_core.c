/*
 * Mitschnitt: Ring, Grundlinie, Auslösung, Effektivwert (cap_core). Jeder
 * Rahmen trägt seine Nummer als Messwert, so zeigt der Ring, was wo liegt.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "cap_core.h"

#define GUARD 0xA5

static struct cap_job job;
static uint8_t ring[3 * 2 * 100 + 6]; /* 2 Kanäle, 100 Rahmen, dahinter Wächter */
static int32_t val[ADS_CHANNELS];     /* Werte des nächsten Rahmens */

/**
 * @brief Rahmen aus val bauen und an den Auftrag geben.
 *
 * @param[in] crc_ok false = Prüfsumme verfälschen
 * @return Rückgabe von cap_core_feed()
 */
static bool feed(bool crc_ok)
{
	uint8_t f[ADS_FRAME_BYTES] = { 0 };

	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		sys_put_be24((uint32_t)val[k] & 0xFFFFFFu, &f[3u * (1u + k)]);
	}
	sys_put_be16(ads_crc16(f, 27, 0xFFFF) ^ (crc_ok ? 0u : 1u), &f[27]);
	return cap_core_feed(&job, f);
}

/**
 * @brief Wert aus dem Ring lesen.
 *
 * @param[in] frame Ringplatz
 * @param[in] nch Kanäle je Rahmen
 * @param[in] i laufende Nummer des Kanals im Rahmen
 * @return Wert in LSB
 */
static int32_t at(uint32_t frame, uint32_t nch, uint32_t i)
{
	return sign_extend(sys_get_be24(&ring[3u * (frame * nch + i)]), 23);
}

/**
 * @brief Vor jedem Test: Ring mit Wächtermuster füllen, alle Kanäle 0.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	memset(ring, GUARD, sizeof(ring));
	memset(val, 0, sizeof(val));
}

/* Genau want Rahmen, nur die Kanäle der Maske, nichts dahinter */
ZTEST(cap_core, test_immediate_capture)
{
	uint32_t frames, start;
	int32_t trig;

	cap_core_run(&job, ring, BIT(1) | BIT(6), 100, 0, 0, 0);
	for (int32_t i = 0; i < 100; i++) {
		val[0] = 7777;
		val[1] = i;
		val[6] = -i;
		zassert_equal(feed(i != 50), i == 99, "Rahmen %d", i);
	}
	val[1] = 5555;
	zassert_true(feed(true), "fertig bleibt fertig");
	cap_core_span(&job, &frames, &start, &trig);
	zassert_equal(frames, 100);
	zassert_equal(start, 0);
	zassert_equal(trig, -1);
	zassert_equal(job.crc_err, 1);
	for (int32_t i = 0; i < 100; i++) {
		zassert_equal(at(i, 2, 0), i);
		zassert_equal(at(i, 2, 1), -i);
	}
	zassert_equal(ring[600], GUARD, "über das Ende des Rings geschrieben");
}

/* Grundlinie abgezogen, voller Vorlauf im Ring, Auslösung an der richtigen Stelle */
ZTEST(cap_core, test_trigger_with_baseline)
{
	uint32_t frames, start;
	int32_t trig;
	bool done = false;

	cap_core_run(&job, ring, BIT(3), 100, 500, 40, 10);
	val[3] = 2000;                /* Offset über der Schwelle: darf nicht auslösen */
	zassert_false(feed(false));   /* zählt nicht zur Grundlinie */
	for (int i = 0; i < 10; i++) {
		zassert_equal(job.phase, CAP_BASELINE);
		zassert_false(feed(true));
	}
	zassert_equal(job.phase, CAP_RUN);
	zassert_equal(job.base[3], 2000);
	for (int32_t i = 0; i < 333; i++) {
		val[3] = 2000 + i % 500;  /* höchstens 499 daneben */
		zassert_false(feed(true));
	}
	val[3] = 2501;
	zassert_false(feed(false), "falsches CRC löst nicht aus");
	val[3] = 1499;                /* Betrag zählt */
	for (int i = 0; i < 60; i++) {
		zassert_false(done);
		done = feed(true);
	}
	zassert_true(done, "noch want - pre Rahmen nach der Auslösung");
	cap_core_span(&job, &frames, &start, &trig);
	zassert_equal(frames, 100);
	zassert_equal(trig, 40);
	zassert_equal(at((start + 40) % 100, 1, 0), 1499);
	zassert_equal(at((start + 39) % 100, 1, 0), 2501);
	zassert_equal(at((start + 38) % 100, 1, 0), 2000 + 332);
	zassert_equal(at(start, 1, 0), 2000 + 294, "ältester Rahmen des Vorlaufs");
}

/* Schaltet die Last sofort ein, wartet die Auslösung, bis der Vorlauf voll ist */
ZTEST(cap_core, test_trigger_waits_for_pre)
{
	cap_core_run(&job, ring, BIT(0), 20, 100, 10, 1);
	zassert_false(feed(true));
	val[0] = -1000;
	for (int i = 0; i < 10; i++) {
		zassert_false(feed(true));
		zassert_equal(job.trig, -1);
	}
	zassert_false(feed(true));
	zassert_equal(job.trig, 10);
}

/* Effektivwert ohne Gleichanteil; auch bei Vollausschlag über 10 s kein Überlauf */
ZTEST(cap_core, test_rms)
{
	struct cap_rms r;

	cap_core_rms(&job, 40001);
	for (int i = 0; i < 40000; i++) {
		val[0] = (i & 1) ? 1100 : -900;
		val[7] = (i & 1) ? 8388607 : -8388608;
		zassert_false(feed(true));
	}
	val[0] = 123456;
	zassert_true(feed(false), "fehlerhafte Rahmen verlängern die Messung nicht");
	zassert_equal(job.rms_frames, 40000);
	zassert_equal(job.crc_err, 1);
	r = cap_core_rms_get(&job, 0);
	zassert_within(r.mean, 100.0, 1e-6);
	zassert_within(r.rms, 1000.0, 1e-6);
	zassert_within(r.peak, 1000.0, 1e-6);
	r = cap_core_rms_get(&job, 7);
	zassert_within(r.rms, 8388607.5, 0.1);
	r = cap_core_rms_get(&job, 2);
	zassert_equal(r.rms, 0.0);
}

ZTEST_SUITE(cap_core, NULL, NULL, before, NULL, NULL);
