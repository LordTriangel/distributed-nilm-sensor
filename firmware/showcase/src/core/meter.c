/*
 * Umsetzung zu meter.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "meter.h"
#include "proto/nilm_proto.h"

#define PI_F          3.14159265f
#define SQRT2_F       1.41421356f
#define CLIP_LSB      8380000 /* Vollausschlag 2^23 - 1, etwas Abstand */
#define NULL_MAX_MA   200.0f
#define F_STEP_MAX    0.10f   /* größerer Phasensprung je Block: geschaltet, nicht Netz */
#define F_BLOCKS      50u     /* Frequenz aus 1 s */
#define TH_AGE_MAX    250u    /* 5 s: so lange gilt die letzte Frequenz weiter */
#define SHAPE_MIN_MA  5.0f    /* darunter sind Scheitelfaktor und Verzerrung nur Rauschen */
#define PH_AVG        3u      /* Blöcke, über die Zeiger vor und nach dem Schalten mitteln */
#define PRE_ZERO_MA   10.0f   /* so wenig Strom vorher: Zeiger vorher = 0 */
#define THR_REL       0.02f   /* empfindlicher als im Feld (3 %): lieber ein Ereignis zu viel zeigen */
#define ALL_OFF_MA    12.0f
#define TAIL_BLK      50      /* 1 s: so lange nach dem Einschalten kann ein Anlauf noch ausklingen */
#define TAIL_FRACTION 0.3f    /* ... und höchstens um diesen Anteil des Sprungs fallen */

/**
 * @brief Quadratisch abziehen: sqrt(a² - b²), mindestens 0.
 *
 * @param[in] a Messwert
 * @param[in] b Grundpegel
 * @return Rest
 */
static float qsub(float a, float b)
{
	return a > b ? sqrtf(a * a - b * b) : 0.0f;
}

/* ------------------------------------------------------------ Ereignisse */

/**
 * @brief Zeiger mehrerer Blöcke auf einen Bezugsblock drehen und mitteln.
 *
 * @param[in] m Zustand
 * @param[in] first erster Block
 * @param[in] ref Bezugsblock
 * @param[out] out gemittelte Zeiger
 */
static void phasors_avg(const struct meter *m, uint32_t first, uint32_t ref,
			struct sig_cpx out[SIG_PH])
{
	memset(out, 0, SIG_PH * sizeof(out[0]));
	for (uint32_t b = first; b < first + PH_AVG; b++) {
		const struct sig_cpx *p = m->ph[b % MET_PH_HIST];

		for (uint32_t i = 0; i < SIG_PH; i++) {
			float a = m->theta * (float)(2u * i + 1u) * (float)(int32_t)(ref - b);
			float c = cosf(a), s = sinf(a);

			out[i].re += (p[i].re * c - p[i].im * s) / (float)PH_AVG;
			out[i].im += (p[i].re * s + p[i].im * c) / (float)PH_AVG;
		}
	}
}

/**
 * @brief Fingerabdruck eines Ereignisses aus dem Zeigerverlauf bilden.
 *
 * @param[in] m Zustand; der aktuelle Block steht schon in ph
 * @param[in] e Ereignis des Detektors
 * @param[out] s Fingerabdruck, valid = false, wenn die Zeiger davor fehlen
 */
static void ev_sig(const struct meter *m, const struct det_event *e, struct sig *s)
{
	struct sig_cpx pre[SIG_PH] = { 0 }, post[SIG_PH];
	uint32_t b0 = e->start / m->cfg.n_block, last = m->nblk - 1u;

	memset(s, 0, sizeof(*s));
	if (last < m->gap_blk + PH_AVG) {
		return;
	}
	phasors_avg(m, last + 1u - PH_AVG, last, post);
	if (e->i_pre_ma >= PRE_ZERO_MA) {
		/* ein Block Abstand zum Beginn, den der Detektor nur ungefähr kennt */
		if (b0 < m->gap_blk + PH_AVG + 1u || last - b0 + PH_AVG + 2u > MET_PH_HIST ||
		    m->th_age >= TH_AGE_MAX) {
			return;
		}
		phasors_avg(m, b0 - PH_AVG - 1u, last, pre);
	}
	sig_from_phasors(s, pre, post);
	s->dur_ms = e->dur_ms;
	if (s->valid && e->kind == NILM_EV_RISING) {
		float base = SQRT2_F * e->i_pre_ma, step = SQRT2_F * (e->i_post_ma - e->i_pre_ma);

		s->inrush = e->i_peak_ma > base && step > 0.0f ? (e->i_peak_ma - base) / step
							       : 0.0f;
	}
}

