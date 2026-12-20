/*
 * Zeit der Abtastwerte aus den Blockankern, siehe acq_time.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include "acq_time.h"

bool acq_anchor_delta_ok(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			 uint32_t nominal_us, uint32_t tol_ppm)
{
	if (cur_anchor_us <= prev_anchor_us) {
		return false;
	}

	uint64_t dt = cur_anchor_us - prev_anchor_us;
	uint64_t tol = ((uint64_t)nominal_us * tol_ppm + 500000u) / 1000000u;

	return dt + tol >= nominal_us && dt <= nominal_us + tol;
}

uint64_t acq_sample_time_us(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			    uint32_t k, uint32_t n_block, uint32_t filter_delay_us)
{
	if (cur_anchor_us < prev_anchor_us || n_block == 0u || k >= n_block) {
		return 0u;
	}

	/* (k + 1) * dt passt für dt < 2^54 us (570 Jahre) in 64 bit */
	uint64_t dt = cur_anchor_us - prev_anchor_us;
	uint64_t t = prev_anchor_us + ((uint64_t)(k + 1u) * dt + n_block / 2u) / n_block;

	return t > filter_delay_us ? t - filter_delay_us : 0u;
}
