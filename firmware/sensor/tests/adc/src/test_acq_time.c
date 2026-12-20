/*
 * Zeit der Abtastwerte aus den Blockankern (acq_time, Plan 4.4) für den
 * Takt des Builds (ADC_N_BLOCK, ADC_BLOCK_US aus adc_raster.h), dazu die
 * Hüllen acq_block_delta_ok() und acq_frame_time_us() aus acq.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "acq.h"
#include "acq_time.h"
#include "adc_raster.h"

#define FD (ACQ_T_PROC_US + ACQ_T_RC_US + ADC_DIV_ROUND(ADC_SINC3_DELAY_NS, 1000u))

ZTEST_SUITE(acq_time, NULL, NULL, NULL, NULL, NULL);

ZTEST(acq_time, test_filter_delay_4ksps)
{
	if (ADC_F_DATA_MHZ == 4000000u) {
		/* 375 + 11 + 27 us (Plan 4.4: ≈ 0,41 ms) */
		zassert_equal(FD, 413u);
	} else {
		ztest_test_skip();
	}
}

ZTEST(acq_time, test_last_frame_on_anchor)
{
	uint64_t a0 = 1000000u;
	uint64_t a1 = a0 + ADC_BLOCK_US;

	zassert_equal(acq_sample_time_us(a0, a1, ADC_N_BLOCK - 1u, ADC_N_BLOCK, 0u), a1);
	zassert_equal(acq_sample_time_us(a0, a1, ADC_N_BLOCK - 1u, ADC_N_BLOCK, FD), a1 - FD);
}

ZTEST(acq_time, test_first_frame_one_period_after_prev)
{
	uint64_t a0 = 5000000u;
	uint64_t a1 = a0 + ADC_BLOCK_US;
	uint64_t per_ns = ADC_DRDY_PERIOD_NS;

	/* k = 0 liegt eine Datenperiode nach A_(j-1), auf 1 us gerundet */
	zassert_equal(acq_sample_time_us(a0, a1, 0u, ADC_N_BLOCK, 0u),
		      a0 + ADC_DIV_ROUND(per_ns, 1000u));
}

ZTEST(acq_time, test_monotonic_and_evenly_spaced)
{
	uint64_t a0 = 123456789u;
	uint64_t a1 = a0 + ADC_BLOCK_US + 37u; /* leichte Drift */
	uint64_t prev = a0;
	uint32_t per_us = ADC_DIV_ROUND(ADC_DRDY_PERIOD_NS, 1000u);

	for (uint32_t k = 0; k < ADC_N_BLOCK; k++) {
		uint64_t t = acq_sample_time_us(a0, a1, k, ADC_N_BLOCK, 0u);

		zassert_true(t > prev, "k=%u", k);
		/* Schritt höchstens 1 us neben der Datenperiode (Rundung + Drift) */
		zassert_true(t - prev + 1u >= per_us && t - prev <= per_us + 1u, "k=%u", k);
		prev = t;
	}
}

ZTEST(acq_time, test_invalid_inputs)
{
	zassert_equal(acq_sample_time_us(2000u, 1000u, 0u, ADC_N_BLOCK, 0u), 0u);
	zassert_equal(acq_sample_time_us(0u, 1000u, ADC_N_BLOCK, ADC_N_BLOCK, 0u), 0u);
	zassert_equal(acq_sample_time_us(0u, 1000u, 0u, 0u, 0u), 0u);
	/* Unterlauf kurz nach Start klemmt auf 0 */
	zassert_equal(acq_sample_time_us(0u, ADC_BLOCK_US, 0u, ADC_N_BLOCK, 100000u), 0u);
}

ZTEST(acq_time, test_anchor_delta_window)
{
	uint64_t a0 = 10000000u;
	uint32_t tol = (uint32_t)(((uint64_t)ADC_BLOCK_US * ACQ_ANCHOR_TOL_PPM + 500000u) / 1000000u);

	zassert_true(acq_anchor_delta_ok(a0, a0 + ADC_BLOCK_US, ADC_BLOCK_US, ACQ_ANCHOR_TOL_PPM));
	zassert_true(acq_anchor_delta_ok(a0, a0 + ADC_BLOCK_US - tol, ADC_BLOCK_US,
					 ACQ_ANCHOR_TOL_PPM));
	zassert_true(acq_anchor_delta_ok(a0, a0 + ADC_BLOCK_US + tol, ADC_BLOCK_US,
					 ACQ_ANCHOR_TOL_PPM));
	zassert_false(acq_anchor_delta_ok(a0, a0 + ADC_BLOCK_US - tol - 1u, ADC_BLOCK_US,
					  ACQ_ANCHOR_TOL_PPM));
	zassert_false(acq_anchor_delta_ok(a0, a0 + ADC_BLOCK_US + tol + 1u, ADC_BLOCK_US,
					  ACQ_ANCHOR_TOL_PPM));
	/* fehlender Block: doppelter Abstand ist eine Lücke */
	zassert_false(acq_anchor_delta_ok(a0, a0 + 2u * ADC_BLOCK_US, ADC_BLOCK_US,
					  ACQ_ANCHOR_TOL_PPM));
	zassert_false(acq_anchor_delta_ok(a0, a0, ADC_BLOCK_US, ACQ_ANCHOR_TOL_PPM));
	zassert_false(acq_anchor_delta_ok(a0, a0 - 1u, ADC_BLOCK_US, ACQ_ANCHOR_TOL_PPM));
}

ZTEST(acq_time, test_acq_h_wrappers)
{
	uint64_t a0 = 7000000u;
	struct acq_block blk = { .anchor_us = a0 + ADC_BLOCK_US, .anchor_ok = true };

	zassert_equal(ACQ_FILTER_DELAY_US, FD);
	zassert_true(acq_block_delta_ok(a0, &blk));
	zassert_equal(acq_frame_time_us(a0, &blk, ADC_N_BLOCK - 1u), blk.anchor_us - FD);
	blk.anchor_ok = false;
	zassert_false(acq_block_delta_ok(a0, &blk));
}
