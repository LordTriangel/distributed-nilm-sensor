/*
 * Ereigniserkennung, Rechenkern. Beschreibung in det_core.h; Verfahren und
 * Begründung der Konstanten in tools/detector/detector_ref.py.
 *
 * Zählweise: h = Halbschritt und k = Abtastwert, beide seit der letzten
 * Lücke (d->base); Zugriff auf die Ringe nur über rms_at(), raw_at().
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "acq_time.h"
#include "det_core.h"
#include "proto/nilm_proto.h"

#define SETTLE_N           5u     /* Halbschritte Ruhe, dann ist der Übergang zu Ende */
#define ARM_MAX            5u     /* höchstens so lange auf das Maximum der Differenz warten */
#define START_RUN          4u     /* Beginn: so viele Werte in Folge über der Schwelle ... */
#define SPIKE_FACTOR       3.0f   /* ... oder ein einzelner so weit darüber (Ladestromspitze) */
#define SIGMA_FACTOR       6.0f   /* Schwelle der Startsuche: Vielfaches der Rauschstreuung, */
#define STEP_FRACTION      0.2f   /* mindestens aber dieser Anteil der Sprunghöhe */
#define BACKTRACK_FRACTION 0.01f  /* dasselbe für das Zurückgehen bis zum Rauschen */
#define DISCARD_FACTOR     0.8f   /* bleibende Änderung unter 0,8 * Schwelle: verworfen */
#define OFFSET_TAU_S       30.0f  /* Zeitkonstante der Offset-Nachführung in s */
#define SLOW_N             100u   /* Abstand des langsamen Vergleichs in Halbschritten (1 s) */
#define SLOW_SETTLE_N      50u    /* Ruhe nach einem langsamen Übergang (0,5 s) */
#define FULL_SCALE         ((1 << 23) - 1)
#define SQRT2F             1.41421356f

/**
 * @brief Abtastwerte je Block (20 ms).
 *
 * @param[in] d Zustand des Rechenkerns
 * @return Anzahl
 */
static inline uint32_t n_block(const struct det_core *d)
{
	return 2u * d->r.n_half;
}

/**
 * @brief Länge des Rohdaten-Rings bei der aktuellen Datenrate (200 ms).
 *
 * @param[in] d Zustand des Rechenkerns
 * @return Anzahl der Abtastwerte
 */
static inline uint32_t ring_len(const struct det_core *d)
{
	return DET_RING_HALVES * d->r.n_half;
}

/**
 * @brief Abtastwert aus dem Rohdaten-Ring lesen.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] c Kanalzustand
 * @param[in] k Abtastwert seit der letzten Lücke; höchstens ring_len() zurück
 * @return Rohwert in LSB
 */
static inline int32_t raw_at(const struct det_core *d, const struct det_chan *c, uint32_t k)
{
	return c->ring[(d->base + k) % ring_len(d)];
}

/**
 * @brief Effektivwert eines Halbschritts lesen (gerechnet über 20 ms).
 *
 * @param[in] c Kanalzustand
 * @param[in] h Halbschritt seit der letzten Lücke; höchstens DET_HIST zurück
 * @return Effektivwert in mA
 */
static inline float rms_at(const struct det_chan *c, uint32_t h)
{
	return c->rms[h % DET_HIST];
}

/**
 * @brief Mittelwert über aufeinanderfolgende Effektivwerte bilden.
 *
 * @param[in] c Kanalzustand
 * @param[in] from erster Halbschritt
 * @param[in] n Anzahl der Halbschritte, mindestens 1
 * @return Mittelwert in mA
 */
static float rms_mean(const struct det_chan *c, uint32_t from, uint32_t n)
{
	float s = 0.0f;

	for (uint32_t i = 0; i < n; i++) {
		s += rms_at(c, from + i);
	}
	return s / (float)n;
}

/**
 * @brief Schwelle eines Kanals: der größere Wert aus absoluter und relativer Schwelle.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] a Pegel vorher in mA
 * @param[in] b Pegel nachher in mA
 * @return Schwelle in mA
 */
static float threshold(const struct det_core *d, uint32_t ch, float a, float b)
{
	return fmaxf(d->p.ch[ch].thr_abs_ma, d->p.ch[ch].thr_rel * fmaxf(a, b));
}

/**
 * @brief Einheitenzeit eines Abtastwerts aus den gespeicherten Blockankern rechnen.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] k Abtastwert seit der letzten Lücke; höchstens DET_ANCHORS Blöcke zurück
 * @return Zeit in us, Filterlaufzeit abgezogen
 */
