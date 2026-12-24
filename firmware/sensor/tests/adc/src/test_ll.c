/*
 * Ergänzungen von ads131m08_ll für das Modul adc (Eingangs-CRC, GAIN,
 * Kanalregister, OCAL/GCAL, Rahmenprüfung). Die Grundfunktionen (Befehle,
 * CRC, Rahmen) testet firmware/bringup/tests/ads_ll.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/ztest.h>

#include "ads131m08_ll.h"

ZTEST_SUITE(ads_ll_ext, NULL, NULL, NULL, NULL, NULL);

ZTEST(ads_ll_ext, test_frame_build_crc)
{
	uint8_t f[ADS_FRAME_BYTES];
	const uint16_t d = 0x2110;
	uint16_t crc;

	/* NULL mit CRC: Wort 0 = Befehl, Wort 1 = CRC über die 3 Bytes von Wort 0 */
	ads_frame_build_crc(f, ADS_CMD_NULL, NULL, 0);
	crc = ads_crc16(f, 3, 0xFFFF);
	zassert_equal(ads_word16(f, 1), crc);
	zassert_equal(f[5], 0);
	for (int i = 6; i < ADS_FRAME_BYTES; i++) {
		zassert_equal(f[i], 0);
	}
	/* WREG mit einem Datenwort: CRC über Befehl und Daten (6 Bytes) im dritten Wort */
	ads_frame_build_crc(f, ads_cmd_wreg(ADS_REG_MODE, 1), &d, 1);
	zassert_equal(ads_word16(f, 0), 0x6100);
	zassert_equal(ads_word16(f, 1), 0x2110);
	zassert_equal(ads_word16(f, 2), ads_crc16(f, 6, 0xFFFF));
}

ZTEST(ads_ll_ext, test_channel_registers)
{
	/* CH0/CH1 belegt (Zephyr adc_ads131m02.c), Rest gleiche Schrittweite */
	zassert_equal(ADS_REG_CH_CFG(0), 0x09);
	zassert_equal(ADS_REG_CH_OCAL_MSB(0), 0x0A);
	zassert_equal(ADS_REG_CH_GCAL_LSB(0), 0x0D);
	zassert_equal(ADS_REG_CH_CFG(1), 0x0E);
	zassert_equal(ADS_REG_CH_CFG(7), 0x2C);
	zassert_equal(ADS_REG_CH_GCAL_LSB(7), 0x30);
	zassert_true(ADS_REG_CH_GCAL_LSB(7) < ADS_REG_REGMAP_CRC);
}

ZTEST(ads_ll_ext, test_osr_gain_codes)
{
	zassert_equal(ads_osr_code(128), 0);
	zassert_equal(ads_osr_code(256), 1);
	zassert_equal(ads_osr_code(1024), 3);
	zassert_equal(ads_osr_code(16384), 7);
	zassert_equal(ads_osr_code(250), -1);
	zassert_equal(ads_osr_code(32768), -1);
	/* CLOCK 0xFF8E der Bring-Up = OSR-Kode 3, HR */
	zassert_equal((ADS_CLOCK_BRINGUP & ADS_CLOCK_OSR_MSK) >> ADS_CLOCK_OSR_POS, 3);
	zassert_equal(ADS_CLOCK_BRINGUP & ADS_CLOCK_PWR_MSK, ADS_CLOCK_PWR_HR);

	zassert_equal(ads_gain_code(1), 0);
	zassert_equal(ads_gain_code(2), 1);
	zassert_equal(ads_gain_code(128), 7);
	zassert_equal(ads_gain_code(3), -1);
	zassert_equal(ads_gain_code(0), -1);
}

ZTEST(ads_ll_ext, test_gain_regs)
{
	uint8_t code[ADS_CHANNELS] = { 1, 0, 3, 7, 0, 7, 2, 4 };
	uint16_t g1, g2;

	ads_gain_regs(code, &g1, &g2);
	zassert_equal(g1, 0x7301);
	zassert_equal(g2, 0x4270);
}

ZTEST(ads_ll_ext, test_cal24_split)
{
	uint16_t msb, lsb;

	ads_cal24_split(ADS_GCAL_UNITY, &msb, &lsb);
	zassert_equal(msb, 0x8000);
	zassert_equal(lsb, 0x0000);
	ads_cal24_split((uint32_t)-5 & 0xFFFFFF, &msb, &lsb);
	zassert_equal(msb, 0xFFFF);
	zassert_equal(lsb, 0xFB00);
}

ZTEST(ads_ll_ext, test_id_valid)
{
	zassert_true(ads_id_valid(0x2801));
	zassert_true(ads_id_valid(0x2800));
	zassert_false(ads_id_valid(0x0000));
	zassert_false(ads_id_valid(0xFFFF));
	zassert_false(ads_id_valid(0x2401)); /* ADS131M04 */
}

/**
 * @brief Empfangenen Rahmen mit gültigem CRC bauen, alle übrigen Kanäle 0.
 *
 * @param[out] f Rahmen
 * @param[in] st Statuswort
 * @param[in] ch3 Messwert von Kanal 3 in LSB
 */
static void frame_with(uint8_t f[ADS_FRAME_BYTES], uint16_t st, int32_t ch3)
{
	uint16_t crc;

	memset(f, 0, ADS_FRAME_BYTES);
	f[0] = (uint8_t)(st >> 8);
	f[1] = (uint8_t)st;
	f[12] = (uint8_t)((uint32_t)ch3 >> 16);
	f[13] = (uint8_t)((uint32_t)ch3 >> 8);
	f[14] = (uint8_t)ch3;
	crc = ads_crc16(f, 27, 0xFFFF);
	f[27] = (uint8_t)(crc >> 8);
	f[28] = (uint8_t)crc;
}

ZTEST(ads_ll_ext, test_frame_check)
{
	uint8_t f[ADS_FRAME_BYTES];

	frame_with(f, 0x01FF, 1234);
	zassert_equal(ads_frame_check(f, 0xFF), 0);
	/* nur CH0..CH3 freigegeben, DRDY-Bits passen */
	frame_with(f, 0x010F, 0);
	zassert_equal(ads_frame_check(f, 0x0F), 0);
	zassert_equal(ads_frame_check(f, 0xFF), ADS_CHK_DRDY);
	frame_with(f, 0x01FF | ADS_STATUS_RESET | ADS_STATUS_CRC_ERR, 0);
	zassert_equal(ads_frame_check(f, 0xFF), ADS_CHK_RESET | ADS_CHK_RX_CRC);
	frame_with(f, 0x01FF | ADS_STATUS_REG_MAP | ADS_STATUS_F_RESYNC, 0);
	zassert_equal(ads_frame_check(f, 0xFF), ADS_CHK_REG_MAP | ADS_CHK_RESYNC);
	/* Übersteuerung nur auf freigegebenen Kanälen */
	frame_with(f, 0x01FF, 8388607);
	zassert_equal(ads_frame_check(f, 0xFF), ADS_CHK_CLIP);
	frame_with(f, 0x01F7, -8388608);
	zassert_equal(ads_frame_check(f, 0xF7), 0);
	/* falsches CRC überdeckt alles andere */
	frame_with(f, 0x01FF | ADS_STATUS_RESET, 0);
	f[20] ^= 0x10;
	zassert_equal(ads_frame_check(f, 0xFF), ADS_CHK_CRC);
}
