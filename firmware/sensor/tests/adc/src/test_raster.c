/*
 * Raster aus adc_raster.h für beide Testszenarien (testcase.yaml):
 * 8,192 MHz/HR/OSR 1024 und 2,000 MHz/VLP/OSR 256.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "adc_raster.h"

ZTEST_SUITE(adc_raster, NULL, NULL, NULL, NULL, NULL);

ZTEST(adc_raster, test_consistency)
{
	/* Halbschritt, Block und Periode hängen zusammen, unabhängig vom Takt */
	zassert_equal(ADC_N_HALF * 2u, ADC_N_BLOCK);
	zassert_equal(ADC_N_PERIOD, ADC_N_BLOCK, "Block = eine Netzperiode (20 ms)");
	zassert_within(ADC_N_RING, 10u * ADC_N_BLOCK, 5u);
	zassert_within(ADC_N_RMS_1S, 50u * ADC_N_BLOCK, 25u);
	zassert_equal(ADC_DRDY_TIMEOUT_US, 3u * ADC_BLOCK_US);
	zassert_true(ADC_RESET_LOW_US * (uint64_t)ADC_CLKIN_HZ > 2048ull * 1000000u);
}

#if CONFIG_NILM_ADC_CLK_HZ == 8192000
ZTEST(adc_raster, test_hr_8192k)
{
	zassert_true(IS_ENABLED(CONFIG_NILM_ADC_PWR_HR));
	zassert_equal(ADC_OSR, 1024);
	zassert_equal(ADC_F_DATA_MHZ, 4000000);
	zassert_equal(ADC_DRDY_PERIOD_NS, 250000);
	zassert_equal(ADC_N_BLOCK, 80);
	zassert_equal(ADC_N_HALF, 40);
	zassert_equal(ADC_N_PERIOD, 80);
	zassert_equal(ADC_N_RMS_1S, 4000);
	zassert_equal(ADC_N_RING, 800);
	zassert_equal(ADC_SINC3_DELAY_NS, 375000);
	zassert_equal(ADC_BLOCK_US, 20000);
	zassert_equal(ADC_DRDY_TIMEOUT_US, 60000);
	zassert_equal(ADC_RESET_LOW_US, 2000);
}
#elif CONFIG_NILM_ADC_CLK_HZ == 2000000
ZTEST(adc_raster, test_vlp_2000k)
{
	zassert_true(IS_ENABLED(CONFIG_NILM_ADC_PWR_VLP));
	zassert_equal(ADC_OSR, 256);
	zassert_equal(ADC_F_DATA_MHZ, 3906250);
	zassert_equal(ADC_DRDY_PERIOD_NS, 256000);
	zassert_equal(ADC_N_BLOCK, 78);
	zassert_equal(ADC_N_HALF, 39);
	zassert_equal(ADC_N_PERIOD, 78);
	zassert_equal(ADC_N_RMS_1S, 3906);
	zassert_equal(ADC_N_RING, 781);
	zassert_equal(ADC_SINC3_DELAY_NS, 384000);
	zassert_equal(ADC_BLOCK_US, 19968);
	zassert_equal(ADC_RESET_LOW_US, 2048);
}
#endif
