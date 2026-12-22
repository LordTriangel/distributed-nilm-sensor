/*
 * Modul det: Verbraucher der Blöcke von acq (Softwareplan 4.5). Ein Thread
 * prüft die Rahmen, führt den Rechenkern (det_core) und gibt Events,
 * 1-s-Werte und Rohdatenfenster an rec weiter.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DET_H
#define NILM_DET_H

#include <stdint.h>
#include <zephyr/kernel.h>

#include "det_core.h"

void det_start(void);

struct det_info {
	struct det_stats core;
	uint32_t lost_blocks;  /* verworfene Blöcke: Lücken, Ankerfehler, zu langsam */
	uint32_t max_us;       /* längste Rechenzeit eines Blocks */
	float offset[DET_CH];  /* LSB */
};

void det_info_get(struct det_info *info);

/* Laufende 20-ms-Effektivwerte in mA (Anzeige) */
void det_rms_get(float ma[DET_CH]);

/* Auf den nächsten vollständigen 1-s-Wert warten (Kalibrierung); -EAGAIN ohne Messbetrieb */
int det_rms_1s_wait(float ma[DET_CH], k_timeout_t timeout);

#endif /* NILM_DET_H */
