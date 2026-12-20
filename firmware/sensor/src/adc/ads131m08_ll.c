/*
 * ADS131M08: Produktive Low-Level-Schicht (ohne Zephyr-Abhängigkeit).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "ads131m08_ll.h"

uint16_t ads_crc16(const uint8_t *data, size_t len, uint16_t seed)
{
	uint16_t crc = seed;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
					      : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

static void put_word16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
	p[2] = 0u;
}

void ads_frame_build(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
		     const uint16_t *data, size_t n)
{
	ads_frame_build_ex(frame, cmd, data, n, false);
}

void ads_frame_build_ex(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
			const uint16_t *data, size_t n, bool rx_crc_en)
{
	size_t words = 1u;

	memset(frame, 0, ADS_FRAME_BYTES);
	put_word16(&frame[0], cmd);
	for (size_t i = 0; data != NULL && i < n && words < ADS_FRAME_WORDS; i++) {
		put_word16(&frame[words * ADS_WORD_BYTES], data[i]);
		words++;
	}
	if (rx_crc_en && words < ADS_FRAME_WORDS) {
		uint16_t crc = ads_crc16(frame, words * ADS_WORD_BYTES, 0xFFFFu);

		put_word16(&frame[words * ADS_WORD_BYTES], crc);
	}
}

uint32_t ads_word(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx)
{
	const uint8_t *p = &frame[idx * ADS_WORD_BYTES];

	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

int32_t ads_channel(const uint8_t frame[ADS_FRAME_BYTES], unsigned int k)
{
	uint32_t w = ads_word(frame, k + 1u);

	if (w & 0x800000u) {
		w |= 0xFF000000u;
	}
	return (int32_t)w;
}

bool ads_frame_crc_ok(const uint8_t frame[ADS_FRAME_BYTES])
{
	uint16_t crc = ads_crc16(frame, (ADS_FRAME_WORDS - 1u) * ADS_WORD_BYTES, 0xFFFFu);

	return crc == ads_word16(frame, ADS_FRAME_WORDS - 1u);
}

bool ads_frame_decode(const uint8_t frame[ADS_FRAME_BYTES],
		      struct ads_frame_data *out)
{
	bool ok = ads_frame_crc_ok(frame);

	if (out == NULL) {
		return ok;
	}
	out->status = ads_word16(frame, 0u);
	out->crc_ok = ok;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		out->ch[k] = ads_channel(frame, k);
	}
	return ok;
}

bool ads_clock_for_hz(uint32_t clk_hz, uint8_t ch_mask, bool ext_ref,
		      uint16_t *out_clock, uint32_t *out_osr)
{
	uint16_t osr_bits;
	uint16_t pwr_bits;
	uint32_t osr;

	switch (clk_hz) {
	case 8192000u:
		osr = 1024u;
		osr_bits = ADS_CLOCK_OSR_1024;
		pwr_bits = ADS_CLOCK_PWR_HR;
		break;
	case 4096000u:
		osr = 512u;
		osr_bits = ADS_CLOCK_OSR_512;
		pwr_bits = ADS_CLOCK_PWR_LP;
		break;
	case 2048000u:
		osr = 256u;
		osr_bits = ADS_CLOCK_OSR_256;
		pwr_bits = ADS_CLOCK_PWR_VLP;
		break;
	default:
		return false;
	}

	if (out_clock != NULL) {
		uint16_t clk = (uint16_t)(((uint16_t)ch_mask << 8) |
					  ADS_CLOCK_XTAL_DIS |
					  osr_bits | pwr_bits);

		if (ext_ref) {
			clk |= ADS_CLOCK_EXTREF_EN;
		}
		*out_clock = clk;
	}
	if (out_osr != NULL) {
		*out_osr = osr;
	}
	return true;
}

uint32_t ads_expected_period_ns(uint32_t clk_hz, uint32_t osr)
{
	if (clk_hz == 0u || osr == 0u) {
		return 0u;
	}
	return (uint32_t)(((uint64_t)2u * osr * 1000000000ull + (clk_hz / 2u)) / clk_hz);
}

bool ads_drdy_period_ok(uint32_t measured_ns, uint32_t expected_ns,
			uint32_t tol_permille)
{
	if (expected_ns == 0u || measured_ns == 0u) {
		return false;
	}
	uint64_t diff = (measured_ns >= expected_ns)
				? (uint64_t)(measured_ns - expected_ns)
				: (uint64_t)(expected_ns - measured_ns);
	uint64_t max_diff = ((uint64_t)expected_ns * tol_permille) / 1000u;

	return diff <= max_diff;
}

bool ads_gain_to_code(uint8_t gain, uint8_t *out_code)
{
	uint8_t code;

	switch (gain) {
	case 1u:
		code = 0u;
		break;
	case 2u:
		code = 1u;
		break;
	case 4u:
		code = 2u;
		break;
	case 8u:
		code = 3u;
		break;
	case 16u:
		code = 4u;
		break;
	case 32u:
		code = 5u;
		break;
	case 64u:
		code = 6u;
		break;
	case 128u:
		code = 7u;
		break;
	default:
		return false;
	}
	if (out_code != NULL) {
		*out_code = code;
	}
	return true;
}

bool ads_gain_regs_build(const uint8_t gains[ADS_CHANNELS],
			 uint16_t *out_gain1, uint16_t *out_gain2)
{
	uint16_t g1 = 0u;
	uint16_t g2 = 0u;

	if (gains == NULL) {
		return false;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		uint8_t code = 0u;

		if (!ads_gain_to_code(gains[k], &code)) {
			return false;
		}
		if (k < 4u) {
			g1 |= (uint16_t)((uint16_t)code << (k * 4u));
		} else {
			g2 |= (uint16_t)((uint16_t)code << ((k - 4u) * 4u));
		}
	}
	if (out_gain1 != NULL) {
		*out_gain1 = g1;
	}
	if (out_gain2 != NULL) {
		*out_gain2 = g2;
	}
	return true;
}

void ads_cal_pack_u24(uint32_t val24, uint16_t *out_msb, uint16_t *out_lsb)
{
	uint32_t v = val24 & ADS_U24_MAX;

	if (out_msb != NULL) {
		*out_msb = (uint16_t)(v >> 8);
	}
	if (out_lsb != NULL) {
		*out_lsb = (uint16_t)((v & 0xFFu) << 8);
	}
}

bool ads_cal_gcal_from_float(double factor, uint32_t *out_gcal24)
{
	if (out_gcal24 == NULL || factor < 0.0) {
		return false;
	}
	double scaled = factor * (double)ADS_GCAL_UNITY + 0.5;

	if (scaled > (double)ADS_U24_MAX) {
		*out_gcal24 = ADS_U24_MAX;
		return false;
	}
	*out_gcal24 = (uint32_t)scaled;
	return true;
}

double ads_lsb_na(uint8_t pga_gain, uint32_t ct_ratio, uint32_t burden_mohm)
{
	if (pga_gain == 0u || burden_mohm == 0u) {
		return 0.0;
	}
	return (ADS_LSB_NV_GAIN1 / (double)pga_gain) * (double)ct_ratio /
	       ((double)burden_mohm / 1000.0);
}