/**
 * @brief Rohdaten eines Ereignisses auf die Breite der Anzeige verdichten.
 *
 * @param[out] ev Ereignis
 * @param[in] slot Rohdatenfenster des Detektors
 */
static void ev_thumb(struct meter_ev *ev, const struct det_slot *slot)
{
	float scale, peak = 1.0f;
	uint32_t at;

	if (slot->n < MET_THUMB_W) {
		return;
	}
	for (uint32_t pass = 0; pass < 2u; pass++) {
		scale = 127.0f / peak;
		for (uint32_t col = 0; col < MET_THUMB_W; col++) {
			uint32_t a = col * slot->n / MET_THUMB_W, b = (col + 1u) * slot->n / MET_THUMB_W;
			float lo = 1e9f, hi = -1e9f;

			for (uint32_t i = a; i < b; i++) {
				const uint8_t *d = &slot->data[3u * i];
				uint32_t u = d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16;
				float v = (float)((int32_t)(u ^ 0x800000u) - 0x800000) *
					  (slot->lsb_na * 1e-6f);

				lo = fminf(lo, v);
				hi = fmaxf(hi, v);
			}
			if (pass == 0u) {
				peak = fmaxf(peak, fmaxf(-lo, hi));
			} else {
				ev->lo[col] = (int8_t)lrintf(lo * scale);
				ev->hi[col] = (int8_t)lrintf(hi * scale);
			}
		}
	}
	at = slot->ev.start - slot->first;
	ev->mark = (uint8_t)(at < slot->n ? at * MET_THUMB_W / slot->n : 0u);
	ev->has_thumb = true;
}

/**
 * @brief Zustand eines erkannten Geräts nachführen.
 *
 * @param[in,out] d Gerät
 * @param[in] on eingeschaltet
 * @param[in] now_s Betriebszeit in s
 */
static void dev_switch(struct sig_dev *d, bool on, uint32_t now_s)
{
	if (on) {
		d->count++;
		if (!d->on) {
			d->since_s = now_s;
		}
	} else if (d->on) {
		d->on_s += now_s - d->since_s;
	}
	d->on = on;
}

/**
 * @brief Ausklingenden Anlaufstrom dem Einschalten zuschlagen, statt ein "Aus" zu melden.
 *
 * Der Detektor hält einen Motoranlauf für beendet, sobald der Strom nur noch langsam fällt. Der Rest
 * bis zum Dauerstrom käme sonst als eigenes, falsches Ausschalten.
 *
 * @param[in,out] m Zustand
 * @param[in] e neues Ereignis
 * @return true, wenn es zum letzten Einschalten gehört und damit erledigt ist
 */
static bool absorb_tail(struct meter *m, const struct det_event *e)
{
	struct meter_ev *on = &m->ev[(m->ev_n - 1u) % MET_EV];

	if (m->ev_n == 0u || !on->rising || e->kind == NILM_EV_RISING || e->ch != on->ch ||
	    (int32_t)(e->start / m->cfg.n_block - m->rise_blk) > TAIL_BLK ||
	    e->i_pre_ma - e->i_post_ma > TAIL_FRACTION * (on->post_ma - on->pre_ma)) {
		return false;
	}
	on->post_ma = e->i_post_ma;
	return true;
}

/**
 * @brief Rückruf des Detektors: Ereignis ablegen, Fingerabdruck bilden, Gerät suchen.
 *
 * @param[in] user struct meter
 * @param[in] e Ereignis
 * @param[in,out] slot Rohdatenfenster oder NULL; wird freigegeben
 */
