/*
 * Umsetzung zu cap_core.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cap_core.h"

void cap_core_run(struct cap_job *j, uint8_t *buf, uint8_t mask, uint32_t want, int32_t thr,
		  uint32_t pre, uint32_t base_frames)
{
	memset(j, 0, sizeof(*j));
	j->buf = buf;
	j->mask = mask;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		j->nch += (mask >> k) & 1u;
	}
	j->want = want;
	j->thr = thr;
	j->trig = -1;
	if (thr > 0) {
		j->pre = pre;
		j->base_target = base_frames;
		j->stop_n = UINT32_MAX; /* steht erst mit der Auslösung fest */
		j->phase = CAP_BASELINE;
	} else {
		j->stop_n = want;
		j->phase = CAP_RUN;
	}
}

void cap_core_rms(struct cap_job *j, uint32_t frames)
{
	memset(j, 0, sizeof(*j));
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		j->min[k] = INT32_MAX;
		j->max[k] = INT32_MIN;
	}
	j->rms_target = frames;
	j->phase = CAP_RMS;
}

/**
 * @brief Rahmen zur Grundlinie vor einer Auslösung mitteln; danach beginnt der Mitschnitt.
 *
 * @param[in,out] j Auftrag
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_baseline(struct cap_job *j, const uint8_t *f)
{
	if (!ads_frame_crc_ok(f)) {
		return;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		j->base_sum[k] += ads_channel(f, k);
	}
	if (++j->base_n < j->base_target) {
		return;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		j->base[k] = (int32_t)(j->base_sum[k] / (int64_t)j->base_n);
	}
	j->phase = CAP_RUN;
}

/**
 * @brief Rahmen in den Ringpuffer schreiben und auf die Auslösung prüfen.
 *
 * @param[in,out] j Auftrag
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_run(struct cap_job *j, const uint8_t *f)
{
	bool crc_ok = ads_frame_crc_ok(f);
	uint8_t *dst = &j->buf[(j->n % j->want) * ADS_WORD_BYTES * j->nch];

	/* auch fehlerhafte Rahmen aufheben: sonst verschöbe sich die Zeit dahinter */
	j->crc_err += crc_ok ? 0u : 1u;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		int32_t v;

		if (!(j->mask & (1u << k))) {
			continue;
		}
		v = ads_channel(f, k);
		memcpy(dst, &f[ADS_WORD_BYTES * (1u + k)], ADS_WORD_BYTES);
		dst += ADS_WORD_BYTES;
		if (v == INT32_C(8388607) || v == INT32_C(-8388608)) {
			j->clip++;
		}
		/* erst mit vollem Vorlauf auslösen, sonst fehlte er im Mitschnitt */
		if (j->thr > 0 && crc_ok && j->trig < 0 && j->n >= j->pre &&
		    abs(v - j->base[k]) > j->thr) {
			j->trig = (int32_t)j->n;
			j->stop_n = j->n + (j->want - j->pre);
		}
	}
	if (++j->n == j->stop_n) {
		j->phase = CAP_IDLE;
	}
}

/**
 * @brief Rahmen in die Summen für cap rms aufnehmen.
 *
 * @param[in,out] j Auftrag
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_rms(struct cap_job *j, const uint8_t *f)
{
	if (!ads_frame_crc_ok(f)) {
		j->crc_err++;
	} else {
		for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
			int32_t v = ads_channel(f, k);

			j->sum[k] += v;
			j->sq[k] += (int64_t)v * v;
			j->min[k] = v < j->min[k] ? v : j->min[k];
			j->max[k] = v > j->max[k] ? v : j->max[k];
		}
		j->rms_frames++;
	}
	if (j->rms_frames + j->crc_err >= j->rms_target) {
		j->phase = CAP_IDLE;
	}
}

bool cap_core_feed(struct cap_job *j, const uint8_t *f)
{
	switch (j->phase) {
	case CAP_BASELINE:
		feed_baseline(j, f);
		break;
	case CAP_RUN:
		feed_run(j, f);
		break;
	case CAP_RMS:
		feed_rms(j, f);
		break;
	default:
		break;
	}
	return j->phase == CAP_IDLE;
}

void cap_core_span(const struct cap_job *j, uint32_t *frames, uint32_t *start, int32_t *trig)
{
	*frames = j->n < j->want ? j->n : j->want;
	*start = j->n > j->want ? j->n % j->want : 0u;
	*trig = j->trig >= 0 ? j->trig - (int32_t)(j->n - *frames) : -1;
}

struct cap_rms cap_core_rms_get(const struct cap_job *j, unsigned int ch)
{
	double mean = (double)j->sum[ch] / j->rms_frames;
	double var = (double)j->sq[ch] / j->rms_frames - mean * mean;

	return (struct cap_rms){
		.mean = mean,
		.rms = var > 0.0 ? sqrt(var) : 0.0, /* Rundung kann knapp unter 0 führen */
		.peak = fmax(fabs(j->max[ch] - mean), fabs(j->min[ch] - mean)),
	};
}
