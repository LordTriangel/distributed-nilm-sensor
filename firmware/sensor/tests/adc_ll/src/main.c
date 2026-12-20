/*
 * Unit-Tests für firmware/sensor/src/adc/ads131m08_ll (ohne Zephyr-Hardware).
 * Ausführen:
 *   west twister -T distributed-nilm-sensor/firmware/sensor/tests -p native_sim
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/ztest.h>

#include "ads131m08_ll.h"

ZTEST_SUITE(sensor_adc_ll, NULL, NULL, NULL, NULL, NULL);

/* Prüfwert CRC-16/CCITT-FALSE (Poly 0x1021, Start 0xFFFF) für "123456789" = 0x29B1 */
ZTEST(sensor_adc_ll, test_crc_check_value)
{
	const uint8_t s[] = "123456789";

	zassert_equal(ads_crc16(s, 9, 0xFFFFu), 0x29B1u);
}

ZTEST(sensor_adc_ll, test_cmd_encoding)
{
	zassert_equal(ads_cmd_rreg(ADS_REG_ID, 1u), 0xA000u);
	zassert_equal(ads_cmd_rreg(ADS_REG_MODE, 1u), 0xA100u);
	zassert_equal(ads_cmd_rreg(ADS_REG_CLOCK, 1u), 0xA180u);
	zassert_equal(ads_cmd_wreg(ADS_REG_GAIN1, 1u), 0x6200u);
	zassert_equal(ads_ack_wreg(ADS_REG_GAIN1, 1u), 0x4200u);
	zassert_equal(ads_cmd_rreg(ADS_REG_REGMAP_CRC, 1u), 0xBF00u);
	zassert_equal(ADS_REG_CH_CFG(0u), 0x09u);
	zassert_equal(ADS_REG_CH_OCAL_MSB(1u), 0x0Fu);
	zassert_equal(ADS_REG_CH_GCAL_LSB(7u), 0x30u);
}

ZTEST(sensor_adc_ll, test_register_and_clock_helpers)
{
	uint16_t clk = 0u;
	uint32_t osr = 0u;

	zassert_equal(ADS_MODE_DEFAULT, 0x0110u);
	zassert_equal(ADS_CLOCK_HR_8M192, 0xFF8Eu);
	zassert_equal(ADS_CFG_GLOBAL_CHOP, 0x0700u);
	zassert_equal(ads_mode_build(false, false), 0x0110u);
	zassert_equal(ads_mode_build(true, true), 0x3110u);
	zassert_equal(ads_cfg_build(false), 0x0600u);
	zassert_equal(ads_cfg_build(true), 0x0700u);
	zassert_true(ads_id_is_m08(0x2801u));
	zassert_false(ads_id_is_m08(0x2401u));

	/* 8,192 MHz -> HR / OSR 1024 / XTAL_DIS = 0xFF8E */
	zassert_true(ads_clock_for_hz(8192000u, 0xFFu, false, &clk, &osr));
	zassert_equal(clk, 0xFF8Eu);
	zassert_equal(osr, 1024u);
	zassert_equal(ads_expected_period_ns(8192000u, osr), 250000u);

	/* 4,096 MHz -> LP / OSR 512 / XTAL_DIS */
	zassert_true(ads_clock_for_hz(4096000u, 0xFFu, false, &clk, &osr));
	zassert_equal(clk, (uint16_t)(0xFF00u | ADS_CLOCK_XTAL_DIS |
				      ADS_CLOCK_OSR_512 | ADS_CLOCK_PWR_LP));
	zassert_equal(osr, 512u);
	zassert_equal(ads_expected_period_ns(4096000u, osr), 250000u);

	/* 2,048 MHz -> VLP / OSR 256 / XTAL_DIS + EXTREF */
	zassert_true(ads_clock_for_hz(2048000u, 0x0Fu, true, &clk, &osr));
	zassert_equal(clk, (uint16_t)(0x0F00u | ADS_CLOCK_XTAL_DIS |
				      ADS_CLOCK_EXTREF_EN | ADS_CLOCK_OSR_256 |
				      ADS_CLOCK_PWR_VLP));
	zassert_equal(osr, 256u);
	zassert_equal(ads_expected_period_ns(2048000u, osr), 250000u);

	/* Unbekannter Takt wird abgewiesen */
	zassert_false(ads_clock_for_hz(4000000u, 0xFFu, false, &clk, &osr));
}

ZTEST(sensor_adc_ll, test_drdy_period_check)
{
	/* Messwert Einheit 01: 249 989 ns (-44 ppm rel. zur XIAO-GRTC) */
	zassert_true(ads_drdy_period_ok(249989u, 250000u, 10u));
	zassert_true(ads_drdy_period_ok(247500u, 250000u, 10u));
	zassert_true(ads_drdy_period_ok(252500u, 250000u, 10u));
	zassert_false(ads_drdy_period_ok(247499u, 250000u, 10u));
	zassert_false(ads_drdy_period_ok(252501u, 250000u, 10u));
	zassert_false(ads_drdy_period_ok(0u, 250000u, 10u));
}