static void on_event(void *user, const struct det_event *e, struct det_slot *slot)
{
	struct meter *m = user;
	struct meter_ev *ev = &m->ev[m->ev_n % MET_EV];
	int dev;

	if (absorb_tail(m, e)) {
		if (slot != NULL) {
			slot->state = DET_SLOT_FREE;
		}
		return;
	}
	memset(ev, 0, sizeof(*ev));
	ev->seq = ++m->ev_n;
	ev->t_s = m->up_s;
	ev->rising = e->kind == NILM_EV_RISING;
	ev->pre_ma = e->i_pre_ma;
	ev->post_ma = e->i_post_ma;
	ev->peak_ma = e->i_peak_ma;
	ev->dur_ms = e->dur_ms;
	ev->ch = e->ch;
	if (ev->rising) {
		m->rise_blk = m->nblk;
	}
	ev_sig(m, e, &ev->sig);
	if (slot != NULL) {
		ev_thumb(ev, slot);
		slot->state = DET_SLOT_FREE;
	}
	dev = sig_match(m->dev, &ev->sig, ev->rising, &ev->match_pct);
	ev->dev = (int8_t)dev;
	if (dev >= 0) {
		ev->dev_name = m->dev[dev].name;
		dev_switch(&m->dev[dev], ev->rising, m->up_s);
	}
	if (m->trend_n > 0u) {
		m->trend_ev[(m->trend_n - 1u) % MET_TREND] = ev->rising ? 1u : 2u;
	}
	/* Kaum noch Strom: Es läuft nichts mehr, auch wenn ein Ausschalten übersehen wurde */
	if (e->i_post_ma < fmaxf(ALL_OFF_MA, 2.0f * m->null_ma[m->ch])) {
		for (uint32_t i = 0; i < SIG_DEVS; i++) {
			if (m->dev[i].on) {
				dev_switch(&m->dev[i], false, m->up_s);
			}
		}
	}
}

/**
 * @brief Rückruf des Detektors, jede Sekunde: Verlauf, Energie, Frequenzverlauf.
 *
 * @param[in] user struct meter
 * @param[in] t_us Zeit, unbenutzt
 * @param[in] ma 1-s-Effektivwerte
 */
static void on_rms_1s(void *user, uint64_t t_us, const float ma[DET_CH])
{
	struct meter *m = user;
	float i = qsub(ma[m->ch], m->null_ma[m->ch]);

	(void)t_us;
	m->trend[m->trend_n % MET_TREND] = i;
	m->trend_ev[m->trend_n % MET_TREND] = 0;
	m->trend_n++;
	m->vah += (double)(i * m->cfg.mains_v) / 1000.0 / 3600.0;
	m->f_hist[m->f_n % MET_FHIST] = m->freq_ok ? m->freq_hz : 0.0f;
	m->f_n++;
}

/* ------------------------------------------------------------ Start */

void meter_init(struct meter *m, const struct meter_cfg *cfg, uint8_t ch)
{
	const struct det_ops ops = { .event = on_event, .rms_1s = on_rms_1s, .user = m };
	const struct det_raster r = {
		.fdata_mhz = cfg->fdata_mhz,
		.n_half = (uint16_t)(cfg->n_block / 2u),
		.n_rms_1s = (uint16_t)((cfg->fdata_mhz + 500u) / 1000u),
		.filter_delay_us = cfg->filter_delay_us,
	};

	memset(m, 0, sizeof(*m));
	m->cfg = *cfg;
	m->ch = ch < MET_CH ? ch : 0u;
	for (uint32_t h = 0; h < MET_H; h++) {
		for (uint32_t n = 0; n < cfg->n_block; n++) {
			/* Rest bilden: der Winkel bleibt klein und damit genau */
			float a = 2.0f * PI_F * (float)((h + 1u) * n % cfg->n_block) /
				  (float)cfg->n_block;

			m->cs[h][n] = cosf(a);
			m->sn[h][n] = sinf(a);
		}
	}
	m->th_age = TH_AGE_MAX;
	det_params_default(&m->par, cfg->lsb_ma);
	m->par.raw_max_per_hour = UINT16_MAX; /* die Bilder bleiben im RAM, kein Verschleiß */
	for (uint32_t i = 0; i < MET_CH; i++) {
		m->par.ch[i].enabled = i == m->ch;
		m->par.ch[i].thr_rel = THR_REL;
	}
	det_core_init(&m->det, &r, &m->par, &ops);
	meter_minmax_reset(m);
}

