/*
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
