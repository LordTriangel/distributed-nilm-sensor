/*
 * Mitschnittformat (lib/capout) gegen das Format von `bu cap out`, das
 * tools/capture/capture.py liest (Kopfzeile, Datenzeilen mit Summe, Ende).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <zephyr/ztest.h>

#include "capout.h"

#define MAX_LINES 8

static char lines[MAX_LINES][256];
static unsigned int n_lines;

/**
 * @brief Rückruf für capout: Zeile in lines ablegen und zählen.
 *
 * @param[in] ctx unbenutzt
 * @param[in] line ausgegebene Zeile
 */
static void collect(void *ctx, const char *line)
{
	ARG_UNUSED(ctx);
	if (n_lines < MAX_LINES) {
		strncpy(lines[n_lines], line, sizeof(lines[0]) - 1);
	}
	n_lines++;
}

/**
 * @brief Vor jedem Test: gesammelte Zeilen verwerfen.
 *
 * @param[in] fixture unbenutzt
 */
static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(lines, 0, sizeof(lines));
	n_lines = 0;
}

ZTEST_SUITE(capout, NULL, NULL, before, NULL, NULL);

ZTEST(capout, test_header)
{
	const struct capout_hdr h = {
		.frames = 4000, .mask = 0x09, .period_ns = 250000, .lsb_fv = 143051147,
		.ratio = 2000, .burden_mohm = 32000, .pre = 800, .trig = 812, .trig_ma = 300,
		.crc = 0, .clip = 1, .missed = -1, .fdata_mhz = 4000000,
	};

	capout_header(collect, NULL, &h);
	zassert_equal(n_lines, 1);
	zassert_str_equal(lines[0],
			  "CAP HDR v=1 frames=4000 mask=0x09 nch=2 period_ns=250000 "
			  "lsb_nv=143.051147 ratio=2000 burden_mohm=32000 pre=800 trig=812 "
			  "trig_ma=300 crc=0 clip=1 missed=-1 fdata_mhz=4000000");
}

ZTEST(capout, test_data_ring_and_full_frames)
{
	/* 3 volle ADC-Rahmen (30 Byte), Ring beginnt bei Rahmen 1, Kanäle 0 und 2 */
	uint8_t buf[3 * 30] = { 0 };
	const struct capout_hdr h = { .frames = 3, .mask = 0x05 };
	struct capout_src src = { .buf = buf, .ring_frames = 3, .start = 1, .stride = 30 };

	for (unsigned int k = 0; k < 8; k++) {
		src.ch_off[k] = (uint8_t)(3u * (1u + k));
	}
	for (unsigned int f = 0; f < 3; f++) {
		buf[f * 30 + 3] = (uint8_t)(0x10 + f); /* CH0, MSB */
		buf[f * 30 + 9] = (uint8_t)(0x20 + f); /* CH2, MSB */
		buf[f * 30 + 11] = 0x01;               /* CH2, LSB */
	}
	capout_data(collect, NULL, &h, &src);
	zassert_equal(n_lines, 2);
	/* Reihenfolge Rahmen 1, 2, 0; je Rahmen CH0 dann CH2; Summe 16 bit */
	zassert_str_equal(lines[0], "CAP D 000000 110000210001120000220001100000200001 0099");
	zassert_str_equal(lines[1], "CAP END lines=1 bytes=18");
}

/* 51 Byte passen nicht in eine Zeile zu 48: der Rest steht mit Offset 0x30 in der zweiten */
ZTEST(capout, test_line_split)
{
	static uint8_t buf[17 * 3];
	const struct capout_hdr h = { .frames = 17, .mask = 0x01 };
	const struct capout_src src = { .buf = buf, .ring_frames = 17, .stride = 3 };

	memset(buf, 0xFF, sizeof(buf));
	capout_data(collect, NULL, &h, &src);
	zassert_equal(n_lines, 3);
	zassert_equal(strncmp(lines[1], "CAP D 000030 ffffff ", 20), 0);
	zassert_str_equal(lines[2], "CAP END lines=2 bytes=51");
}