/* ------------------------------------------------------------ Blöcke */

/**
 * @brief Harmonische und Netzfrequenz aus dem Block des Kanals rechnen.
 *
 * Die Frequenz folgt aus dem Phasenschritt der Grundschwingung von Block zu Block, über 1 s
 * summiert.
 *
 * @param[in,out] m Zustand
 * @param[in] v Abtastwerte des Kanals in LSB, ohne Mittelwert
 */
static void spectrum(struct meter *m, const float *v)
{
	struct sig_cpx *ph = m->ph[m->nblk % MET_PH_HIST];
	uint32_t n = m->cfg.n_block;
	float k = SQRT2_F / (float)n * m->cfg.lsb_ma, step, mag2;
	double re1 = 0.0, im1 = 0.0;
	bool seen = m->x1_re != 0.0 || m->x1_im != 0.0; /* es gibt einen Block davor */

	for (uint32_t h = 0; h < MET_H; h++) {
		float re = 0.0f, im = 0.0f;

		for (uint32_t i = 0; i < n; i++) {
			re += v[i] * m->cs[h][i];
			im -= v[i] * m->sn[h][i];
		}
		re *= k;
		im *= k;
		m->h_acc[h] += re * re + im * im;
		if (h == 0u) {
			re1 = re;
			im1 = im;
		}
		if (h % 2u == 0u && h / 2u < SIG_PH) {
			ph[h / 2u] = (struct sig_cpx){ re, im };
		}
	}
	mag2 = (float)(re1 * re1 + im1 * im1);
	step = atan2f((float)(im1 * m->x1_re - re1 * m->x1_im),
		      (float)(re1 * m->x1_re + im1 * m->x1_im));
	m->x1_re = re1;
	m->x1_im = im1;
	if (!seen || mag2 < MET_F_MIN_MA * MET_F_MIN_MA || fabsf(step) > F_STEP_MAX) {
		m->th_n = 0;
		m->th_acc = 0.0f;
		m->th_age = m->th_age < TH_AGE_MAX ? m->th_age + 1u : TH_AGE_MAX;
		m->freq_ok = m->th_age < TH_AGE_MAX;
		return;
	}
	m->th_acc += step;
	if (++m->th_n >= F_BLOCKS) {
		float th = m->th_acc / (float)F_BLOCKS;

		/* nach langer Pause zählt nur der neue Wert */
		m->theta = m->freq_ok ? m->theta + 0.4f * (th - m->theta) : th;
		m->freq_hz = (float)m->cfg.fdata_mhz * 1e-3f / (float)n *
			     (1.0f + m->theta / (2.0f * PI_F));
		m->freq_ok = true;
		m->th_age = 0;
		m->th_n = 0;
		m->th_acc = 0.0f;
	}
}

/**
 * @brief Wellenform über zwei Netzperioden ab dem steigenden Nulldurchgang ablegen.
 *
 * Ausgelöst wird auf die Grundschwingung; das steht auch bei stark verzerrtem Strom ruhig.
 *
 * @param[in,out] m Zustand; m->wave enthält die letzten drei Blöcke
 */
static void scope_take(struct meter *m)
{
	uint32_t n = m->cfg.n_block, b = m->nblk + 1u; /* ältester der drei Blöcke */
	float n0 = 0.0f, x1 = (float)m->x1_re, y1 = (float)m->x1_im;

	if (x1 * x1 + y1 * y1 > 1.0f) {
		/* x = A cos(w n + phi) steigt bei w n + phi = -pi/2 durch null */
		n0 = (-0.5f * PI_F - atan2f(y1, x1)) / (2.0f * PI_F);
		n0 = (n0 - floorf(n0)) * (float)n;
	}
	for (uint32_t i = 0; i < MET_SCOPE_W; i++) {
		float p = n0 + (float)(i * 2u * n) / (float)MET_SCOPE_W;
		uint32_t j = (uint32_t)p, q = j + 1u < 3u * n ? j + 1u : j;
		float f = p - (float)j;
		float a = m->wave[(b + j / n) % 3u][j % n], c = m->wave[(b + q / n) % 3u][q % n];

		m->live.scope[i] = (a + (c - a) * f) * m->cfg.lsb_ma;
	}
}

