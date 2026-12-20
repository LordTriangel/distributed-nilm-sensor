/*
 * Reine Zeitstempel- und Anker-Helfer für acq (ohne Zephyr-Abhängigkeit).
 *
 * SPDX-License-Identifier: MIT
 */

#include "acq_time.h"

bool acq_anchor_delta_ok(uint64_t prev_anchor_us, uint64_t cur_anchor_us)
{
	if (cur_anchor_us <= prev_anchor_us) {
		return false;
	}
	uint64_t dt = cur_anchor_us - prev_anchor_us;
	uint64_t tol = ((uint64_t)ACQ_NOMINAL_BLOCK_US * ACQ_ANCHOR_TOL_PERMILLE) / 1000u;

	return (dt >= ACQ_NOMINAL_BLOCK_US - tol) &&
	       (dt <= ACQ_NOMINAL_BLOCK_US + tol);
}

uint64_t acq_sample_time_us(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			    uint32_t sample_idx, uint32_t filter_delay_us)
{
	if (cur_anchor_us < prev_anchor_us) {
		return 0u;
	}
	uint64_t dt = cur_anchor_us - prev_anchor_us;
	uint64_t num = (uint64_t)(sample_idx + 1u) * dt + (ACQ_BLOCK_FRAMES / 2u);
	uint64_t t_raw = prev_anchor_us + (num / ACQ_BLOCK_FRAMES);

	return (t_raw > filter_delay_us) ? (t_raw - filter_delay_us) : 0u;
}