static uint64_t time_of(const struct det_core *d, uint32_t k)
{
	uint32_t b = k / n_block(d);

	return acq_sample_time_us(d->anchor[b % DET_ANCHORS].prev_us,
				  d->anchor[b % DET_ANCHORS].cur_us, k % n_block(d), n_block(d),
				  d->r.filter_delay_us);
}

/* ------------------------------------------------------------ Rohdatenfenster */

/**
 * @brief Einen Abtastwert an ein Rohdatenfenster anhängen (int24, Little-Endian).
 *
 * Ist das Fenster danach voll, wechselt es nach DET_SLOT_FULL.
 *
 * @param[in,out] s Fenster im Zustand DET_SLOT_FILLING
 * @param[in] v Rohwert in LSB
 */
static void slot_put(struct det_slot *s, int32_t v)
{
	uint8_t *p = &s->data[3u * s->n++];

	p[0] = (uint8_t)((uint32_t)v & 0xFFu);
	p[1] = (uint8_t)(((uint32_t)v >> 8) & 0xFFu);
	p[2] = (uint8_t)(((uint32_t)v >> 16) & 0xFFu);
	if (s->n == s->n_target) {
		s->state = DET_SLOT_FULL;
	}
}

/**
 * @brief Rohdatenfenster zu einem Übergang öffnen und die Vorgeschichte aus dem Ring kopieren.
 *
 * Reicht der Ring nicht bis zum Beginn zurück (langsamer Übergang), fängt das Fenster beim ältesten
 * Wert an.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] k_start Abtastwert, an dem der Übergang beginnt
 * @param[in] k_end Abtastwert hinter dem letzten vorhandenen
 * @return Fenster; NULL, wenn Rohdaten aus sind, die Stundengrenze erreicht oder kein Platz frei
 *     ist
 */
static struct det_slot *slot_open(struct det_core *d, uint32_t ch, uint32_t k_start, uint32_t k_end)
{
	struct det_chan *c = &d->ch[ch];
	/* Stunde nach Abtastwerten: 3600 s ohne eigene Uhr im Rechenkern */
	uint32_t hour = d->total / ((uint32_t)d->r.n_rms_1s * 3600u);
	uint32_t oldest = k_end > ring_len(d) ? k_end - ring_len(d) : 0u;
	uint32_t first = k_start > d->p.raw_pre ? k_start - d->p.raw_pre : 0u;

	if (!d->p.ch[ch].raw_enabled || d->p.raw_max_per_hour == 0u) {
		return NULL;
	}
	if (hour != d->raw_hour) {
		d->raw_hour = hour;
		d->raw_in_hour = 0;
	}
	if (d->raw_in_hour >= d->p.raw_max_per_hour) {
		d->stats.quota++;
		return NULL;
	}
	if (first < oldest) {
		first = oldest;
	}
	for (uint32_t i = 0; i < DET_SLOTS; i++) {
		struct det_slot *s = &d->slots[i];

		if (s->state != DET_SLOT_FREE) {
			continue;
		}
		d->raw_in_hour++;
		s->ch = (uint8_t)ch;
		s->n = 0;
		/* langsamer Übergang: Beginn liegt vor dem Ring, dann ab dem ältesten Wert */
		s->n_target = first < k_start ? (uint16_t)(k_start - first + d->p.raw_post)
					      : (uint16_t)(d->p.raw_pre + d->p.raw_post);
		s->has_event = false;
		s->first = d->base + first;
		s->t_first_us = time_of(d, first);
		s->lsb_na = d->p.ch[ch].lsb_ma * 1e6f;
		s->state = DET_SLOT_FILLING;
		for (uint32_t k = first; k < k_end && s->state == DET_SLOT_FILLING; k++) {
			slot_put(s, raw_at(d, c, k));
		}
		return s;
	}
	d->stats.no_slot++;
	return NULL;
}

/**
 * @brief Event zählen und über den Rückruf abgeben.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ev fertiges Event
 * @param[in] s zugehöriges Rohdatenfenster oder NULL
 */
static void emit(struct det_core *d, const struct det_event *ev, struct det_slot *s)
{
	d->stats.events++;
	d->ops.event(d->ops.user, ev, s);
}

/**
 * @brief Volles Rohdatenfenster zusammen mit seinem Event abgeben.
 *
 * Ab hier gehört das Fenster dem Empfänger, bis er es auf DET_SLOT_FREE setzt.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in,out] s Fenster mit fertigem Event
 */