/**
 * @brief Fenster von 200 ms abschließen: alle Anzeigewerte neu setzen.
 *
 * @param[in,out] m Zustand
 */
static void window_done(struct meter *m)
{
	struct meter_live *l = &m->live;
	float lsb = m->cfg.lsb_ma, cnt = (float)(MET_WIN * m->cfg.n_block), sum = 0.0f, mean, raw;

	for (uint32_t i = 0; i < MET_CH; i++) {
		double me = m->w[i].sum / (double)cnt;
		double var = m->w[i].sq / (double)cnt - me * me;

		l->ch_ma[i] = var > 0.0 ? sqrtf((float)var) * lsb : 0.0f;
	}
	mean = (float)(m->w[m->ch].sum / (double)cnt);
	raw = l->ch_ma[m->ch];
	l->rms_ma = qsub(raw, m->null_ma[m->ch]);
	l->peak_ma = fmaxf(m->w_max - mean, mean - m->w_min) * lsb;
	l->clip = m->w_clip;
	l->cf = l->rms_ma > SHAPE_MIN_MA ? l->peak_ma / raw : 0.0f;
	for (uint32_t h = 0; h < MET_H; h++) {
		float p = m->h_acc[h] / (float)MET_WIN;

		l->h_ma[h] = sqrtf(p);
		sum += h > 0u ? p : 0.0f;
		m->h_acc[h] = 0.0f;
	}
	l->thd = l->rms_ma > SHAPE_MIN_MA && l->h_ma[0] > 0.0f ? sqrtf(sum) / l->h_ma[0] : 0.0f;
	l->min_ma = fminf(l->min_ma, l->rms_ma);
	l->max_ma = fmaxf(l->max_ma, l->rms_ma);
	m->avg_sq += l->rms_ma * l->rms_ma;
	if (++m->avg_n >= 5u) {
		l->avg_ma = sqrtf(m->avg_sq / 5.0f);
		m->avg_sq = 0.0f;
		m->avg_n = 0;
	}
	scope_take(m);
	m->live_seq++;
	memset(m->w, 0, sizeof(m->w));
	m->w_max = -1e9f;
	m->w_min = 1e9f;
	m->w_clip = false;
}

void meter_block(struct meter *m, const int32_t *x, const uint8_t *bad, uint64_t prev_us,
		 uint64_t cur_us)
{
	static const uint8_t good[MET_N_MAX];
	uint32_t n = m->cfg.n_block;
	float *wv = m->wave[m->nblk % 3u], mean = 0.0f;

	bad = bad != NULL ? bad : good;
	for (uint32_t i = 0; i < MET_CH; i++) {
		int64_t sum = 0;
		double sq = 0.0;
		int32_t v = 0;

		for (uint32_t k = 0; k < n; k++) {
			v = bad[k] ? v : x[k * MET_CH + i]; /* Ersatz: letzter guter Wert */
			sum += v;
			sq += (double)v * (double)v;
			if (i == m->ch) {
				wv[k] = (float)v;
				m->w_max = fmaxf(m->w_max, (float)v);
				m->w_min = fminf(m->w_min, (float)v);
				m->w_clip |= v > CLIP_LSB || v < -CLIP_LSB;
			}
		}
		m->w[i].sum += (double)sum;
		m->w[i].sq += sq;
		m->w[i].n++;
		if (i == m->ch) {
			mean = (float)sum / (float)n;
		}
	}
	for (uint32_t k = 0; k < n; k++) {
		wv[k] -= mean;
	}
	spectrum(m, wv);
	if (m->w[0].n >= MET_WIN) {
		window_done(m); /* nutzt m->nblk noch als Nummer dieses Blocks */
	}
	m->nblk++;
	det_core_block(&m->det, x, bad, prev_us, cur_us);
}

