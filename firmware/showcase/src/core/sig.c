/*
 * Umsetzung zu sig.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "sig.h"

#define AMP_MIN_MA 15.0f /* darunter überwiegen Rauschen und Netzbrumm */
#define AMP_TOL    0.25f /* ln-Abstand der Stromstärke mit Ähnlichkeit 1/e */
#define SHAPE_TOL  0.30f /* Abstand der Kurvenform mit Ähnlichkeit 1/e */
#define PHI_TOL    0.20f /* Winkelfehler der Grundschwingung in rad mit Ähnlichkeit 1/e */
#define PHI_STEP   0.03f /* Suchraster dazu, PHI_N Schritte in jede Richtung */
#define PHI_N      8
#define LAMP_MAX_MS 250u

enum { N_KETTLE, N_HAIR, N_COFFEE, N_TOASTER, N_STOVE, N_FANHEAT, N_IRON, N_VACUUM, N_FRIDGE,
       N_DRILL, N_FAN, N_LED, N_BULB, N_LAPTOP, N_MONITOR, N_CHARGER, N_WASHER, N_A, N_B, N_C };

static const char *const names[] = {
	"Wasserkocher", "Föhn",      "Kaffeemasch.", "Toaster",   "Herdplatte",
	"Heizlüfter",   "Bügeleisen", "Staubsauger",  "Kühlschrank", "Bohrmaschine",
	"Ventilator",   "LED-Lampe", "Glühlampe",    "Laptop",    "Monitor",
	"Ladegerät",    "Waschmasch.", "Gerät A",    "Gerät B",   "Gerät C",
};
_Static_assert(sizeof(names) / sizeof(names[0]) == SIG_NAMES, "Namensliste");
_Static_assert(N_C + 1 == SIG_NAMES, "Namensliste");

void sig_from_phasors(struct sig *s, const struct sig_cpx pre[SIG_PH],
		      const struct sig_cpx post[SIG_PH])
{
	float re = post[0].re - pre[0].re, im = post[0].im - pre[0].im;
	float amp = sqrtf(re * re + im * im), sum = 0.0f;
	float cr, ci, sr, si;

	memset(s, 0, sizeof(*s));
	s->amp_ma = amp;
	if (amp < AMP_MIN_MA) {
		return;
	}
	/* e^(-j h phi) für h = 3, 5 ...: mit e^(-j 2 phi) weiterdrehen */
	cr = re / amp;
	ci = -im / amp;
	sr = cr * cr - ci * ci;
	si = 2.0f * cr * ci;
	for (uint32_t i = 0; i < SIG_H; i++) {
		float t = cr * sr - ci * si;
		float dr = post[i + 1u].re - pre[i + 1u].re, di = post[i + 1u].im - pre[i + 1u].im;

		ci = cr * si + ci * sr;
		cr = t;
		s->r[i].re = (dr * cr - di * ci) / amp;
		s->r[i].im = (dr * ci + di * cr) / amp;
		sum += s->r[i].re * s->r[i].re + s->r[i].im * s->r[i].im;
	}
	s->thd = sqrtf(sum);
	s->valid = true;
}

enum sig_class sig_classify(const struct sig *s)
{
	if (!s->valid) {
		return SIG_UNKNOWN;
	}
	if (s->thd > 0.5f) {
		return SIG_SMPS;
	}
	if (s->thd < 0.10f) {
		if (s->inrush > 5.0f && s->amp_ma < 1500.0f && s->dur_ms < LAMP_MAX_MS) {
			return SIG_LAMP; /* der kalte Glühfaden ist schnell warm, ein Motor braucht länger */
		}
		return s->inrush > 2.0f ? SIG_MOTOR : SIG_HEATER;
	}
	return s->inrush > 1.8f ? SIG_MOTOR : SIG_MIXED;
}

const char *sig_class_str(enum sig_class c)
{
	static const char *const n[] = { "unbekannt",  "Heizgerät", "Glühlampe",
					 "Motor",      "Netzteil",  "gemischte Last" };

	return (uint32_t)c < sizeof(n) / sizeof(n[0]) ? n[c] : "?";
}

/**
 * @brief Quadratischer Abstand zweier Kurvenformen, wenn b um einen Winkel versetzt gemessen wurde.
 *
 * @param[in] a Fingerabdruck
 * @param[in] b Fingerabdruck
 * @param[in] phi Winkelfehler der Grundschwingung in rad
 * @return Summe der quadrierten Abstände über alle Oberschwingungen
 */
