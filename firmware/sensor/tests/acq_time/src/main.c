/*
 * Unit-Tests für acq_time (Zeitinterpolation und Ankerprüfung, Plan 4.4).
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "acq_time.h"

ZTEST_SUITE(sensor_acq_time, NULL, NULL, NULL, NULL, NULL);

ZTEST(sensor_acq_time, test_anchor_delta_bounds)
{
	zassert_true(acq_anchor_delta_ok(100000u, 120000u));
	zassert_true(acq_anchor_delta_ok(100000u, 119900u)); /* -0,5 % */
	zassert_true(acq_anchor_delta_ok(100000u, 120100u)); /* +0,5 % */
	zassert_false(acq_anchor_delta_ok(100000u, 119899u));
	zassert_false(acq_anchor_delta_ok(100000u, 120101u));
	zassert_false(acq_anchor_delta_ok(120000u, 120000u));
	zassert_false(acq_anchor_delta_ok(120000u, 100000u));
}

ZTEST(sensor_acq_time, test_sample_time_nominal_and_drift)
{
	/* Nominalblock: [100000, 120000] us, 0 us Filterlaufzeit */
	zassert_equal(acq_sample_time_us(100000u, 120000u, 0u, 0u), 100250u);
	zassert_equal(acq_sample_time_us(100000u, 120000u, 39u, 0u), 110000u);
	zassert_equal(acq_sample_time_us(100000u, 120000u, 79u, 0u), 120000u);

	/* Mit Filterlaufzeit 413 us (Plan 4.4) */
	zassert_equal(acq_sample_time_us(100000u, 120000u, 79u, 413u), 119587u);

	/* Gedrifteter Block: 20080 us (+251 us/Sample) */
	zassert_equal(acq_sample_time_us(100000u, 120080u, 0u, 0u), 100251u);
	zassert_equal(acq_sample_time_us(100000u, 120080u, 79u, 0u), 120080u);

	/* Unterlauf wird auf 0 geklemmt */
	zassert_equal(acq_sample_time_us(0u, 20000u, 0u, 413u), 0u);
	zassert_equal(acq_sample_time_us(50000u, 40000u, 0u, 0u), 0u);
}