ZTEST(sensor_adc_ll, test_gain_and_cal_helpers)
{
	uint8_t code = 0u;
	uint16_t g1 = 0u, g2 = 0u, msb = 0u, lsb = 0u;
	uint32_t gcal = 0u;
	const uint8_t gains[ADS_CHANNELS] = { 1, 2, 4, 8, 16, 32, 64, 128 };
	uint8_t bad_gains[ADS_CHANNELS] = { 1, 3, 1, 1, 1, 1, 1, 1 };

	zassert_true(ads_gain_to_code(1u, &code) && code == 0u);
	zassert_true(ads_gain_to_code(128u, &code) && code == 7u);
	zassert_false(ads_gain_to_code(3u, &code));

	zassert_true(ads_gain_regs_build(gains, &g1, &g2));
	zassert_equal(g1, 0x3210u);
	zassert_equal(g2, 0x7654u);
	zassert_false(ads_gain_regs_build(bad_gains, &g1, &g2));

	ads_cal_pack_u24(0x123456u, &msb, &lsb);
	zassert_equal(msb, 0x1234u);
	zassert_equal(lsb, 0x5600u);

	zassert_true(ads_cal_gcal_from_float(1.0, &gcal));
	zassert_equal(gcal, 0x800000u);
	zassert_false(ads_cal_gcal_from_float(-0.1, &gcal));
	zassert_false(ads_cal_gcal_from_float(2.5, &gcal));
	zassert_equal(gcal, ADS_U24_MAX);

	/* 143,051147 nV * 2000 / 32 Ohm = 8940,697 nA primär je LSB */
	double lsb_na = ads_lsb_na(1u, 2000u, 32000u);

	zassert_true(lsb_na > 8940.0 && lsb_na < 8941.5);
	double lsb_na_g2 = ads_lsb_na(2u, 2000u, 32000u);

	zassert_true(lsb_na_g2 > 4470.0 && lsb_na_g2 < 4471.0);
}

ZTEST(sensor_adc_ll, test_frame_build_and_rx_crc)
{
	uint8_t f[ADS_FRAME_BYTES];
	const uint16_t d = 0x1234u;

	ads_frame_build(f, ads_cmd_wreg(ADS_REG_GAIN1, 1u), &d, 1u);
	zassert_equal(f[0], 0x62u);
	zassert_equal(f[1], 0x00u);
	zassert_equal(f[2], 0x00u);
	zassert_equal(f[3], 0x12u);
	zassert_equal(f[4], 0x34u);
	zassert_equal(f[5], 0x00u);
	for (size_t i = 6u; i < ADS_FRAME_BYTES; i++) {
		zassert_equal(f[i], 0u);
	}

	/* Mit RX-CRC: CRC über Wort 0..1 steht in Wort 2 */
	ads_frame_build_ex(f, ads_cmd_wreg(ADS_REG_GAIN1, 1u), &d, 1u, true);
	uint16_t expected_crc = ads_crc16(f, 6u, 0xFFFFu);

	zassert_equal(ads_word16(f, 2u), expected_crc);
	zassert_equal(f[8], 0u);
}

ZTEST(sensor_adc_ll, test_frame_decode_sign_and_status)
{
	uint8_t f[ADS_FRAME_BYTES] = { 0 };
	struct ads_frame_data dec;

	f[0] = 0x05u; /* STATUS 0x0500: RESET gesetzt */
	f[3] = 0x80u; /* CH0 = -8388608 */
	f[6] = 0x7Fu; f[7] = 0xFFu; f[8] = 0xFFu; /* CH1 = +8388607 */
	f[9] = 0xFFu; f[10] = 0xFFu; f[11] = 0xFFu; /* CH2 = -1 */

	uint16_t crc = ads_crc16(f, 27u, 0xFFFFu);

	f[27] = (uint8_t)(crc >> 8);
	f[28] = (uint8_t)crc;
	f[29] = 0u;

	zassert_true(ads_frame_decode(f, &dec));
	zassert_true(dec.crc_ok);
	zassert_equal(dec.status, ADS_RESET_STATUS);
	zassert_true(ads_status_has_fault(dec.status));
	zassert_false(ads_status_has_fault(0x00FFu));
	zassert_equal(dec.ch[0], -8388608);
	zassert_equal(dec.ch[1], 8388607);
	zassert_equal(dec.ch[2], -1);
	zassert_equal(dec.ch[3], 0);

	f[10] ^= 0x01u;
	zassert_false(ads_frame_decode(f, &dec));
	zassert_false(dec.crc_ok);
}
