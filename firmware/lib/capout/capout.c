/*
 * Umsetzung zu capout.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

#include "capout.h"

#define CAPOUT_LINE_BYTES 48u
#define CAPOUT_WORD_BYTES 3u

unsigned int capout_nch(uint8_t mask)
{
	unsigned int n = 0;

	for (; mask; mask &= (uint8_t)(mask - 1u)) {
		n++;
	}
	return n;
}

void capout_header(capout_line_fn out, void *ctx, const struct capout_hdr *h)
{
	char line[320];

	/* lsb_nv mit 6 Nachkommastellen wie bu cap, ohne Gleitkomma-printf */
	snprintf(line, sizeof(line),
		 "CAP HDR v=1 frames=%u mask=0x%02x nch=%u period_ns=%u lsb_nv=%u.%06u ratio=%u "
		 "burden_mohm=%u pre=%u trig=%d trig_ma=%u crc=%u clip=%u missed=%d fdata_mhz=%u",
		 (unsigned int)h->frames, h->mask, capout_nch(h->mask), (unsigned int)h->period_ns,
		 (unsigned int)(h->lsb_fv / 1000000u), (unsigned int)(h->lsb_fv % 1000000u),
		 (unsigned int)h->ratio, (unsigned int)h->burden_mohm, (unsigned int)h->pre,
		 (int)h->trig, (unsigned int)h->trig_ma, (unsigned int)h->crc,
		 (unsigned int)h->clip, (int)h->missed, (unsigned int)h->fdata_mhz);
	out(ctx, line);
}

/**
 * @brief Ein Byte des gepackten Datenstroms holen (ältester Rahmen zuerst).
 *
 * @param[in] src Ringpuffer mit den Rohdaten
 * @param[in] off Byte-Lage der ausgegebenen Kanäle im Rahmen, nch Einträge
 * @param[in] nch Anzahl der ausgegebenen Kanäle
 * @param[in] i Position im Datenstrom
 * @return Byte an dieser Position
 */
static uint8_t stream_byte(const struct capout_src *src, const uint8_t off[8],
			   unsigned int nch, uint32_t i)
{
	uint32_t fbytes = CAPOUT_WORD_BYTES * nch;
	uint32_t f = (src->start + i / fbytes) % src->ring_frames;
	uint32_t in = i % fbytes;

	return src->buf[f * src->stride + off[in / CAPOUT_WORD_BYTES] + in % CAPOUT_WORD_BYTES];
}

void capout_data(capout_line_fn out, void *ctx, const struct capout_hdr *h,
		 const struct capout_src *src)
{
	static const char hex[] = "0123456789abcdef";
	char line[24 + 2 * CAPOUT_LINE_BYTES];
	char payload[2 * CAPOUT_LINE_BYTES + 1];
	uint8_t off[8];
	unsigned int nch = 0;
	uint32_t total, lines = 0;

	for (unsigned int k = 0; k < 8; k++) {
		if (h->mask & (1u << k)) {
			off[nch++] = src->ch_off[k];
		}
	}
	total = (src->ring_frames > 0) ? h->frames * CAPOUT_WORD_BYTES * nch : 0;
	for (uint32_t pos = 0; pos < total; pos += CAPOUT_LINE_BYTES) {
		uint32_t len = (total - pos < CAPOUT_LINE_BYTES) ? total - pos : CAPOUT_LINE_BYTES;
		uint16_t sum = 0;

		for (uint32_t i = 0; i < len; i++) {
			uint8_t b = stream_byte(src, off, nch, pos + i);

			sum = (uint16_t)(sum + b);
			payload[2 * i] = hex[b >> 4];
			payload[2 * i + 1] = hex[b & 0xF];
		}
		payload[2 * len] = '\0';
		snprintf(line, sizeof(line), "CAP D %06x %s %04x", (unsigned int)pos, payload, sum);
		out(ctx, line);
		lines++;
	}
	snprintf(line, sizeof(line), "CAP END lines=%u bytes=%u", (unsigned int)lines,
		 (unsigned int)total);
	out(ctx, line);
}
