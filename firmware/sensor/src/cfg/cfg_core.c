/*
 * Startwerte, Prüfung und Zusammenführen der Konfiguration, ohne Zephyr.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "cfg.h"
#include "det_core.h"

/* Startwerte aus Plan 4.5, 4.6, 4.8 und 8.4 */
void cfg_defaults(struct cfg *c, float cal_gain, uint8_t adc_mode)
{
	memset(c, 0, sizeof(*c));
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		c->ch[i] = (struct cfg_ch){
			.cal_gain = cal_gain,
			.thr_abs_ma = (uint16_t)DET_THR_ABS_MA_DEFAULT,
			.thr_rel_permille = 30,
			.enabled = 1,
			.raw_enabled = 1,
			.pga = 1,
			.cal_mode = adc_mode,
		};
	}
	c->det = (struct cfg_det){
		.rest_ma = 10, .rest_permille = 10, .max_trans_ms = DET_MAX_TRANS_DEFAULT,
		.w_half = DET_W_DEFAULT, .gap_half = DET_G_DEFAULT,
	};
	c->raw = (struct cfg_raw){ .pre_samples = 160, .post_samples = 800, .max_per_hour = 200 };
	c->op = (struct cfg_op){
		.poll_idle_ms = 10000, .rms_interval_ms = 1000, .sync_interval_s = 60,
		.poll_active_ms = 100, .bundle_ms = 5000, .status_interval_s = 600,
		.max_payload = NILM_MAX_PAYLOAD,
	};
}

const char *cfg_check(const struct cfg *c)
{
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		const struct cfg_ch *k = &c->ch[i];

		if (!isfinite(k->cal_gain) || k->cal_gain < 0.5f || k->cal_gain > 2.0f) {
			return "cal_gain außerhalb 0,5 bis 2";
		}
		if (k->cal_offset > 1000000 || k->cal_offset < -1000000) {
			return "cal_offset außerhalb ±1 000 000 LSB";
		}
		if (k->pga < 1u || k->pga > 128u || (k->pga & (k->pga - 1u)) != 0u) {
			return "pga ist keine Zweierpotenz 1 bis 128";
		}
		if (k->thr_abs_ma < 5u) {
			return "thr_abs_ma unter 5 mA";
		}
		if (k->thr_rel_permille > 500u) {
			return "thr_rel über 500 Promille";
		}
	}
	if (c->det.w_half < 1u || c->det.w_half > 6u || c->det.gap_half > 6u ||
	    c->det.w_half + c->det.gap_half > 8u) {
		return "Fenster W 1 bis 6, Lücke G 0 bis 6, zusammen höchstens 8";
	}
	if (c->det.max_trans_ms < 100u || c->det.max_trans_ms > 60000u) {
		return "max_trans_ms außerhalb 100 bis 60000";
	}
	if (c->det.rest_ma < 1u && c->det.rest_permille < 1u) {
		return "Ruhekriterium fehlt";
	}
	if (c->raw.post_samples < 1u ||
	    (uint32_t)c->raw.pre_samples + c->raw.post_samples > DET_RAW_MAX) {
		return "Rohdatenfenster länger als 960 Werte";
	}
	if (c->op.rms_interval_ms < 1000u || c->op.rms_interval_ms % 1000u != 0u) {
		return "rms_interval_ms muss ein Vielfaches von 1000 sein";
	}
	if (c->op.sync_interval_s < 10u || c->op.status_interval_s < 10u) {
		return "Abstand von Zeitabgleich oder Status unter 10 s";
	}
	if (c->op.poll_idle_ms < 100u || c->op.poll_idle_ms > 60000u ||
	    c->op.poll_active_ms < 10u || c->op.poll_active_ms > c->op.poll_idle_ms) {
		return "Poll-Periode außerhalb des Bereichs";
	}
	if (c->op.bundle_ms > 60000u) {
		return "bundle_ms über 60000";
	}
	/* kleinste Größe, in die ein Hello (146 Byte) noch passt */
	if (c->op.max_payload < NILM_HELLO_LEN || c->op.max_payload > NILM_MAX_PAYLOAD) {
		return "max_payload außerhalb 146 bis 512";
	}
	return NULL;
}

/* Feld übernehmen, wenn sein Schlüssel (Bitnummer in present) in der Nachricht stand */
#define TAKE(dst, src, key, field)                                                                 \
	do {                                                                                       \
		if ((src)->present & (1u << (key))) {                                              \
			(dst)->field = (src)->field;                                               \
		}                                                                                  \
	} while (0)

void cfg_merge(struct cfg *c, const struct nilm_cfg *m, uint8_t adc_mode)
{
	c->cfg_ver = m->cfg_ver;
	for (unsigned int i = 0; i < m->n_channels; i++) {
		const struct nilm_cfg_ch *s = &m->channels[i];
		struct cfg_ch *d = &c->ch[s->ch];

		TAKE(d, s, 1, enabled);
		TAKE(d, s, 2, pga);
		TAKE(d, s, 3, cal_gain);
		if (s->present & (1u << 3)) {
			d->cal_mode = adc_mode;
		}
		TAKE(d, s, 4, cal_offset);
		TAKE(d, s, 5, thr_abs_ma);
		TAKE(d, s, 6, thr_rel_permille);
		TAKE(d, s, 7, raw_enabled);
	}
	TAKE(&c->det, &m->det, 0, w_half);
	TAKE(&c->det, &m->det, 1, gap_half);
	TAKE(&c->det, &m->det, 2, rest_ma);
	TAKE(&c->det, &m->det, 3, rest_permille);
	TAKE(&c->det, &m->det, 4, max_trans_ms);
	TAKE(&c->raw, &m->raw, 0, pre_samples);
	TAKE(&c->raw, &m->raw, 1, post_samples);
	TAKE(&c->raw, &m->raw, 2, max_per_hour);
	TAKE(&c->op, &m->op, 0, rms_interval_ms);
	TAKE(&c->op, &m->op, 1, sync_interval_s);
	TAKE(&c->op, &m->op, 2, poll_idle_ms);
	TAKE(&c->op, &m->op, 3, poll_active_ms);
	TAKE(&c->op, &m->op, 4, bundle_ms);
	TAKE(&c->op, &m->op, 5, status_interval_s);
	TAKE(&c->op, &m->op, 6, max_payload);
#undef TAKE
}