static void hand_over(struct det_core *d, struct det_slot *s)
{
	s->has_event = false;
	s->state = DET_SLOT_HANDED;
	s->ev.flags |= NILM_EVF_RAW;
	emit(d, &s->ev, s);
}

/**
 * @brief Neue Abtastwerte in die offenen Fenster des Kanals füllen, fertige mit Event abgeben.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] k_from erster neuer Abtastwert
 * @param[in] k_end Abtastwert hinter dem letzten neuen
 */
static void slots_feed(struct det_core *d, uint32_t ch, uint32_t k_from, uint32_t k_end)
{
	for (uint32_t i = 0; i < DET_SLOTS; i++) {
		struct det_slot *s = &d->slots[i];

		if (s->ch != ch || (s->state != DET_SLOT_FILLING && s->state != DET_SLOT_FULL)) {
			continue;
		}
		for (uint32_t k = k_from; k < k_end && s->state == DET_SLOT_FILLING; k++) {
			slot_put(s, raw_at(d, &d->ch[ch], k));
		}
		if (s->state == DET_SLOT_FULL && s->has_event) {
			hand_over(d, s);
		}
	}
}

/* ------------------------------------------------------------ Übergang */

/**
 * @brief Während eines Übergangs Spitzenwert, Übersteuerung und CRC-Fehler verfolgen.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] k_from erster Abtastwert
 * @param[in] k_end Abtastwert hinter dem letzten
 */
static void track(struct det_core *d, uint32_t ch, uint32_t k_from, uint32_t k_end)
{
	struct det_chan *c = &d->ch[ch];
	float peak = 0.0f;

	if (k_end > ring_len(d) && k_from < k_end - ring_len(d)) {
		k_from = k_end - ring_len(d);
	}
	for (uint32_t k = k_from; k < k_end; k++) {
		int32_t v = raw_at(d, c, k);

		peak = fmaxf(peak, fabsf((float)v - c->offset));
		if (v >= FULL_SCALE || v <= -FULL_SCALE) {
			c->flags |= NILM_EVF_OVERRANGE;
		}
		if (d->bad[(d->base + k) % ring_len(d)]) {
			c->flags |= NILM_EVF_CRC;
		}
	}
	c->i_peak = fmaxf(c->i_peak, peak * d->p.ch[ch].lsb_ma);
}

/**
 * @brief Übergang abschließen: Endpegel bestimmen, Event bilden oder als zu klein verwerfen.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 * @param[in] flags zusätzliche Flags NILM_EVF_*
 * @param[in] timeout true = ohne Beruhigung beendet, die Dauer ist dann unbekannt (DET_DUR_TIMEOUT)
 */
static void finish(struct det_core *d, uint32_t ch, uint32_t h, uint8_t flags, bool timeout)
{
	struct det_chan *c = &d->ch[ch];
	uint32_t n = c->slow ? SLOW_SETTLE_N : SETTLE_N;
	/* Eine Lücke kann den Übergang beenden, bevor SETTLE_N Werte da sind */
	uint32_t m = h + 1u < SETTLE_N ? h + 1u : SETTLE_N;
	float i_post = rms_mean(c, h + 1u - m, m);
	struct det_slot *s = c->slot;
	struct det_event ev;

	c->trans = false;
	c->slot = NULL;
	/*
	 * Die Ruhewerte, die den Übergang beendet haben, sind schon Vorgeschichte für den nächsten
	 * Vergleich. Nach einer Zeitüberschreitung war nichts ruhig: von vorn beginnen.
	 */
	c->quiet_from = timeout ? h + 1u : h + 1u - n;
	if (fabsf(i_post - c->i_pre) < DISCARD_FACTOR * threshold(d, ch, c->i_pre, i_post)) {
		d->stats.discarded++;
		if (s != NULL) {
			s->state = DET_SLOT_FREE;
		}
		return;
	}
	ev.start = d->base + c->start_k;
	ev.t_start_us = c->t_start_us;
	ev.dur_ms = DET_DUR_TIMEOUT;
	if (!timeout) {
		/*
		 * Ruhig waren die Effektivwerte h - n + 1 bis h. Jeder reicht 20 ms zurück, der
		 * erste beginnt also mit dem Halbschritt h - n: dort endet der Übergang.
		 */
		uint32_t end = (h - n) * d->r.n_half;
		uint64_t len = end > c->start_k ? end - c->start_k : 0u;

		ev.dur_ms = (uint16_t)((len * 1000000u + d->r.fdata_mhz / 2u) / d->r.fdata_mhz);
	}
	ev.ch = (uint8_t)ch;
	ev.kind = i_post > c->i_pre ? NILM_EV_RISING : NILM_EV_FALLING;
	ev.flags = c->flags | flags;
	ev.i_pre_ma = c->i_pre;
	ev.i_post_ma = i_post;
	ev.i_os_ma = fmaxf(c->i_os, i_post);
	ev.i_peak_ma = c->i_peak;
	if (s == NULL) {
		emit(d, &ev, NULL);
		return;
	}
	/* Endet der Übergang vor dem Fenster, gibt slots_feed() später beides zusammen ab */
	s->ev = ev;
	s->has_event = true;
	if (s->state == DET_SLOT_FULL) {
		hand_over(d, s);
	}
}