/**
 * @brief Alles neu beginnen, was über mehrere Blöcke mittelt.
 *
 * @param[in,out] m Zustand
 */
static void windows_reset(struct meter *m)
{
	memset(m->w, 0, sizeof(m->w));
	memset(m->h_acc, 0, sizeof(m->h_acc));
	m->w_max = -1e9f;
	m->w_min = 1e9f;
	m->w_clip = false;
	m->th_n = 0;
	m->th_acc = 0.0f;
	m->x1_re = 0.0;
	m->x1_im = 0.0;
	m->avg_sq = 0.0f;
	m->avg_n = 0;
	m->gap_blk = m->nblk;
}

void meter_gap(struct meter *m)
{
	det_core_gap(&m->det);
	windows_reset(m);
}

/* ------------------------------------------------------------ Bedienung */

void meter_ch_set(struct meter *m, uint8_t ch)
{
	if (ch >= MET_CH || ch == m->ch) {
		return;
	}
	meter_gap(m); /* schließt einen offenen Übergang noch mit dem alten Kanal ab */
	m->ch = ch;
	for (uint32_t i = 0; i < MET_CH; i++) {
		m->par.ch[i].enabled = i == ch;
		/* der Unterschied zwischen zwei Kanälen ist kein Schaltvorgang */
		m->det.ch[i].has_gap_level = false;
		m->det.ch[i].has_offset = false;
	}
	(void)det_core_params_set(&m->det, &m->par);
	m->freq_ok = false;
	m->th_age = TH_AGE_MAX;
	m->trend_n = 0;
	meter_minmax_reset(m);
}

uint8_t meter_ch_strongest(const struct meter *m)
{
	uint8_t best = 0;

	for (uint8_t i = 1; i < MET_CH; i++) {
		if (m->live.ch_ma[i] > m->live.ch_ma[best]) {
			best = i;
		}
	}
	return best;
}

int meter_null_toggle(struct meter *m)
{
	float raw = m->live.ch_ma[m->ch];

	if (m->null_ma[m->ch] > 0.0f) {
		m->null_ma[m->ch] = 0.0f;
		return 0;
	}
	if (raw > NULL_MAX_MA) {
		return -1;
	}
	m->null_ma[m->ch] = raw;
	meter_minmax_reset(m);
	return 1;
}

void meter_minmax_reset(struct meter *m)
{
	m->live.min_ma = 1e9f;
	m->live.max_ma = 0.0f;
}

void meter_energy_reset(struct meter *m)
{
	m->vah = 0.0;
	m->energy_s0 = m->up_s;
}

const struct meter_ev *meter_ev_get(const struct meter *m, uint32_t back)
{
	if (back >= m->ev_n || back >= MET_EV) {
		return NULL;
	}
	return &m->ev[(m->ev_n - 1u - back) % MET_EV];
}

int meter_learn(struct meter *m, uint32_t seq, uint8_t name)
{
	struct meter_ev *ev;
	int slot;

	if (seq == 0u || seq > m->ev_n || m->ev_n - seq >= MET_EV) {
		return -1;
	}
	ev = &m->ev[(seq - 1u) % MET_EV];
	slot = sig_learn(m->dev, &ev->sig, name);
	if (slot < 0) {
		return -1;
	}
	ev->dev = (int8_t)slot;
	ev->dev_name = name;
	ev->match_pct = 100;
	if (seq == m->ev_n) { /* nur das letzte Ereignis sagt etwas über den Zustand jetzt */
		dev_switch(&m->dev[slot], ev->rising, m->up_s);
	}
	return slot;
}

void meter_forget(struct meter *m, uint8_t slot)
{
	if (slot >= SIG_DEVS) {
		return;
	}
	memset(&m->dev[slot], 0, sizeof(m->dev[slot]));
	for (uint32_t i = 0; i < MET_EV; i++) {
		if (m->ev[i].dev == (int8_t)slot) {
			m->ev[i].dev = -1;
		}
	}
}
