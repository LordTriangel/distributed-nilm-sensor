/*
 * Sammler für 1-s-Werte (rms_pack): volle Reihe, Lücken, Mittelung.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "rms_pack.h"

static struct rms_pack p;
static uint16_t v[8] = { 10, 20, 30, 40, 50, 60, 70, 80 };

/**
 * @brief Vor jedem Test: leerer Sammler mit 1 s Intervall.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	rms_pack_init(&p, 1000);
}

/**
 * @brief Die Werte aus v als eine Sekunde aufnehmen.
 *
 * @param[in] t_s Ende der Sekunde in s
 * @param[in] mask Kanalmaske
 * @param[in] interval Mittelungsdauer in ms
 * @return wie rms_pack_add()
 */
static bool add(uint64_t t_s, uint8_t mask, uint16_t interval)
{
	return rms_pack_add(&p, t_s * 1000000u, v, mask, interval);
}

ZTEST(rms_pack, test_thirty_seconds_make_one_packet)
{
	for (int i = 1; i <= 29; i++) {
		zassert_false(add(i, 0xFF, 1000));
	}
	zassert_true(add(30, 0xFF, 1000));
	zassert_equal(p.out.n, 30);
	zassert_equal(p.out.t_last_us, 30000000);
	zassert_equal(p.out.values[0], 10);
	zassert_equal(p.out.values[239], 80);
	zassert_false(add(31, 0xFF, 1000));
}

ZTEST(rms_pack, test_gap_and_mask_change_end_the_packet)
{
	(void)add(1, 0xFF, 1000);
	(void)add(2, 0xFF, 1000);
	zassert_true(add(5, 0xFF, 1000), "Lücke");
	zassert_equal(p.out.n, 2);
	zassert_equal(p.out.t_last_us, 2000000);
	zassert_true(add(6, 0x05, 1000), "Kanäle geändert");
	zassert_equal(p.out.n, 1);
	zassert_true(rms_pack_flush(&p));
	zassert_equal(p.out.ch_mask, 0x05);
	zassert_equal(p.out.values[0], 10);
	zassert_equal(p.out.values[1], 30);
	zassert_false(rms_pack_flush(&p));
}

/* 0 und 100 mA: der Effektivwert ist 71, der einfache Mittelwert wäre 50 */
ZTEST(rms_pack, test_longer_interval_is_rms_of_seconds)
{
	v[0] = 0;
	(void)add(1, 0x01, 2000);
	v[0] = 100;
	(void)add(2, 0x01, 2000);
	zassert_true(rms_pack_flush(&p));
	zassert_equal(p.out.n, 1);
	zassert_equal(p.out.interval_ms, 2000);
	zassert_equal(p.out.values[0], 71);
	v[0] = 10;
}

ZTEST(rms_pack, test_no_channel_no_packet)
{
	for (int i = 1; i < 40; i++) {
		zassert_false(add(i, 0, 1000));
	}
}

ZTEST_SUITE(rms_pack, NULL, NULL, before, NULL, NULL);