/**
 * @brief Pegelvergleich (DSC) am Halbschritt h: Mittel der letzten w Werte gegen w Werte vor der
 *     Lücke g.
 *
 *     h - span            h + 1 - w     h
 *        |-- w: vorher --|- g -|-- w: nachher --|        span = 2 * w + g - 1
 *
 * Die Lücke hält den Einschaltstoß aus beiden Mitteln heraus: Bei einem Sprung ist die Differenz am
 * größten, wenn er genau in die Lücke fällt.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 * @param[out] diff Differenz nachher minus vorher in mA
 * @param[out] pre Pegel vorher in mA
 * @param[out] thr Schwelle für diese Pegel in mA
 * @return false ohne vollständige ruhige Vorgeschichte; dann sind die Ausgaben nicht gesetzt
 */
static bool dsc(const struct det_core *d, uint32_t ch, uint32_t h, float *diff, float *pre, float *thr)
{
	const struct det_chan *c = &d->ch[ch];
	uint32_t w = d->p.w, span = 2u * w + d->p.g - 1u;
	float post;

	if (h < span || h - span < c->quiet_from) {
		return false;
	}
	*pre = rms_mean(c, h - span, w);
	post = rms_mean(c, h + 1u - w, w);
	*diff = post - *pre;
	*thr = threshold(d, ch, *pre, post);
	return true;
}

/**
 * @brief Einen Halbschritt eines laufenden Übergangs auswerten.
 *
 * Schließt ihn ab, wenn der Strom zur Ruhe gekommen ist oder max_trans_ms erreicht ist.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 */
static void transition(struct det_core *d, uint32_t ch, uint32_t h)
{
	struct det_chan *c = &d->ch[ch];
	uint32_t n = c->slow ? SLOW_SETTLE_N : SETTLE_N;
	float diff, pre, thr;

	c->i_os = fmaxf(c->i_os, rms_at(c, h));
	/*
	 * Zweiter Schaltvorgang im selben Übergang: Der Vergleich war schon wieder unter der
	 * Schwelle und überschreitet sie erneut in dieselbe Richtung. begin() setzt above, damit
	 * die auslösende Flanke selbst nicht zählt.
	 */
	if (dsc(d, ch, h, &diff, &pre, &thr)) {
		bool above = fabsf(diff) > thr && (diff > 0.0f) == (c->best > 0.0f);

		if (above && !c->above) {
			c->flags |= NILM_EVF_MERGED;
		}
		c->above = above;
	}
	/* Das Ruhefenster muss ganz hinter dem Beginn liegen, sonst zählte der alte Pegel mit */
	if (h > n + c->start_h) {
		float lo = rms_at(c, h), hi = lo;

		for (uint32_t i = 1; i < n; i++) {
			lo = fminf(lo, rms_at(c, h - i));
			hi = fmaxf(hi, rms_at(c, h - i));
		}
		if (hi - lo < fmaxf(d->p.rest_ma, d->p.rest_rel * rms_mean(c, h + 1u - n, n))) {
			finish(d, ch, h, 0, false);
			return;
		}
	}
	if ((uint64_t)(h - c->trig_h) * d->r.n_half * 1000000u >=
	    (uint64_t)d->p.max_trans_ms * d->r.fdata_mhz) {
		finish(d, ch, h, NILM_EVF_TIMEOUT, true);
	}
}

/* ------------------------------------------------------------ Auslösung */

/**
 * @brief Genauen Beginn im Differenzsignal zur Vorperiode suchen (Plan 4.5 Punkt 5).
 *
 * e[k] = x[k] - x[k - Periode] hebt jede gleichbleibende Last auf; übrig bleiben Rauschen und die
 * neue Last. Vor lo muss noch eine ruhige Periode im Ring liegen, aus ihr kommt die Streuung.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] c Kanalzustand; best ist die erkannte Stufe
 * @param[in] lsb Primärstrom je LSB in mA
 * @param[in] lo erster Abtastwert des Suchbereichs
 * @param[in] hi Abtastwert hinter dem Suchbereich
 * @param[out] k_start gefundener Beginn
 * @return true, wenn der Beginn gefunden wurde
 */
