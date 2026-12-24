/*
 * Speicher für Events, RMS-Reihen und Rohdatenfenster im externen Flash
 * (Softwareplan 4.7). store ist alleiniger Eigentümer der Ringe: jeder
 * Aufruf nimmt die Sperre, net bekommt Kopien und hält nie eine Position im
 * Flash über einen Funkaustausch hinweg.
 *
 * Ohne eigenen Thread: rec schreibt (store_*_put()), net liest und quittiert
 * (store_*_peek(), store_ack()), pwr und Shell sichern vor
 * Abschalten oder Neustart.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_STORE_H
#define NILM_STORE_H

#include <stdint.h>

#include "proto/nilm_proto.h"

/** Datenart = Ring: ev_log, rms_log, raw_log. */
enum store_kind { STORE_EV = 0, STORE_RMS, STORE_RAW, STORE_KINDS };

/** Beschreibung eines Rohdatenfensters ohne die Abtastwerte. */
struct store_raw_info {
	uint32_t raw_id;     /**< Nummer des Fensters, ab 1 */
	uint32_t boot_id;    /**< Start, aus dem das Fenster stammt */
	uint64_t t_first_us; /**< Zeit des ersten Abtastwerts, Einheitenzeit in us */
	float lsb_na;        /**< nA primär je LSB einschließlich Kalibrierung */
	uint16_t n_samples;  /**< Länge in Abtastwerten */
	uint8_t ch;          /**< Kanal 0 bis 7 */
};

/** Zähler je Ring, seit dem Start außer next und ack. */
struct store_stats {
	uint32_t next[STORE_KINDS];    /**< nächste zu vergebende Nummer */
	uint32_t ack[STORE_KINDS];     /**< letzte quittierte Nummer */
	uint32_t lost[STORE_KINDS];    /**< unquittiert überschrieben oder unlesbar */
	uint8_t fill_pct[STORE_KINDS]; /**< Anteil unquittierter Sektoren in % */
	uint32_t write_errors;         /**< fehlgeschlagene Schreib- und Löschvorgänge */
	uint32_t formats;              /**< unlesbare und neu angelegte Ringe */
};

/**
 * @brief Ringe öffnen, Nummern und Quittungsstand wiederherstellen. Einmal beim Start.
 *
 * @param[in] boot_id Kennung dieses Starts (diag_boot_id())
 * @return 0 oder Fehler des Flash; dann speichert und liefert store nichts
 */
int store_init(uint32_t boot_id);

/**
 * @brief Kennung dieses Starts lesen.
 *
 * @return boot_id aus store_init()
 */
uint32_t store_boot_id(void);

/**
 * @brief Event speichern.
 *
 * @param[in] ev Event
 * @return 0, -ENODEV ohne Speicher, sonst Fehler des Flash
 */
int store_event_put(const struct nilm_event *ev);

/**
 * @brief Reihe von Effektivwerten speichern.
 *
 * @param[in] m Reihe; unit_id, boot_id und seq werden ignoriert und beim Lesen gesetzt
 * @return 0, -EINVAL bei leerer oder zu langer Reihe, -ENODEV ohne Speicher, sonst Fehler des Flash
 */
int store_rms_put(const struct nilm_rms *m);

/**
 * @brief Rohdatenfenster speichern.
 *
 * @param[in,out] info Beschreibung des Fensters; raw_id und boot_id werden gesetzt
 * @param[in] data 3 * n_samples Byte, int24 Little-Endian
 * @return 0, -ENODEV ohne Speicher, sonst Fehler des Flash
 */
int store_raw_put(struct store_raw_info *info, const uint8_t *data);

/**
 * @brief Nächstes Bündel unquittierter Events lesen, ohne es zu entfernen.
 *
 * Endet am Wechsel der boot_id und an jeder Lücke in den Nummern (FORMAT.md 1.4).
 *
 * @param[out] m Bündel ohne unit_id
 * @param[in] max höchste Anzahl der Events
 * @return 0 oder -ENOENT, wenn nichts da ist
 */
int store_events_peek(struct nilm_events *m, uint8_t max);

/**
 * @brief Nächste unquittierte Reihe von Effektivwerten lesen, ohne sie zu entfernen.
 *
 * @param[out] m Reihe ohne unit_id
 * @return 0, -ENOENT, wenn nichts da ist, sonst Fehler beim Lesen
 */
int store_rms_peek(struct nilm_rms *m);

/**
 * @brief Beschreibung des nächsten unquittierten Rohdatenfensters lesen.
 *
 * @param[out] info Nummer, Kanal, Zeit und Länge
 * @return 0, -ENOENT, wenn nichts da ist, sonst Fehler beim Lesen
 */
int store_raw_peek(struct store_raw_info *info);

/**
 * @brief Stück des ältesten unquittierten Rohdatenfensters lesen.
 *
 * @param[in] raw_id Nummer aus store_raw_peek()
 * @param[in] offset erster Abtastwert
 * @param[in] count Anzahl der Abtastwerte
 * @param[out] samples Werte in LSB, vorzeichenrichtig
 * @return 0, -ENOENT, wenn das Fenster nicht mehr das älteste ist (überschrieben), sonst Fehler
 *     beim Lesen
 */
int store_raw_read(uint32_t raw_id, uint16_t offset, uint16_t count, int32_t *samples);

/**
 * @brief Wartende, noch nicht quittierte Einträge zählen.
 *
 * @param[in] kind Ring: STORE_EV, STORE_RMS oder STORE_RAW
 * @return Anzahl der Nummern
 */
uint32_t store_pending(enum store_kind kind);

/**
 * @brief Einträge als vom Pi gespeichert vermerken und freie Sektoren löschen.
 *
 * @param[in] kind Ring: STORE_EV, STORE_RMS oder STORE_RAW
 * @param[in] seq letzte quittierte Nummer
 */
void store_ack(enum store_kind kind, uint32_t seq);

/**
 * @brief Nächste Nummer für eine Statusmeldung vergeben; zählt über Neustarts weiter.
 *
 * @return Nummer, ab 1
 */
uint32_t store_status_seq_next(void);

/**
 * @brief Quittungsstand sofort sichern (vor System OFF oder Neustart).
 */
void store_flush(void);

/**
 * @brief Füllstand und Zähler der Ringe holen.
 *
 * @param[out] st aktuelle Werte
 */
void store_stats_get(struct store_stats *st);

#endif /* NILM_STORE_H */
