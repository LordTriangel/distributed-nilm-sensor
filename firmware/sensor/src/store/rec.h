/*
 * Schreiber zwischen det und store: nimmt Events, 1-s-Werte und
 * Rohdatenfenster entgegen und legt sie in einem eigenen Thread in den
 * Flash. Löschen und Schreiben dauern bis zu einigen 100 ms; so lange darf
 * die Erkennung nicht warten (ein Block kommt alle 20 ms).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_REC_H
#define NILM_REC_H

#include <stdint.h>

#include "det_core.h"
#include "proto/nilm_proto.h"

void rec_start(void);

/* Blockieren nie. slot (darf NULL sein) gibt rec nach dem Schreiben frei. */
void rec_event(const struct nilm_event *ev, struct det_slot *slot);
void rec_rms(uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t ch_mask);
/* Angefangene RMS-Reihe sofort schreiben (Messung angehalten) */
void rec_flush(void);

/* Verworfene Aufträge, weil die Warteschlange voll war */
uint32_t rec_dropped(void);

#endif /* NILM_REC_H */