static bool find_start(const struct det_core *d, const struct det_chan *c, float lsb,
		       uint32_t lo, uint32_t hi, uint32_t *k_start)
{
	uint32_t per = n_block(d), run = 0;
	float step = fabsf(c->best) * SQRT2F;
	float sq = 0.0f, sigma, low, thr;

#define E_AT(k) (fabsf((float)(raw_at(d, c, (k)) - raw_at(d, c, (k) - per))) * lsb)
	/*
	 * Streuung an Ort und Stelle schätzen, nicht als feste Konstante: Weicht die Netzfrequenz
	 * von 50 Hz ab, lässt eine große Grundlast in e einen Rest, der wie Rauschen wirkt.
	 */
	for (uint32_t k = lo - per; k < lo; k++) {
		float e = E_AT(k);

		sq += e * e;
	}
	sigma = sqrtf(sq / (float)per);
	low = fmaxf(SIGMA_FACTOR * sigma, BACKTRACK_FRACTION * step);
	thr = fmaxf(SIGMA_FACTOR * sigma, STEP_FRACTION * step);
	for (uint32_t k = lo; k < hi; k++) {
		float e = E_AT(k);

		run = e > thr ? run + 1u : 0u;
		if (run == START_RUN || e > SPIKE_FACTOR * thr) {
			uint32_t i = k - (run - 1u), j = i;

			/*
			 * Der Strom beginnt oft nahe null und erreicht die Schwelle erst später:
			 * zurückgehen, solange e über dem Rauschen liegt. Kurze Unterbrechungen
			 * (Nulldurchgänge) bis 1/8 Halbschritt werden übersprungen.
			 */
			while (j > lo && i - j <= d->r.n_half / 8u) {
				j--;
				if (E_AT(j) > low) {
					i = j;
				}
			}
			*k_start = i;
			return true;
		}
	}
#undef E_AT
	return false;
}

/**
 * @brief Übergang eröffnen: Startzeit festhalten, Messwerte nachholen, Rohdatenfenster öffnen.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 * @param[in] first_h erster Halbschritt, dessen Effektivwert zum Übergang zählt
 */
static void begin(struct det_core *d, uint32_t ch, uint32_t h, uint32_t first_h)
{
	struct det_chan *c = &d->ch[ch];
	uint32_t k_end = (h + 1u) * d->r.n_half;

	c->armed = false;
	c->trans = true;
	c->trig_h = h;
	c->t_start_us = time_of(d, c->start_k); /* die Anker reichen nur gut 1 s zurück */
	c->above = true;
	c->i_peak = 0.0f;
	c->i_os = 0.0f;
	for (uint32_t i = first_h; i <= h; i++) {
		c->i_os = fmaxf(c->i_os, rms_at(c, i));
	}
	/* Die Werte zwischen Beginn und Auslösung sind schon vorbei: aus dem Ring nachholen */
	track(d, ch, c->start_k, k_end);
	c->slot = slot_open(d, ch, c->start_k, k_end);
	transition(d, ch, h);
}

/**
 * @brief Schnelle Auslösung: Beginn suchen und den Übergang eröffnen.
 *
 * Ohne genauen Beginn gilt der Halbschritt der Auslösung, das Event trägt dann
 * NILM_EVF_TIME_COARSE.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 */
static void trigger(struct det_core *d, uint32_t ch, uint32_t h)
{
	struct det_chan *c = &d->ch[ch];
	/*
	 * Weiter zurück liegt nur das Fenster "vorher" des Vergleichs, und das gilt als ruhig.
	 * Mit w + g <= 8, ARM_MAX und der Periode für die Streuung braucht die Suche höchstens 16
	 * der 20 Halbschritte im Ring (det_params_ok(), DET_RING_HALVES).
	 */
	uint32_t lo = (c->arm_h - d->p.w - d->p.g) * d->r.n_half;

	c->slow = false;
	c->flags = 0;
	if (!find_start(d, c, d->p.ch[ch].lsb_ma, lo, (h + 1u) * d->r.n_half, &c->start_k)) {
		c->start_k = c->arm_h * d->r.n_half;
		c->flags = NILM_EVF_TIME_COARSE;
	}
	c->start_h = c->start_k / d->r.n_half;
	/* rms[start_h] enthält noch 10 ms von vorher, deshalb zählt erst der nächste zu i_os */
	begin(d, ch, h, c->start_h + 1u < h ? c->start_h + 1u : h);
}

