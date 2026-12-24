/*
 * Tests für ads131m08_ll (Rahmen, Befehle, CRC). Läuft auf native_sim:
 *   west twister -T distributed-nilm-sensor/firmware/bringup/tests -p native_sim
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/ztest.h>

#include "ads131m08_ll.h"

ZTEST_SUITE(ads_ll, NULL, NULL, NULL, NULL, NULL);

/* Prüfwert CRC-16/CCITT-FALSE (Poly 0x1021, Start 0xFFFF) für "123456789" = 0x29B1 */
ZTEST(ads_ll, test_crc_check_value)
{
	const uint8_t s[] = "123456789";

	zassert_equal(ads_crc16(s, 9, 0xFFFF), 0x29B1);
}

/* Adresse in Bits 12:7, Anzahl - 1 in Bits 6:0; 0x3E prüft das oberste Adressbit */
ZTEST(ads_ll, test_cmd_encoding)
{
	zassert_equal(ads_cmd_rreg(ADS_REG_ID, 1), 0xA000);
	zassert_equal(ads_cmd_rreg(ADS_REG_MODE, 1), 0xA100);
	zassert_equal(ads_cmd_rreg(ADS_REG_CLOCK, 1), 0xA180);
	zassert_equal(ads_cmd_wreg(ADS_REG_GAIN1, 1), 0x6200);
	zassert_equal(ads_ack_wreg(ADS_REG_GAIN1, 1), 0x4200);
	zassert_equal(ads_cmd_rreg(0x3E, 1), 0xBF00);
}

/* Aus Einzelbits gebildete Startwerte gegen die auf Einheit 01 erprobten Zahlen */
ZTEST(ads_ll, test_register_values)
{
	zassert_equal(ADS_MODE_BRINGUP, 0x0110);
	zassert_equal(ADS_CLOCK_BRINGUP, 0xFF8E);
	/* Reset-Wert CLOCK 0xFF0E = alle Kanäle, OSR 1024, HR, XTAL_DIS = 0 */
	zassert_equal(ADS_RESET_CLOCK & 0x1Cu, ADS_CLOCK_OSR_1024);
	zassert_equal(ADS_RESET_CLOCK & 0x03u, ADS_CLOCK_PWR_HR);
	zassert_equal(ADS_RESET_MODE & ~ADS_MODE_RESET, ADS_MODE_BRINGUP);
}

/* 16-bit-Worte stehen linksbündig im 24-bit-Wort, der Rest des Rahmens ist 0 */
ZTEST(ads_ll, test_frame_build)
{
	uint8_t f[ADS_FRAME_BYTES];
	const uint16_t d = 0x1234;

	ads_frame_build(f, ads_cmd_wreg(ADS_REG_GAIN1, 1), &d, 1);
	zassert_equal(f[0], 0x62);
	zassert_equal(f[1], 0x00);
	zassert_equal(f[2], 0x00);
	zassert_equal(f[3], 0x12);
	zassert_equal(f[4], 0x34);
	zassert_equal(f[5], 0x00);
	for (int i = 6; i < ADS_FRAME_BYTES; i++) {
		zassert_equal(f[i], 0);
	}
}

ZTEST(ads_ll, test_channel_sign)
{
	uint8_t f[ADS_FRAME_BYTES] = { 0 };

	/* Kanal 0 = 0x800000 (Minimum), Kanal 1 = 0x7FFFFF, Kanal 2 = 0xFFFFFF (-1) */
	f[3] = 0x80;
	f[6] = 0x7F; f[7] = 0xFF; f[8] = 0xFF;
	f[9] = 0xFF; f[10] = 0xFF; f[11] = 0xFF;
	zassert_equal(ads_channel(f, 0), -8388608);
	zassert_equal(ads_channel(f, 1), 8388607);
	zassert_equal(ads_channel(f, 2), -1);
	zassert_equal(ads_channel(f, 3), 0);
}

/* CRC über Wort 0 bis 8 (27 Byte); ein gekipptes Bit muss auffallen */
ZTEST(ads_ll, test_frame_crc)
{
	uint8_t f[ADS_FRAME_BYTES];

	for (int i = 0; i < ADS_FRAME_BYTES; i++) {
		f[i] = (uint8_t)(i * 7 + 3);
	}
	uint16_t crc = ads_crc16(f, 27, 0xFFFF);

	f[27] = (uint8_t)(crc >> 8);
	f[28] = (uint8_t)crc;
	f[29] = 0;
	zassert_true(ads_frame_crc_ok(f));
	f[10] ^= 0x01;
	zassert_false(ads_frame_crc_ok(f));
}

ZTEST(ads_ll, test_status_word)
{
	uint8_t f[ADS_FRAME_BYTES] = { 0 };

	f[0] = 0x05; /* STATUS 0x0500: RESET-Bit, WLENGTH 24 bit */
	zassert_equal(ads_word16(f, 0), ADS_RESET_STATUS);
	zassert_true(ads_word16(f, 0) & ADS_STATUS_RESET);
}
