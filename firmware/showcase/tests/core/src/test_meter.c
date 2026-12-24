/*
 * Rechenkern: Effektivwert, Netzfrequenz, Ereignisse, Fingerabdruck.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>
#include <zephyr/ztest.h>

#include "demo.h"
#include "meter.h"

#define LSB_MA 0.00894f

static struct meter m;
static struct demo d;
static uint64_t us;
static uint32_t n_block;

/**
 * @brief Rechenkern und Nachbildung für eine Datenrate anlegen.
 *
 * @param[in] fdata_mhz Datenrate in mHz
 * @param[in] n Abtastwerte je Block
 */
static void setup(uint32_t fdata_mhz, uint16_t n)
{
	const struct meter_cfg cfg = { .fdata_mhz = fdata_mhz, .n_block = n,
				       .filter_delay_us = 413, .lsb_ma = LSB_MA, .mains_v = 230.0f };

	meter_init(&m, &cfg, 0);
	demo_init(&d, (float)fdata_mhz / 1000.0f, n, LSB_MA, 0, false);
	us = 0;
	n_block = n;
}

/**
 * @brief Vor jedem Test: 4 kSPS, keine Last.
 *
 * @param[in] x unbenutzt
 */
static void before(void *x)
{
	ARG_UNUSED(x);
	setup(4000000, 80);
}

/**
 * @brief Blöcke rechnen.
 *
 * @param[in] s Dauer in s, zu 50 Blöcken
 */
static void run(float s)
{
	static int32_t x[MET_N_MAX * MET_CH];

	for (int i = 0; i < (int)(s * 50.0f); i++) {
		uint64_t len = (uint64_t)n_block * 1000000000ull / m.cfg.fdata_mhz;

		demo_block(&d, x);
		us += len;
		m.up_s = (uint32_t)(us / 1000000u);
		meter_block(&m, x, NULL, us - len, us);
	}
}

/**
 * @brief Verbraucher schalten und 3 s warten.
 *
 * @param[in] l Verbraucher
 * @param[in] on einschalten
 * @return letztes Ereignis
 */
static const struct meter_ev *sw(enum demo_load l, bool on)
{
	uint32_t n = m.ev_n;

	demo_switch(&d, l, on);
	run(3.0f);
	zassert_equal(m.ev_n, n + 1u, "%s: %u Ereignisse", demo_name(l), m.ev_n - n);
	return meter_ev_get(&m, 0);
}

ZTEST(meter, test_rms_crest_thd)
{
	run(1.0f);
	zassert_true(m.live.rms_ma < 2.0f && m.live.rms_ma > 0.5f, "Leerlauf %d uA",
		     (int)(m.live.rms_ma * 1000.0f));
	demo_switch(&d, DEMO_KETTLE, true);
	run(3.0f);
	zassert_within(m.live.rms_ma, 8380.0f, 40.0f);
	zassert_within(m.live.cf, 1.355f, 0.02f);
	zassert_within(m.live.thd, 0.032f, 0.005f);
	zassert_within(m.live.scope[0], 0.0f, 600.0f, "Ausloesung nicht im Nulldurchgang");
	zassert_true(m.live.scope[16] > 9000.0f, "erste Halbwelle muss positiv sein");
}

/* Der Wert aus einem Sinus bekannter Größe hängt nicht von der Nachbildung ab */
ZTEST(meter, test_rms_exact)
{
	static int32_t x[80 * MET_CH];

	for (int b = 0; b < 100; b++) {
		for (int i = 0; i < 80; i++) {
			for (int c = 0; c < 8; c++) {
				x[i * 8 + c] = 5000 + (int32_t)lrintf(
					100000.0f * (float)(c + 1) *
					sinf(6.2831853f * (float)i / 80.0f));
			}
		}
		meter_block(&m, x, NULL, (uint64_t)b * 20000u, (uint64_t)(b + 1) * 20000u);
	}
	for (int c = 0; c < 8; c++) {
		float want = 100000.0f * (float)(c + 1) / sqrtf(2.0f) * LSB_MA;

		zassert_within(m.live.ch_ma[c], want, want * 1e-3f, "Kanal %d", c);
	}
	zassert_within(m.live.h_ma[0], m.live.ch_ma[0], 1.0f);
	zassert_within(m.freq_hz, 50.0f, 1e-3f);
}

