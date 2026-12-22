/*
 * Umsetzung zu ads131m08_ll.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "ads131m08_ll.h"

#define ADS_CODE_MAX 7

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

/**
 * @brief 16-bit-Wert linksbündig in ein 24-bit-Wort schreiben.
 *
 * @param[out] p Ziel, 3 Byte
 * @param[in] v Wert
 */
static void put_word16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
	p[2] = 0;
}

void ads_frame_build(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
		     const uint16_t *data, size_t n)
{
	memset(frame, 0, ADS_FRAME_BYTES);
	put_word16(&frame[0], cmd);
	for (size_t i = 0; i < n && (i + 1u) < ADS_FRAME_WORDS; i++) {
		put_word16(&frame[(i + 1u) * ADS_WORD_BYTES], data[i]);
	}
}

void ads_frame_build_crc(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
			 const uint16_t *data, size_t n)
{
	/* Platz für das CRC-Wort lassen: höchstens 8 Datenworte */
	size_t words = (n < ADS_FRAME_WORDS - 2u) ? n + 1u : ADS_FRAME_WORDS - 1u;
	uint16_t crc;

	ads_frame_build(frame, cmd, data, words - 1u);
	crc = ads_crc16(frame, words * ADS_WORD_BYTES, 0xFFFFu);
	put_word16(&frame[words * ADS_WORD_BYTES], crc);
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

int ads_osr_code(uint32_t osr)
{
	for (int code = 0; code <= ADS_CODE_MAX; code++) {
		if (osr == (128u << code)) {
			return code;
		}
	}
	return -1;
}

int ads_gain_code(uint32_t gain)
{
	for (int code = 0; code <= ADS_CODE_MAX; code++) {
		if (gain == (1u << code)) {
			return code;
		}
	}
	return -1;
}

void ads_gain_regs(const uint8_t code[ADS_CHANNELS], uint16_t *gain1, uint16_t *gain2)
{
	uint16_t g[2] = { 0, 0 };

	for (unsigned int ch = 0; ch < ADS_CHANNELS; ch++) {
		g[ch / 4u] |= (uint16_t)((code[ch] & ADS_CODE_MAX) << ADS_GAIN_FIELD_POS(ch));
	}
	*gain1 = g[0];
	*gain2 = g[1];
}

uint32_t ads_frame_check(const uint8_t frame[ADS_FRAME_BYTES], uint8_t ch_mask)
{
	uint16_t st;
	uint32_t flags = 0;

	if (!ads_frame_crc_ok(frame)) {
		return ADS_CHK_CRC;
	}
	st = ads_word16(frame, 0);
	if (st & ADS_STATUS_RESET) {
		flags |= ADS_CHK_RESET;
	}
	if (st & ADS_STATUS_CRC_ERR) {
		flags |= ADS_CHK_RX_CRC;
	}
	if (st & ADS_STATUS_F_RESYNC) {
		flags |= ADS_CHK_RESYNC;
	}
	if (st & ADS_STATUS_REG_MAP) {
		flags |= ADS_CHK_REG_MAP;
	}
	if ((st & ch_mask) != ch_mask) {
		flags |= ADS_CHK_DRDY;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		int32_t v = ads_channel(frame, k);

		if ((ch_mask & (1u << k)) && (v == INT32_C(8388607) || v == INT32_C(-8388608))) {
			flags |= ADS_CHK_CLIP;
		}
	}
	return flags;
}
