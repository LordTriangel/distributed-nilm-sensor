/*
 * Labor-Build: Rohdaten-Mitschnitt aus den Blöcken von acq (Softwareplan 4.11).
 * Gefüllt wird im det-Thread, gestartet und ausgegeben über die Shell.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_CAP_H
#define NILM_CAP_H

#include "acq.h"

/**
 * @brief Block an einen laufenden Mitschnitt geben. Vom Verbraucher-Thread für jeden Block
 *     aufgerufen.
 *
 * Tut nichts, solange kein Auftrag der Shell läuft.
 *
 * @param[in] blk Block von acq
 */
void cap_feed(const struct acq_block *blk);

#endif /* NILM_CAP_H */
