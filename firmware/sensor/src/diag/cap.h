/*
 * Labor-Build: Rohdaten-Mitschnitt aus den Blöcken von acq (Softwareplan 4.11).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_CAP_H
#define NILM_CAP_H

#include "acq.h"

/* Vom Verbraucher-Thread für jeden Block aufgerufen; tut nichts ohne Auftrag */
void cap_feed(const struct acq_block *blk);

#endif /* NILM_CAP_H */
