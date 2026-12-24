/*
 * Umsetzung zu demo.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "demo.h"

#define TWO_PI    6.28318531f
#define SQRT2_F   1.41421356f
#define NOISE_LSB 60.0f /* Grundrauschen, eff. */
#define HUM_MA    1.2f   /* Netzbrumm mit gestecktem Wandler, Einheit 01 */

/** Ablauf im Demobetrieb: Pause in Blöcken (20 ms), dann schalten. */
static const struct {
	uint16_t wait;
	uint8_t load;
	bool on;
} script[] = {
	{ 150, DEMO_LAPTOP, true },  { 250, DEMO_KETTLE, true }, { 400, DEMO_KETTLE, false },
	{ 250, DEMO_FRIDGE, true },  { 300, DEMO_VACUUM, true }, { 350, DEMO_VACUUM, false },
	{ 200, DEMO_LAPTOP, false }, { 200, DEMO_LED, true },    { 200, DEMO_BULB, true },
	{ 250, DEMO_FRIDGE, false }, { 200, DEMO_BULB, false },  { 200, DEMO_LED, false },
};

/**
 * @brief Zufallszahl.
 *
 * @param[in,out] d Zustand
 * @return gleichverteilt in -1 bis 1
 */
static float rnd(struct demo *d)
{
	d->rng = d->rng * 1664525u + 1013904223u;
	return (float)(int32_t)d->rng / 2147483648.0f;
}

void demo_init(struct demo *d, float fs, uint16_t n, float lsb_ma, uint8_t ch, bool scr)
{
	memset(d, 0, sizeof(*d));
	d->fs = fs;
	d->n = n;
	d->lsb_ma = lsb_ma;
	d->ch = ch;
	d->script = scr;
	d->rng = 20261224u;
	d->df = -0.012f;
	d->next_blk = script[0].wait;
}

void demo_switch(struct demo *d, enum demo_load l, bool on)
{
	d->want[l] = on;
}

/**
 * @brief Schmaler Strompuls am Scheitel, wie ihn ein Gleichrichter mit Elko zieht.
 *
 * @param[in] ph Netzphase in rad
 * @param[in] w halbe Pulsbreite in rad
 * @return -1 bis 1
 */
static float pulse(float ph, float w)
{
	float a = ph - TWO_PI * 0.25f, s = 1.0f;

	if (ph > TWO_PI * 0.5f) {
		a = ph - TWO_PI * 0.75f;
		s = -1.0f;
	}
	return a > -w && a < w ? s * cosf(a / w * TWO_PI * 0.25f) : 0.0f;
}

/**
 * @brief Augenblicksstrom eines Verbrauchers.
 *
 * @param[in] l Verbraucher
 * @param[in] ph Netzphase in rad, 0 bis 2 pi
 * @param[in] t Zeit seit dem Einschalten in s
 * @param[in] kick Vorzeichen des Einschaltstoßes
 * @return Strom in mA
 */
static float current(enum demo_load l, float ph, float t, float kick)
{
	/* abgeflachte Netzspannung, auf Effektivwert 1 */
	float v = SQRT2_F * (sinf(ph) + 0.012f * sinf(3.0f * ph) - 0.03f * sinf(5.0f * ph));

	switch (l) {
	case DEMO_KETTLE:
		return 8310.0f * v * (1.0f + 0.01f * expf(-t / 10.0f));
	case DEMO_LAPTOP: /* Ladestoß des Elkos, danach Pulse am Scheitel */
		return 900.0f * pulse(ph, 0.55f) + kick * 9000.0f * expf(-t / 0.0006f);
	case DEMO_VACUUM: { /* Universalmotor: Anlauf, Sättigung gibt H3 */
		float a = 4200.0f * (1.0f + 3.2f * expf(-t / 0.12f));

		return a * SQRT2_F * (sinf(ph - 0.25f) + 0.16f * sinf(3.0f * ph - 0.4f));
	}
	case DEMO_FRIDGE: { /* Verdichter: Anlauf über etwa 0,4 s, danach nacheilend */
		float a = 850.0f * (1.0f + 5.0f * expf(-t * t / 0.05f));

		return a * SQRT2_F * (sinf(ph - 0.9f) + 0.05f * sinf(3.0f * ph));
	}
	case DEMO_LED:
		return 260.0f * pulse(ph, 0.35f) + kick * 2500.0f * expf(-t / 0.0004f);
	case DEMO_BULB: /* kalter Glühfaden: etwa zehnfacher Strom */
		return 435.0f * v * (1.0f + 9.0f * expf(-t / 0.03f));
	default:
		return 0.0f;
	}
}

void demo_block(struct demo *d, int32_t *x)
{
	const uint32_t n_steps = sizeof(script) / sizeof(script[0]);
	uint32_t at[DEMO_LOADS];

	if (d->script && d->blocks >= d->next_blk) {
		uint32_t i = d->step % n_steps;

		d->want[script[i].load] = script[i].on;
		d->step++;
		d->next_blk = d->blocks + script[d->step % n_steps].wait;
	}
	for (uint32_t l = 0; l < DEMO_LOADS; l++) {
		at[l] = (uint32_t)((rnd(d) + 1.0f) * 0.4999f * (float)d->n);
	}
	/* Netzfrequenz: Zufallsweg mit Rückstellung, einige 10 mHz */
	d->df += 0.0012f * rnd(d) - 0.0008f * d->df;
	for (uint32_t i = 0; i < d->n; i++) {
		float ph = (float)d->phase, sum;

		sum = HUM_MA * SQRT2_F * sinf(ph + 1.0f);
		for (uint32_t l = 0; l < DEMO_LOADS; l++) {
			if (d->want[l] != d->on[l] && i >= at[l]) {
				d->on[l] = d->want[l];
				d->t_on[l] = 0.0f;
				d->kick[l] = sinf(ph);
			}
			if (d->on[l]) {
				sum += current((enum demo_load)l, ph, d->t_on[l], d->kick[l]);
				d->t_on[l] += 1.0f / d->fs;
			}
		}
		for (uint32_t c = 0; c < 8u; c++) {
			float v = (rnd(d) + rnd(d)) * 1.22f * NOISE_LSB + 150.0f * (float)c;

			v += c == d->ch ? sum / d->lsb_ma : 0.0f;
			v = v > 8388607.0f ? 8388607.0f : v < -8388608.0f ? -8388608.0f : v;
			x[i * 8u + c] = (int32_t)v;
		}
		d->phase += (double)TWO_PI * (50.0 + (double)d->df) / (double)d->fs;
		if (d->phase >= (double)TWO_PI) {
			d->phase -= (double)TWO_PI;
		}
	}
	d->blocks++;
}

const char *demo_name(enum demo_load l)
{
	static const char *const n[] = { "Wasserkocher", "Laptop-Netzteil", "Staubsauger",
					 "Kühlschrank",  "LED-Lampe",       "Glühlampe" };

	return (uint32_t)l < DEMO_LOADS ? n[l] : "?";
}