ZTEST(meter, test_frequency)
{
	static const float df[] = { -0.15f, 0.02f, 0.18f };

	for (size_t i = 0; i < ARRAY_SIZE(df); i++) {
		for (int alt = 0; alt < 2; alt++) {
			if (alt) {
				setup(3906250, 78); /* 2,000 MHz: Block ist keine volle Netzperiode */
			} else {
				setup(4000000, 80);
			}
			demo_switch(&d, DEMO_KETTLE, true);
			run(2.0f);
			for (int k = 0; k < 20; k++) {
				d.df = df[i];
				run(0.5f);
			}
			zassert_true(m.freq_ok);
			zassert_within(m.freq_hz, 50.0f + d.df, 0.004f, "%d mHz",
				       (int)(m.freq_hz * 1000.0f));
		}
	}
	demo_switch(&d, DEMO_KETTLE, false);
	run(10.0f);
	zassert_false(m.freq_ok, "ohne Strom gibt es keine Frequenz");
}

ZTEST(meter, test_events)
{
	const struct meter_ev *e;

	run(1.0f);
	e = sw(DEMO_KETTLE, true);
	zassert_true(e->rising);
	zassert_within(e->post_ma - e->pre_ma, 8390.0f, 60.0f);
	zassert_true(e->has_thumb && e->sig.valid);
	zassert_within(e->mark, 21, 3, "Schaltzeitpunkt bei 40 von 240 ms");
	zassert_equal(sig_classify(&e->sig), SIG_HEATER);
	e = sw(DEMO_KETTLE, false);
	zassert_false(e->rising);
	zassert_within(e->pre_ma - e->post_ma, 8370.0f, 60.0f);
	zassert_equal(sig_classify(&sw(DEMO_LAPTOP, true)->sig), SIG_SMPS);
	zassert_equal(sig_classify(&sw(DEMO_VACUUM, true)->sig), SIG_MOTOR);
}

/* Kern der Vorführung: gelerntes Gerät erkennen, auch wenn andere schon laufen */
ZTEST(meter, test_learn_and_match)
{
	static const uint8_t loads[] = { DEMO_KETTLE, DEMO_LAPTOP, DEMO_VACUUM, DEMO_FRIDGE,
					 DEMO_LED, DEMO_BULB };
	const struct meter_ev *e;

	run(1.0f);
	for (uint8_t i = 0; i < ARRAY_SIZE(loads); i++) {
		e = sw(loads[i], true);
		zassert_equal(meter_learn(&m, e->seq, i), i);
		zassert_true(m.dev[i].on);
		(void)sw(loads[i], false);
		zassert_false(m.dev[i].on, "%s sollte aus sein", demo_name(loads[i]));
	}
	/* jetzt überlagert: der Laptop läuft durch */
	(void)sw(DEMO_LAPTOP, true);
	for (uint8_t i = 0; i < ARRAY_SIZE(loads); i++) {
		if (loads[i] == DEMO_LAPTOP) {
			continue;
		}
		e = sw(loads[i], true);
		zassert_equal(e->dev, i, "%s erkannt als %d", demo_name(loads[i]), e->dev);
		e = sw(loads[i], false);
		zassert_equal(e->dev, i, "%s aus erkannt als %d", demo_name(loads[i]), e->dev);
	}
	zassert_true(m.dev[DEMO_LAPTOP].on);
	meter_forget(&m, 0);
	zassert_false(m.dev[0].used);
	zassert_equal(sw(DEMO_KETTLE, true)->dev, -1);
}

ZTEST(meter, test_null_and_channel)
{
	run(1.0f);
	zassert_equal(meter_null_toggle(&m), 1);
	run(1.0f);
	zassert_true(m.live.rms_ma < 0.7f);
	zassert_equal(meter_null_toggle(&m), 0);
	demo_switch(&d, DEMO_KETTLE, true);
	run(1.0f);
	zassert_equal(meter_null_toggle(&m), -1, "8 A sind kein Nullpunkt");
	zassert_equal(meter_ch_strongest(&m), 0);
	meter_ch_set(&m, 3);
	run(3.0f);
	zassert_equal(m.ev_n, 1, "ein Kanalwechsel ist kein Schaltvorgang");
	zassert_true(m.live.rms_ma < 2.0f);
	meter_ch_set(&m, 0);
	run(3.0f);
	zassert_equal(m.ev_n, 1);
	zassert_true(m.live.rms_ma > 8000.0f);
}

ZTEST(meter, test_gap_and_energy)
{
	run(1.0f); /* ein Einschalten zählt nur mit ruhigem Pegel davor */
	demo_switch(&d, DEMO_KETTLE, true);
	run(2.0f);
	meter_energy_reset(&m);
	run(60.0f);
	/* 8,35 A * 230 V * 60 s */
	zassert_within((float)m.vah, 32.0f, 0.4f);
	meter_gap(&m);
	run(2.0f);
	zassert_equal(m.ev_n, 1, "nach einer Lücke mit gleichem Strom kein Ereignis");
	zassert_true(m.freq_ok);
}

ZTEST_SUITE(meter, NULL, NULL, before, NULL, NULL);