static float shape_dist(const struct sig *a, const struct sig *b, float phi)
{
	float d = 0.0f;

	for (uint32_t i = 0; i < SIG_H; i++) {
		float w = (float)(2u * i + 3u) * phi, c = cosf(w), s = sinf(w);
		float re = a->r[i].re - (b->r[i].re * c - b->r[i].im * s);
		float im = a->r[i].im - (b->r[i].re * s + b->r[i].im * c);

		d += re * re + im * im;
	}
	return d;
}

uint8_t sig_similarity(const struct sig *a, const struct sig *b)
{
	float da, tol, best = 1e9f;

	if (!a->valid || !b->valid) {
		return 0;
	}
	da = logf(a->amp_ma / b->amp_ma) / AMP_TOL;
	/*
	 * Läuft schon ein großer Verbraucher, dreht dessen Rest den kleinen Differenzzeiger etwas.
	 * Der Fehler geht mit der Ordnung vervielfacht in jede Oberschwingung ein, deshalb wird er
	 * hier gesucht und nur für sich bewertet. Bei Netzteilen sind die Oberschwingungen so groß
	 * wie die Grundschwingung, die erlaubte Abweichung wächst dann mit.
	 */
	tol = SHAPE_TOL * fmaxf(1.0f, fminf(a->thd, b->thd));
	for (int k = -PHI_N; k <= PHI_N; k++) {
		float phi = (float)k * PHI_STEP, e = phi / PHI_TOL;

		best = fminf(best, shape_dist(a, b, phi) / (tol * tol) + e * e);
	}
	return (uint8_t)lrintf(100.0f * expf(-da * da - best));
}

int sig_match(const struct sig_dev dev[SIG_DEVS], const struct sig *s, bool rising, uint8_t *pct)
{
	int best = -1;
	float best_rank = 0.0f;

	*pct = 0;
	for (uint32_t i = 0; i < SIG_DEVS; i++) {
		uint8_t p = dev[i].used ? sig_similarity(&dev[i].s, s) : 0u;
		float rank = (float)p * (dev[i].on == rising ? 0.7f : 1.0f);

		if (p >= SIG_MATCH_MIN && rank > best_rank) {
			best_rank = rank;
			best = (int)i;
			*pct = p;
		}
	}
	return best;
}

int sig_learn(struct sig_dev dev[SIG_DEVS], const struct sig *s, uint8_t name)
{
	int slot = -1;
	struct sig_dev *d;
	float w;

	if (!s->valid) {
		return -1;
	}
	for (int i = (int)SIG_DEVS - 1; i >= 0; i--) {
		if (!dev[i].used && (slot < 0 || !dev[slot].used)) {
			slot = i;
		} else if (dev[i].used && dev[i].name == name) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		return -1;
	}
	d = &dev[slot];
	if (!d->used || sig_similarity(&d->s, s) < 20u) {
		memset(d, 0, sizeof(*d));
		d->used = true;
		d->name = name;
		d->learned = 1;
		d->s = *s;
		return slot;
	}
	d->learned = d->learned < 8u ? d->learned + 1u : 8u;
	w = 1.0f / (float)d->learned;
	d->s.amp_ma += (s->amp_ma - d->s.amp_ma) * w;
	d->s.thd += (s->thd - d->s.thd) * w;
	for (uint32_t i = 0; i < SIG_H; i++) {
		d->s.r[i].re += (s->r[i].re - d->s.r[i].re) * w;
		d->s.r[i].im += (s->r[i].im - d->s.r[i].im) * w;
	}
	if (s->inrush > 0.0f) {
		d->s.inrush = d->s.inrush > 0.0f ? d->s.inrush + (s->inrush - d->s.inrush) * w
						 : s->inrush;
	}
	return slot;
}

uint8_t sig_suggest(const struct sig *s)
{
	switch (sig_classify(s)) {
	case SIG_HEATER:
		return s->amp_ma > 6500.0f ? N_KETTLE : s->amp_ma > 3000.0f ? N_TOASTER : N_BULB;
	case SIG_LAMP:
		return N_BULB;
	case SIG_MOTOR:
		return s->amp_ma > 2000.0f ? N_VACUUM : N_FRIDGE;
	case SIG_SMPS:
		return s->amp_ma < 120.0f ? N_LED : N_LAPTOP;
	case SIG_MIXED:
		return s->amp_ma > 2000.0f ? N_HAIR : N_MONITOR;
	default:
		return N_A;
	}
}

const char *sig_name(uint8_t i)
{
	return names[i < SIG_NAMES ? i : SIG_NAMES - 1u];
}
