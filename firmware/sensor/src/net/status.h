/*
 * Statusmeldung aus den Ständen aller Module zusammenstellen (FORMAT.md 6).
 * Aufgerufen nur von net im net-Thread.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_STATUS_H
#define NILM_STATUS_H

#include "proto/nilm_proto.h"

/**
 * @brief Statusmeldung aus den Ständen aller Module füllen.
 *
 * Vergibt die nächste laufende Nummer und setzt das Zeitfenster der Erntemessung zurück.
 *
 * @param[out] m Statusmeldung
 * @param[in] kind Art der Meldung, NILM_ST_*
 */
void status_fill(struct nilm_status *m, uint8_t kind);

#endif /* NILM_STATUS_H */