/**
 * @brief Langsamer Vergleich über 1 s für Sanftanläufe, die der DSC nicht sieht.
 *
 * Der DSC vergleicht nur über w + g Halbschritte (50 ms). Steigt der Strom langsamer als eine
 * Schwelle in dieser Zeit, bliebe das Einschalten unsichtbar und nur das Ausschalten käme an.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 */
static void slow_check(struct det_core *d, uint32_t ch, uint32_t h)
{
	struct det_chan *c = &d->ch[ch];
	uint32_t w = d->p.w, k = h, run = 0, lo;
	float pre, now, thr;

	if (h + 1u < SLOW_N + w || h + 1u - SLOW_N - w < c->quiet_from) {
		return;
	}
	lo = h + 1u - SLOW_N - w;
	pre = rms_mean(c, lo, w);
	now = rms_mean(c, h + 1u - w, w);
	thr = threshold(d, ch, pre, now);
	if (fabsf(now - pre) <= thr) {
		return;
	}
	/*
	 * Beginn grob auf 10 ms: erste w Werte in Folge, die um ein Viertel der Schwelle vom alten
	 * Pegel abweichen. Bei voller Schwelle läge er bei einer flachen Rampe viel zu spät.
	 */
	for (uint32_t i = lo + w; i <= h; i++) {
		run = fabsf(rms_at(c, i) - pre) > thr / 4.0f ? run + 1u : 0u;
		if (run == w) {
			k = i + 1u - w;
			break;
		}
	}
	c->slow = true;
	c->i_pre = pre;
	c->best = now - pre;
	c->flags = NILM_EVF_TIME_COARSE;
	c->start_h = k;
	c->start_k = k * d->r.n_half;
	begin(d, ch, h, k);
}

/**
 * @brief Pegel vor und nach einer Lücke vergleichen: Schalten in der Lücke bleibt nicht verborgen.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 */
static void after_gap(struct det_core *d, uint32_t ch, uint32_t h)
{
	struct det_chan *c = &d->ch[ch];
	float before = c->gap_level, now = rms_mean(c, h + 1u - d->p.w, d->p.w);

	c->has_gap_level = false;
	if (fabsf(now - before) > threshold(d, ch, before, now)) {
		struct det_event ev = {
			.t_start_us = d->gap_t_us,
			.start = d->gap_start,
			.ch = (uint8_t)ch,
			.kind = now > before ? NILM_EV_RISING : NILM_EV_FALLING,
			.flags = NILM_EVF_GAP | NILM_EVF_TIME_COARSE,
			.i_pre_ma = before,
			.i_post_ma = now,
			.i_os_ma = fmaxf(before, now),
		};

		emit(d, &ev, NULL);
	}
}

/**
 * @brief Einen Halbschritt ohne laufenden Übergang auswerten: Auslösung suchen und bestätigen.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] h Halbschritt (10 ms) seit der letzten Lücke
 */
static void idle(struct det_core *d, uint32_t ch, uint32_t h)
{
	struct det_chan *c = &d->ch[ch];
	float diff, pre, thr;

	if (h < (uint32_t)d->p.w + d->p.g + SETTLE_N) {
		return; /* Ring reicht noch nicht für die Startsuche */
	}
	if (c->has_gap_level) {
		after_gap(d, ch, h); /* einmal je Lücke, sobald ein ruhiger Pegel vorliegt */
	}
	if (!dsc(d, ch, h, &diff, &pre, &thr)) {
		return;
	}
	if (!c->armed) {
		if (fabsf(diff) > thr) {
			c->armed = true;
			c->arm_h = h;
			c->i_pre = pre;
			c->best = diff;
		} else {
			slow_check(d, ch, h);
		}
		return;
	}
	/*
	 * Erst auslösen, wenn die Differenz nicht mehr wächst: Dann liegt der Sprung in der Lücke
	 * zwischen den Fenstern und best ist die volle Stufe, die find_start() als Maß braucht.
	 * Eine lange Rampe hat kein Maximum, deshalb die Grenze ARM_MAX.
	 */
	if (fabsf(diff) > fabsf(c->best) && h - c->arm_h < ARM_MAX) {
		c->best = diff;
		return;
	}
	trigger(d, ch, h);
}

