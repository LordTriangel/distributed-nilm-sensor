/*
 * Schreiber zwischen det und store: nimmt Events, 1-s-Werte und
 * Rohdatenfenster entgegen und legt sie in einem eigenen Thread in den
 * Flash. Löschen und Schreiben dauern bis zu einigen 100 ms; so lange darf
 * die Erkennung nicht warten (ein Block kommt alle 20 ms). Der Thread läuft
 * unterbrechbar mit Priorität 3, also hinter det und vor net.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_REC_H
#define NILM_REC_H

#include <stdint.h>
#include <zephyr/kernel.h>

#include "det_core.h"
#include "proto/nilm_proto.h"

/**
 * @brief Schreiber-Thread starten. Einmal beim Start, nach store_init().
 */
void rec_start(void);

/**
 * @brief Event zum Speichern übergeben. Blockiert nie, auch aus einem Interrupt erlaubt.
 *
 * @param[in] ev Event; wird kopiert
 * @param[in,out] slot zugehöriges Rohdatenfenster oder NULL; rec gibt es nach dem Schreiben frei
 */
void rec_event(const struct nilm_event *ev, struct det_slot *slot);

/**
 * @brief 1-s-Werte zum Speichern übergeben. Blockiert nie.
 *
 * @param[in] t_us Ende der Sekunde, Einheitenzeit in us
 * @param[in] ma Effektivwert je Kanal in mA
 * @param[in] ch_mask freigegebene Kanäle, Bit k = Kanal k
 */
void rec_rms(uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t ch_mask);

/**
 * @brief Angefangene RMS-Reihe sofort schreiben lassen (Messung angehalten). Blockiert nie.
 */
void rec_flush(void);

/**
 * @brief Alle wartenden Aufträge und die angefangene RMS-Reihe schreiben und darauf warten.
 *
 * Vor dem Abschalten, wenn der Flash danach nicht mehr erreichbar ist. Nur aus einem Thread; nicht
 * mehrfach gleichzeitig.
 *
 * @param[in] timeout höchste Wartezeit
 * @return 0 oder -EAGAIN, wenn das Schreiben länger dauert
 */
int rec_sync(k_timeout_t timeout);

/**
 * @brief Verworfene Aufträge zählen (Warteschlange war voll).
 *
 * @return Anzahl seit dem Start
 */
uint32_t rec_dropped(void);

#endif /* NILM_REC_H */
