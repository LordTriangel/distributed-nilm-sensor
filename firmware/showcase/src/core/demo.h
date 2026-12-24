/*
 * Nachgebildete Verbraucher für den Demobetrieb, den Simulator und die Tests.
 * Liefert Blöcke, wie sie vom ADC kommen (LSB, 8 Kanäle), mit Rauschen,
 * Netzbrumm, abgeflachter Netzspannung und leicht wandernder Netzfrequenz.
 *
 * Kurvenformen und Einschaltströme sind Annahmen in üblicher Größenordnung
 * [Schätzung], nur der Wasserkocher (8,3 A, H5 3 %) ist an Einheit 01 gemessen
 * [belegt, docs/bringup/einheit-01-sct-messung-2026-12-23.md].
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_DEMO_H
#define SHOW_DEMO_H

#include <stdbool.h>
#include <stdint.h>

/** Verbraucher der Nachbildung. */
enum demo_load { DEMO_KETTLE = 0, DEMO_LAPTOP, DEMO_VACUUM, DEMO_FRIDGE, DEMO_LED, DEMO_BULB,
		 DEMO_LOADS };

/** Zustand der Nachbildung. */
struct demo {
	float fs;               /**< Abtastrate in Hz */
	uint16_t n;             /**< Abtastwerte je Block */
	float lsb_ma;           /**< mA je LSB */
	uint8_t ch;             /**< Kanal, auf dem die Lasten liegen */
	bool script;            /**< Lasten schalten von selbst */
	uint32_t rng;           /**< Zufallszahlen */
	double phase;           /**< Netzphase, 0 bis 2 pi */
	float df;               /**< Abweichung der Netzfrequenz in Hz */
	uint32_t blocks;        /**< Blöcke seit dem Start */
	uint32_t step;          /**< nächster Schritt des Ablaufs */
	uint32_t next_blk;      /**< Block des nächsten Schritts */
	bool want[DEMO_LOADS];  /**< Schalterstellung */
	bool on[DEMO_LOADS];    /**< Last führt Strom */
	float t_on[DEMO_LOADS]; /**< Zeit seit dem Einschalten in s */
	float kick[DEMO_LOADS]; /**< Vorzeichen des Einschaltstoßes */
};

/**
 * @brief Nachbildung anlegen.
 *
 * @param[out] d Zustand
 * @param[in] fs Abtastrate in Hz
 * @param[in] n Abtastwerte je Block, höchstens 80
 * @param[in] lsb_ma mA je LSB
 * @param[in] ch Kanal der Lasten
 * @param[in] script true = Lasten schalten von selbst
 */
void demo_init(struct demo *d, float fs, uint16_t n, float lsb_ma, uint8_t ch, bool script);

/**
 * @brief Verbraucher schalten. Wirkt im nächsten Block zu einem zufälligen Zeitpunkt.
 *
 * @param[in,out] d Zustand
 * @param[in] l Verbraucher
 * @param[in] on einschalten
 */
void demo_switch(struct demo *d, enum demo_load l, bool on);

/**
 * @brief Nächsten Block erzeugen.
 *
 * @param[in,out] d Zustand
 * @param[out] x n Rahmen zu 8 Werten in LSB
 */
void demo_block(struct demo *d, int32_t *x);

/**
 * @brief Name eines Verbrauchers.
 *
 * @param[in] l Verbraucher
 * @return Text (UTF-8)
 */
const char *demo_name(enum demo_load l);

#endif /* SHOW_DEMO_H */