/* ------------------------------------------------------------ Schnittstelle */
void det_params_default(struct det_params *p, float lsb_ma)
{
	memset(p, 0, sizeof(*p));
	p->w = DET_W_DEFAULT;
	p->g = DET_G_DEFAULT;
	p->rest_ma = DET_REST_MA_DEFAULT;
	p->rest_rel = DET_REST_REL_DEFAULT;
	p->max_trans_ms = DET_MAX_TRANS_DEFAULT;
	p->raw_pre = 160;
	p->raw_post = 800;
	p->raw_max_per_hour = 200;
	for (uint32_t i = 0; i < DET_CH; i++) {
		p->ch[i].enabled = true;
		p->ch[i].raw_enabled = true;
		p->ch[i].lsb_ma = lsb_ma;
		p->ch[i].thr_abs_ma = DET_THR_ABS_MA_DEFAULT;
		p->ch[i].thr_rel = DET_THR_REL_DEFAULT;
	}
}

bool det_params_ok(const struct det_params *p)
{
	return p->w >= 1u && p->w <= 6u && p->g <= 6u && p->w + p->g <= 8u &&
	       p->max_trans_ms >= 100u && p->raw_post >= 1u &&
	       (uint32_t)p->raw_pre + p->raw_post <= DET_RAW_MAX;
}

/**
 * @brief Nach Start oder Lücke neu aufsetzen; Offset, Pegel vor der Lücke und Zähler bleiben.
 *
 * @param[in,out] d Zustand des Rechenkerns
 */
static void restart(struct det_core *d)
{
	/* Ab hier beginnen h und k bei 0; die Ringe laufen über d->total weiter */
	d->base = d->total;
	d->n1s = 0;
	for (uint32_t i = 0; i < DET_CH; i++) {
		struct det_chan *c = &d->ch[i];

		c->sq1s = 0.0f;
		c->quiet_from = 1; /* rms[0] hat nur 10 ms statt 20 ms, er zählt nicht mit */
		c->armed = false;
		c->trans = false;
		c->slot = NULL;
	}
}

void det_core_init(struct det_core *d, const struct det_raster *r, const struct det_params *p,
		   const struct det_ops *ops)
{
	memset(d, 0, sizeof(*d));
	d->r = *r;
	d->p = *p;
	d->ops = *ops;
	restart(d);
}

void det_core_offset_set(struct det_core *d, uint32_t ch, float lsb)
{
	d->ch[ch].offset = lsb;
	d->ch[ch].has_offset = true;
}

float det_core_offset_get(const struct det_core *d, uint32_t ch)
{
	return d->ch[ch].offset;
}

bool det_core_params_set(struct det_core *d, const struct det_params *p)
{
	if (!det_params_ok(p)) {
		return false;
	}
	d->p = *p;
	return true;
}

/**
 * @brief Vollständige Halbschritte seit der letzten Lücke zählen.
 *
 * @param[in] d Zustand des Rechenkerns
 * @return Anzahl
 */
static uint32_t halves(const struct det_core *d)
{
	return (d->total - d->base) / d->r.n_half;
}

void det_core_gap(struct det_core *d)
{
	uint32_t n = halves(d);

	d->stats.gaps++;
	if (n == 0u) {
		return;
	}
	for (uint32_t i = 0; i < DET_CH; i++) {
		struct det_chan *c = &d->ch[i];

		if (!d->p.ch[i].enabled) {
			continue;
		}
		if (c->trans) {
			finish(d, i, n - 1u, NILM_EVF_GAP | NILM_EVF_TIMEOUT, true);
		}
		if (!c->has_gap_level && n > d->p.w) {
			c->gap_level = rms_mean(c, n - d->p.w, d->p.w);
			c->has_gap_level = true;
			d->gap_start = d->total;
			d->gap_t_us = time_of(d, d->total - d->base - 1u);
		}
	}
	/* offene Fenster kürzen: hinter der Lücke gehören die Werte nicht mehr dazu */
	for (uint32_t i = 0; i < DET_SLOTS; i++) {
		struct det_slot *s = &d->slots[i];

		if (s->state == DET_SLOT_FILLING && s->has_event) {
			s->n_target = s->n;
			hand_over(d, s);
		}
	}
	restart(d);
}

/**
 * @brief Einen Halbschritt eines Kanals rechnen: Effektivwert, 1-s-Summe, Erkennung.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] k0 erster Abtastwert des Halbschritts seit der letzten Lücke
 * @param[in,out] sec 1-s-Effektivwerte in mA; der Kanal wird gesetzt, wenn die Sekunde hier endet
 */
static void half_step(struct det_core *d, uint32_t ch, uint32_t k0, float *sec)
{
	struct det_chan *c = &d->ch[ch];
	uint32_t nh = d->r.n_half, h = k0 / nh;
	uint32_t to_sec = d->r.n_rms_1s - d->n1s;
	float lsb = d->p.ch[ch].lsb_ma, sum = 0.0f, head = 0.0f, msq;

	for (uint32_t i = 0; i < nh; i++) {
		float v = ((float)raw_at(d, c, k0 + i) - c->offset) * lsb;

		sum += v * v;
		if (i + 1u == to_sec) { /* die Sekunde endet in diesem Halbschritt */
			head = sum;
			sec[ch] = sqrtf((c->sq1s + head) / (float)d->r.n_rms_1s);
			c->sq1s = 0.0f;
		}
	}
	c->sq1s += sum - head;
	/*
	 * Zwei Halbschritte zusammen sind eine Netzperiode. Über 10 ms allein hinge der Wert bei
	 * unsymmetrischem Strom (Einweggleichrichtung) davon ab, welche Halbwelle gerade drin ist.
	 */
	msq = sum / (float)nh;
	c->rms[h % DET_HIST] = sqrtf(h ? (msq + c->msq_prev) * 0.5f : msq);
	c->msq_prev = msq;
	if (c->trans) {
		track(d, ch, k0, k0 + nh);
		transition(d, ch, h);
	} else {
		idle(d, ch, h);
	}
}

void det_core_block(struct det_core *d, const int32_t *x, const uint8_t *bad,
		    uint64_t prev_us, uint64_t cur_us)
{
	uint32_t nb = n_block(d), nh = d->r.n_half, len = ring_len(d);
	uint32_t k_block = d->total - d->base;
	float mean[DET_CH];

	d->anchor[(k_block / nb) % DET_ANCHORS].prev_us = prev_us;
	d->anchor[(k_block / nb) % DET_ANCHORS].cur_us = cur_us;

	for (uint32_t ch = 0; ch < DET_CH; ch++) {
		struct det_chan *c = &d->ch[ch];
		int64_t sum = 0;

		if (!d->p.ch[ch].enabled) {
			continue;
		}
		for (uint32_t i = 0; i < nb; i++) {
			int32_t v = x[i * DET_CH + ch];

			if (bad[i]) { /* Ersatzwert: gleiche Stelle der vorigen Periode */
				v = k_block >= nb ? raw_at(d, c, k_block + i - nb)
						  : (int32_t)lrintf(c->offset);
			}
			c->ring[(d->total + i) % len] = v;
			sum += v;
		}
		mean[ch] = (float)sum / (float)nb;
		if (!c->has_offset) {
			c->offset = mean[ch];
			c->has_offset = true;
		}
	}
	for (uint32_t i = 0; i < nb; i++) {
		d->bad[(d->total + i) % len] = bad[i];
		d->stats.bad_frames += bad[i] ? 1u : 0u;
	}
	for (uint32_t half = 0; half < 2u; half++) {
		uint32_t k0 = k_block + half * nh;
		uint32_t to_sec = d->r.n_rms_1s - d->n1s;
		float sec[DET_CH] = { 0 };

		for (uint32_t ch = 0; ch < DET_CH; ch++) {
			if (d->p.ch[ch].enabled) {
				/* zuerst: slot_open() kopiert den laufenden Halbschritt selbst */
				slots_feed(d, ch, k0, k0 + nh);
				half_step(d, ch, k0, sec);
			}
		}
		d->total += nh;
		d->n1s += nh;
		if (to_sec <= nh) {
			/* n_rms_1s ist nicht immer ein Vielfaches von nh: Rest zur neuen Sekunde */
			d->n1s = nh - to_sec;
			d->ops.rms_1s(d->ops.user, time_of(d, k0 + to_sec - 1u), sec);
		}
	}
	/*
	 * Offset nur in Ruhe nachführen: Beim Einschalten von Trafos und Motoren fließt kurz ein
	 * abklingender Gleichanteil, der nichts mit dem Offset des ADC zu tun hat.
	 */
	for (uint32_t ch = 0; ch < DET_CH; ch++) {
		struct det_chan *c = &d->ch[ch];

		if (d->p.ch[ch].enabled && !c->trans && !c->armed) {
			c->offset += (mean[ch] - c->offset) *
				     ((float)nb * 1000.0f / ((float)d->r.fdata_mhz * OFFSET_TAU_S));
		}
	}
}

float det_core_rms_ma(const struct det_core *d, uint32_t ch)
{
	uint32_t n = halves(d);

	return n ? rms_at(&d->ch[ch], n - 1u) : 0.0f;
}
